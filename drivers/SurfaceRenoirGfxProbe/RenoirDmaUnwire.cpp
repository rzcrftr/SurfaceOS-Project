#include "RenoirDmaUnwire.hpp"
#include "RenoirResetEpoch.hpp"
#include "RenoirFifoHistory.hpp"
#ifdef RENOIR_SHARED_MAP
namespace SharedMap {
void install(KernelPatcher &,size_t,mach_vm_address_t,size_t);
void complete();
bool ready();
bool prepare(void *,bool (*)(void *));
bool commit(void *,bool (*)(void *));
}
#endif
#include "RenoirSdmaHooks.hpp"

#include <IOKit/IOEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <libkern/c++/OSString.h>
#include <kern/sched_prim.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>

inline void *operator new(size_t, void *storage) noexcept { return storage; }

namespace RenoirDmaUnwire {

using RetirementEvent = ::SurfaceRenoirRetirementEvent;

namespace Detail {

using Operation = void (*)(void *);
using EventMachineInit = bool (*)(void *, void *, UInt32, int);
using AcceleratorStop = void (*)(void *, void *);
using TaskDeallocate = void (*)(void *, const void *, UInt64);
using AssignAddress = bool (*)(void *, UInt64);
using PrepareMapping = bool (*)(void *);
using WireBacking = UInt32 (*)(void *);
using ReleaseBlock = RenoirVm::ReleaseBlock;
using ReleaseContext = RenoirVm::ReleaseVmid;
using WaitForVmid = UInt32 (*)(void *, UInt32, void *);
using AssignVmid = bool (*)(void *, void *, UInt32 *, void *, void **, bool *);
static Operation originalUnwire;
static Operation originalCompleteSysMemory, originalDecrementWireCount, originalFreeSysMemory;
static bool unwireLifetimeRoutesReady;
static UInt32 (*getNativePrepareCount)(const void *);
static PrepareMapping testNativeBackingEvents;
static mach_vm_address_t sysMemoryVtable;
static mach_vm_address_t baseMapVtable, amdMapVtable;
static mach_vm_address_t nativeMapFreeAddress, nativeTaggedReleaseAddress;

extern "C" {
[[gnu::used]] const void *surfaceRenoirCollectionReleaseTag;
[[gnu::used]] mach_vm_address_t surfaceRenoirTaggedReleaseContinue;
}

// Lilu copies wrapper prologues verbatim. Recreate the signed RIP-relative
// collection-tag load before rejoining Apple's original release routine.
extern "C" [[gnu::naked]] void originalTaggedRelease(const void *, const void *, int) {
    asm volatile(
        "pushq %rbp\n\t"
        "movq %rsp, %rbp\n\t"
        "movq _surfaceRenoirCollectionReleaseTag(%rip), %rax\n\t"
        "xorl %ecx, %ecx\n\t"
        "cmpq %rax, %rsi\n\t"
        "jmpq *_surfaceRenoirTaggedReleaseContinue(%rip)\n\t");
}

struct DeferredUnwire {
    Pending pending{};
    DeferredUnwire *next = nullptr;
    DeferredUnwire *nextPending = nullptr;
    uint64_t lastAttempt = 0;
    const void *releaseTag = nullptr;
    int releaseThreshold = 0;
    bool finalRelease = false;
    bool retainedBacking = false;
    bool retirementStarted = false;
    bool queueing = false;
    bool queued = false;
};

struct LiveUnwireCall {
    void *memory;
    thread_t thread;
    LiveUnwireCall *next = nullptr;
};

struct DeferredPte {
    void *map = nullptr;
    void *backing = nullptr;
    void *accelerator = nullptr;
    void *task = nullptr;
    void *context = nullptr;
    void *vmm = nullptr;
    void *allocator = nullptr;
    RenoirVm::GpuVaRange range{}, pages{};
    DeferredPte *next = nullptr;
    DeferredPte *nextPending = nullptr;
    UInt64 address = 0;
    TaskDeallocate deallocate = nullptr;
    Operation unwire = nullptr;
    ReleaseContext releaseContext = nullptr;
    ReleaseContext closeContext = nullptr;
    uint64_t lastAttempt = 0;
    uint64_t certifiedEpoch = 0;
    const void *certifiedMachine = nullptr;
    const void *releaseTag = nullptr;
    int releaseThreshold = 0;
    bool pending = false;
    bool captured = false;
    bool issued = false;
    bool requiresInvalidate = false;
    bool freeAddress = false;
    bool vaDeallocated = false;
    bool finalRelease = false;
    bool releaseInProgress = false;
    thread_t settlementThread = nullptr;
};

constexpr size_t UnwireBuckets = 256;
static DeferredUnwire *unwireRecords[UnwireBuckets];
static DeferredUnwire *pendingUnwires;
static DeferredPte *pteRecords[UnwireBuckets];
static DeferredPte *pendingPtes;
static size_t queuedPtes;
static LiveUnwireCall *liveUnwireCalls;
static size_t queuedUnwires;
static uint64_t unwirePass;
static Operation releasePte;
static Operation originalFreeReplayAddress;
static Operation originalFreeNativeMap;
static Operation originalFreeAmdMap;
static PrepareMapping originalCommitNativePte;
static bool standalonePteRoutesReady;
bool reservePteRecord(void *map);
bool trackedPte(const void *map);
static Operation originalReplayVidUnwire;
static Operation originalReplayRemoteUnwire;
static Operation originalRestart;
static Operation originalStop;
static Operation originalDeviceClose, originalDisplayClose;
static AcceleratorStop originalAcceleratorStop;
static EventMachineInit originalInit;
static Operation lockBusy;
static Operation lockAccelerator;
static Operation unlockAccelerator;
static TaskDeallocate originalDeallocate;
static TaskDeallocate originalSdmaDeallocate;
static AssignAddress originalAssignAddress;
static PrepareMapping originalPrepareMapping;
static WireBacking originalWireBacking;
static ReleaseBlock originalFreeVmBlock;
static ReleaseContext originalReleaseContext;
static ReleaseContext originalReleaseVmid;
static WaitForVmid originalWaitForVmid;
static AssignVmid originalAssignVmid;
static mach_vm_address_t x5000VmmVtable;
static mach_vm_address_t x5000ContextVtable;
static PrepareMapping originalCanSubmit;
static Operation originalPauseSubmit;
static mach_vm_address_t canSubmitReturn, retryCanSubmitReturn, pauseSubmitReturn;
static mach_vm_address_t canSubmitTarget, pauseSubmitTarget, x5000CommandQueueVtable;
static bool clientAdmissionReady;
static bool directAdmissionReady;

struct DirectProducer {
    const void *accelerator;
    const void *manager;
    thread_t thread;
    bool blocked = false;
    const void *heldHardware = nullptr;
    UInt64 wakeGeneration = 0;
    DirectProducer *next = nullptr;
    const ScopedWakeHold *hold = nullptr;
};

static DirectProducer *directProducers;
static mach_vm_address_t contextBlockFreeReturn;
static mach_vm_address_t recoveryRestartReturn;
static bool restartNotificationVerified;
static mach_vm_address_t x5000AcceleratorVtable;
static const char *eventAttachStatus = "native_init_not_seen";
static bool routesReady;
static const char *routeBlocker = "ioaccelerator_callback";
static bool gartAddressRoutesReady;
static bool sdmaResourcesReady;
static bool sdmaPacketRoutesReady;
static const Owner *owner;
static IOSimpleLock *eventsLock;
static RetirementEvent *events;
static size_t activeRetirements;
static size_t activeVmidRetirements;
static size_t activePreflights;
static const WakeControl *wakeControl;
static ReadSdmaRegisters readSdmaRegisters;
static CheckSdmaIdle checkSdmaIdle;
static RecoverRetirements recoverRetirements;
static RecoveryBindingsReady recoveryBindingsReady;
static CanEnterRecovery canEnterRecovery;
static mach_vm_address_t gartReleaseTarget;
static VerifyRecoveredGart verifyRecoveredGart;
struct ReplayMapping {
    const void *mapping;
    void *task;
    void *backing;
    ReplayMapping *next;
    RenoirVm::NativeResources resources;
    RenoirVm::BackingRetirement backingOwner;
    Operation unwire = nullptr;
    TaskDeallocate deallocate = nullptr;
    UInt64 deallocateAddress = 0;
    bool releasePtes = false;
    bool freeAddress = false;
};

struct ReplayTask {
    void *task;
    void *vmm;
    void *context;
    UInt32 vmid[2];
    ReplayTask *next;
    ReleaseContext release = nullptr;
    ReleaseContext close = nullptr;
    bool computeMappingsHeld = false;
    bool computeMappingsRechecked = false;
};

struct ReplayUserQueue;
struct PreparedComputeQueues;

struct ReplayCommand {
    const void *hardwareChannel;
    UInt64 schedulerQueue;
    UInt32 channelId;
    UInt32 stamp;
    UInt32 count;
    UInt32 vmid[2];
    RenoirVm::GpuVaRange ib[4];
    ReplayCommand *next;
    enum Phase { Saved, Enqueuing, Dispatching, Submitted } phase = Saved;
    const void *ring = nullptr;
    const void *blockFence = nullptr;
    UInt64 tailBefore = 0;
    ReplayUserQueue *userQueue = nullptr;
    bool completedBeforeReset = false;
};

struct ReplayUserQueue {
    const void *queue;
    const void *context;
    UserQueueResources resources;
    UInt64 writePosition;
    ReplayUserQueue *next;
    UInt64 reservedWords = 0;
    UInt64 replayTail = 0;
    UInt32 replayStamp = 0;
    bool replayPublished = false;
};

struct ReplayLease {
    const void *accelerator;
    const void *hardware;
    uint64_t generation;
    ReplayLease *next = nullptr;
    ReplayMapping *mappings = nullptr;
    ReplayTask *tasks = nullptr;
    ReplayCommand *commands = nullptr;
    ReplayUserQueue *userQueues = nullptr;
    UInt64 pollDeadline = 0;
    const PreparedComputeQueues *preparation = nullptr;
    bool replayStarted = false;
    bool replayClosed = false;
    bool failed = false;
    bool deferred = false;
};
static ReplayLease *replayLeases;
static CaptureReplayUserQueues captureReplayUserQueues;
static InspectComputeQueue inspectNativeComputeQueue;
static unsigned replayLeaseCount;
static bool replayTeardownRoutesReady;
static CheckReplayIdle checkReplayIdle;
static mach_vm_address_t replayRingHead;
enum class TrialPhase : unsigned { Idle, Armed, Held, Running, Complete, Rejected, MissingReplay, Failed };
static struct {
    TrialPhase phase;
    UInt64 deadline;
    const void *accelerator;
    const void *hardwareChannel;
    UInt32 channelId;
    UInt32 stamp;
    UInt32 submitted;
    UInt32 retiredMappings;
    bool executed;
} trial{};
static Operation trialReplayEntry;
static const char *trialBlocker;

struct NativeRecovery {
    const LockedWorkloop &scope;
    const RenoirVm::ScopedReset &reset;
    RecoverRetirements recover;
    thread_t thread;
    NativeRecovery *next;
    ReplayLease &lease;
    bool resetEntered = false;
    bool reconciled = false;
};
static NativeRecovery *nativeRecoveries;
static SdmaReleaseScope::Call *sdmaReleases;
using FindReplayMap = const void *(*)(const void *, UInt64, const void **);
static FindReplayMap findReplayMap;
static bool computeMapListsBound;
static mach_vm_address_t replayPruneRing;
static mach_vm_address_t replayTestEvent;
static mach_vm_address_t replayTestEventUnlocked;
static mach_vm_address_t replayCleanEvent;
static mach_vm_address_t replayFenceMachineVtable;
static mach_vm_address_t replayBlockFenceVtable;
static mach_vm_address_t replayBuffersEntry;
static mach_vm_address_t replayTaskVtable;
enum ReplayChannelKind { ReplayPm4, ReplaySdma, ReplayCompute, ReplayChannelCount };
struct ReplayChannelBinding {
    const mach_vm_address_t *table;
    mach_vm_address_t predicate;
    mach_vm_address_t commit;
};
static ReplayChannelBinding replayChannels[ReplayChannelCount];
static bool computeReplayBound;
using CheckQueueStamp = bool (*)(void *);
static CheckQueueStamp originalCheckQueueStamp;
static CheckQueueStamp originalQueueAttached;
static mach_vm_address_t queueEvictionAttachedReturn;

// Keep native map teardown out of the capture-to-publication race. The
// counter covers the original operation, including calls that drop native
// locks. A generation change makes the proposed batch ineligible.
struct ReplayMapMutation {
    explicit ReplayMapMutation() {
        if (!__atomic_load_n(&computeMapListsBound, __ATOMIC_ACQUIRE))
            return;
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        ++active;
        ++generation;
        entered = true;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    ~ReplayMapMutation() {
        if (!entered)
            return;
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        --active;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    ReplayMapMutation(const ReplayMapMutation &) = delete;
    ReplayMapMutation &operator=(const ReplayMapMutation &) = delete;

    static size_t active;
    static UInt64 generation;
private:
    bool entered = false;
};
size_t ReplayMapMutation::active;
UInt64 ReplayMapMutation::generation;
using ChangeMapList = void (*)(void *, void *);
static IOLock *replayMapTopology;
static ChangeMapList originalAddMap;
static ChangeMapList originalMoveMap;
static ChangeMapList originalRemoveMap;
static Operation originalCompleteMap;
static Operation originalReleaseMap;
static PrepareMapping originalAllocateMap;
static bool (*originalReserveMap)(void *, UInt64, UInt64);
static void *(*originalCreateMap)(void *, void *, UInt32, UInt64, UInt64);

template <ChangeMapList &original>
void changeMapList(void *list, void *map) {
    const ReplayMapMutation mutation;
    IOLockLock(replayMapTopology);
    original(list, map);
    IOLockUnlock(replayMapTopology);
}

void completeReplayMap(void *map) {
    const ReplayMapMutation mutation;
    originalCompleteMap(map);
}

using GetComputeQueue = void *(*)(void *, const void *);
using ReclaimQueue = bool (*)(void *, void **);
static GetComputeQueue getComputeQueue;
static PrepareMapping prepareComputeQueue;
static ReclaimQueue originalReclaimQueue;
static ReclaimQueue originalReclaimProcess;
static thread_t boundedQueuePrepare;

template <ReclaimQueue &original>
bool reclaimForCompute(void *manager, void **entry) {
    if (current_thread() == __atomic_load_n(&boundedQueuePrepare, __ATOMIC_ACQUIRE))
        return false;
    return original(manager, entry);
}

void releaseObject(const void *object);

void releaseReplayMap(void *map) {
    const ReplayMapMutation mutation;
    originalReleaseMap(map);
}

bool allocateReplayMap(void *map) {
    const ReplayMapMutation mutation;
    return (!__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE) ||
            !trackedPte(map) || reservePteRecord(map)) && originalAllocateMap(map);
}

bool reserveReplayMap(void *map, UInt64 address, UInt64 length) {
    const ReplayMapMutation mutation;
    return (!__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE) ||
            !trackedPte(map) || reservePteRecord(map)) && originalReserveMap(map, address, length);
}

void *createReplayMap(void *memory, void *task, UInt32 flags, UInt64 address, UInt64 length) {
    const ReplayMapMutation mutation;
    return originalCreateMap(memory, task, flags, address, length);
}

struct PreparedComputeQueues {
    struct Entry {
        const void *queue;
        const void *task;
        UInt32 stamp;
        bool published;
    };
    static constexpr UInt32 Capacity = 128;
    Entry entries[Capacity]{};
    UInt32 count = 0;
    UInt64 nativeDeadline = 0;
    bool nativeWaiting = false;
    PreparedComputeQueues *next = nullptr;
    static PreparedComputeQueues *active;

    ~PreparedComputeQueues() { clear(); }

    const Entry *find(const void *queue) const {
        for (UInt32 index = 0; index < count; ++index) {
            if (entries[index].queue == queue)
                return &entries[index];
        }
        return nullptr;
    }

    void add(Entry entry) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (!count) {
            next = active;
            active = this;
        }
        entries[count++] = entry;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    void clear() {
        nativeDeadline = 0;
        nativeWaiting = false;
        if (!count)
            return;
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **link = &active;
        while (*link != this)
            link = &(*link)->next;
        *link = next;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        while (count) {
            const auto entry = entries[--count];
            releaseObject(entry.queue);
            releaseObject(entry.task);
        }
    }
};
PreparedComputeQueues *PreparedComputeQueues::active;

struct VmidMutation {
    void beginLocked(const void *manager) {
        vmm = manager;
        next = active;
        active = this;
    }

    ~VmidMutation() {
        if (!vmm)
            return;
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **link = &active;
        while (*link != this)
            link = &(*link)->next;
        *link = next;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    static VmidMutation *active;
    const void *vmm = nullptr;
    VmidMutation *next = nullptr;
};
VmidMutation *VmidMutation::active;
constexpr UInt32 FirstClientVmid = 1;
constexpr UInt32 LastClientVmid = 11;
constexpr UInt32 ClientVmids = (1u << (LastClientVmid + 1)) - (1u << FirstClientVmid);
constexpr size_t TaskZones = (0x168 - 0xe8) / sizeof(UInt64);

enum class Admission { Native, Owned, Reentrant };
Admission prepareRetirement(Pending pending, const ScopedWakeHold &wake);
bool deferOwnedUnwire(Pending pending);
bool deferLiveUnwire(Pending pending);
bool prepareNativeRecord(Pending pending, const ScopedWakeHold &wake, void *standalone = nullptr);
void finishDeferredUnwires(const LockedWorkloop &scope, const ScopedWakeHold &wake);
void finishDeferredPtes(const LockedWorkloop &scope, const ScopedWakeHold &wake, const void *onlyMap = nullptr);
bool hasDeferredPte(const void *accelerator, const void *backing = nullptr);
bool deferStandalonePte(void *map, bool freeAddress, TaskDeallocate deallocate = nullptr,
                        const void *task = nullptr, UInt64 address = 0, bool final = false,
                        bool nativeRelease = false);
bool deferStandaloneBacking(void *memory, Operation unwire, bool includeLivePtes);
DeferredPte **pteRecordLink(const void *map);
bool hasDeferredUnwire(const void *accelerator);
void requestDeferredUnwire(const void *accelerator);
void taggedRelease(const void *memory, const void *tag, int threshold);
bool deferNativeRestart(void *machine, const LockedWorkloop &scope);
void wakeRecoveryPublication(const LockedWorkloop &scope);
const char *savedReplayBlocker(const LockedWorkloop &scope, ReplayLease *lease, bool capture,
                               PreparedComputeQueues *preparation = nullptr, bool *awaitingRunlist = nullptr);
bool restartWithRecovery(void *target, const LockedWorkloop &scope, RecoverRetirements recover, Operation invoke,
                         bool diagnostic = false, const PreparedComputeQueues *preparation = nullptr);
void runRecoveryTrial(const LockedWorkloop &scope);
bool finishReplayIfIdle(const LockedWorkloop &scope);
UInt64 replayRetryDeadline(const LockedWorkloop &scope);
void retainObject(const void *object);
void releaseObject(const void *object);

template <typename T>
T &field(void *object, size_t offset) {
    return *reinterpret_cast<T *>(static_cast<UInt8 *>(object) + offset);
}

template <typename T>
const T &field(const void *object, size_t offset) {
    return *reinterpret_cast<const T *>(static_cast<const UInt8 *>(object) + offset);
}

UInt8 *vmidSlot(void *vmm, UInt32 hub, UInt32 vmid) {
    return static_cast<UInt8 *>(vmm) + 0x90 + hub * 0x500 + vmid * 0x50;
}

bool readVmidLease(const MappingRetirement &entry, decltype(MappingRetirement::vmidLease) &lease) {
    auto *context = entry.resources.heldContext();
    auto *vmm = context ? field<void *>(context, 0x18) : nullptr;
    if (!__atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE) || !vmm ||
        field<mach_vm_address_t>(context, 0) != x5000ContextVtable ||
        field<mach_vm_address_t>(vmm, 0) != x5000VmmVtable)
        return false;
    for (auto *mutation = VmidMutation::active; mutation; mutation = mutation->next) {
        if (mutation->vmm == vmm)
            return false;
    }

    if (field<UInt32>(vmm, 0xa90) != FirstClientVmid || field<UInt32>(vmm, 0xa94) != LastClientVmid)
        return false;

    for (UInt32 hub = 0; hub < 2; ++hub) {
        const auto vmid = field<UInt32>(context, 0x118 + hub * sizeof(UInt32));
        if (vmid && (vmid < FirstClientVmid || vmid > LastClientVmid ||
                     field<void *>(vmidSlot(vmm, hub, vmid), 0) != context))
            return false;
        lease.masks[hub] = vmid ? 1u << vmid : 0;
    }
    lease.vmm = vmm;
    lease.context = context;
    return true;
}

bool captureVmidLease(MappingRetirement &entry) {
    return readVmidLease(entry, entry.vmidLease);
}

bool matchesVmidLease(const MappingRetirement &entry) {
    decltype(MappingRetirement::vmidLease) current{};
    const auto &leased = entry.vmidLease;
    return readVmidLease(entry, current) && current.vmm == leased.vmm && current.context == leased.context &&
        current.masks[0] == leased.masks[0] && current.masks[1] == leased.masks[1];
}

inline Pending snapshot(void *memory) {
    return {memory, field<void *>(memory, 0x28), field<void *>(memory, 0x148)};
}

inline void *mapping(void *memory, int index) {
    return field<void **>(memory, 0x50)[index];
}

inline bool hasPtes(const void *map) {
    return (field<UInt32>(map, 0x10) & 4) != 0;
}

bool usesNativePteInvalidate(const void *map) {
    const auto flags = field<UInt32>(map, 0x10);
    return !(flags & 0x40) && (flags & 0x4020) != 0x20;
}

void *gartAllocator(const Pending &pending, void *map) {
    const auto target = __atomic_load_n(&gartReleaseTarget, __ATOMIC_ACQUIRE);
    const auto *table = *static_cast<const mach_vm_address_t *const *>(map);
    if (!target || table[0x178 / sizeof(*table)] != target ||
        field<void *>(map, 0x88) != pending.accelerator || !field<void *>(map, 0x118))
        return nullptr;
    const auto flags = field<UInt32>(map, 0x10);
    auto *task = field<void *>(map, 0x90);
    if (!task || (flags & 0x40) || (flags & 0x4020) == 0x20 || field<UInt8>(task, 0x268) == 1 ||
        field<void *>(task, 0x10) != pending.accelerator)
        return nullptr;
    return field<void *>(task, 0x258);
}

RenoirVm::GpuVaRange mappingRange(const void *map, uint64_t start, size_t sizeSlot = 0x168) {
    using GetSize = uint64_t (*)(const void *);
    const auto *table = *static_cast<const uintptr_t *const *>(map);
    return {start, reinterpret_cast<GetSize>(table[sizeSlot / sizeof(uintptr_t)])(map)};
}

RenoirVm::GpuVaRange sdmaRange(const void *map, uint64_t start) {
    const auto flags = *reinterpret_cast<const UInt32 *>(static_cast<const UInt8 *>(map) + 0x10);
    return mappingRange(map, start, flags & 0x4000 ? 0x190 : 0x168);
}

bool verifyRetainedSdmaAddress(const void *accelerator, const MappingRetirement &entry) {
    const auto *map = entry.resources.heldMapping();
    const auto *task = entry.resources.heldTask();
    const auto *context = entry.resources.heldContext();
    const auto zone = entry.sdmaAddress.zone;
    if (!map || !task || !context || task != entry.sdmaAddress.task || zone >= TaskZones ||
        field<const void *>(map, 0x88) != accelerator || field<const void *>(map, 0x90) != task ||
        field<const void *>(task, 0x10) != accelerator || field<UInt8>(task, 0x268) != 1 ||
        field<const void *>(task, 0x260) != context || field<UInt32>(map, 0x78) != zone ||
        (field<UInt32>(map, 0x10) & 4))
        return false;
    const auto *allocator = field<const void *>(task, 0x168 + zone * sizeof(void *));
    const auto start = entry.resources.heldRange().start;
    return allocator && entry.resources.ownsAddress(allocator, sdmaRange(map, start)) &&
        entry.sdmaAddress.unmapRange == mappingRange(map, start);
}

enum class ReplayMapLookupFailure : UInt8 { None, Missing, Owner, Ptes, Retiring, Span };

const void *findOwnedReplayMapping(const void *accelerator, const void *task, RenoirVm::GpuVaRange range,
                                  RenoirVm::GpuVaRange &owned, bool retain = false, ReplayMapLookupFailure *failure = nullptr) {
    if (!range.valid() || !findReplayMap)
        return nullptr;
    if (replayMapTopology)
        IOLockLock(replayMapTopology);
    const void *nearest = nullptr;
    const auto *map = findReplayMap(task, range.start, &nearest);
    auto reason = ReplayMapLookupFailure::None;
    if (!map)
        reason = ReplayMapLookupFailure::Missing;
    else if (field<const void *>(map, 0x88) != accelerator || field<const void *>(map, 0x90) != task)
        reason = ReplayMapLookupFailure::Owner;
    else if (!hasPtes(map))
        reason = ReplayMapLookupFailure::Ptes;
    else if (blocksMapping(map))
        reason = ReplayMapLookupFailure::Retiring;
    else {
        owned = mappingRange(map, field<UInt64>(map, 0x98));
        if (!owned.valid() || range.start < owned.start || range.start - owned.start >= owned.size ||
            range.size > owned.size - (range.start - owned.start))
            reason = ReplayMapLookupFailure::Span;
    }
    if (failure)
        *failure = reason;
    if (reason != ReplayMapLookupFailure::None)
        map = nullptr;
    if (map && retain)
        retainObject(map);
    if (replayMapTopology)
        IOLockUnlock(replayMapTopology);
    return map;
}

struct ReplayMappingOwner {
    void *backing;
    void *allocator;
    RenoirVm::GpuVaRange reservation;
};

bool readReplayMappingOwner(const void *accelerator, void *task, const void *context, const void *map,
                            RenoirVm::GpuVaRange owned, ReplayMappingOwner &mappingOwner) {
    auto *backing = field<void *>(map, 0x18);
    const auto zone = field<UInt32>(map, 0x78);
    if (!backing || field<const void *>(backing, 0x28) != accelerator || (context && zone >= TaskZones))
        return false;
    auto *allocator = context ? field<void *>(task, 0x168 + zone * sizeof(void *)) :
        gartAllocator(snapshot(backing), const_cast<void *>(map));
    const auto reservation = context ? sdmaRange(map, owned.start) : owned;
    if (!allocator || !reservation.valid())
        return false;
    mappingOwner = {backing, allocator, reservation};
    return true;
}

bool holdReplayMapping(ReplayLease &lease, const void *accelerator, void *task, const void *context,
                       const void *map, RenoirVm::GpuVaRange owned) {
    for (const auto *held = lease.mappings; held; held = held->next) {
        if (held->mapping == map)
            return true;
    }
    ReplayMappingOwner mappingOwner{};
    if (!readReplayMappingOwner(accelerator, task, context, map, owned, mappingOwner))
        return false;
    auto *storage = IOMallocZero(sizeof(ReplayMapping));
    if (!storage)
        return false;
    auto *hold = new (storage) ReplayMapping{map, task, mappingOwner.backing, lease.mappings, {}, {}};
    if (!hold->resources.retain(map, task, mappingOwner.allocator, mappingOwner.reservation, mappingOwner.backing, hold->backingOwner,
                                nullptr, nullptr, retainObject, releaseObject, nullptr, 0)) {
        hold->~ReplayMapping();
        IOFree(hold, sizeof(*hold));
        return false;
    }
    lease.mappings = hold;
    return true;
}

bool holdReplayTask(ReplayLease &lease, void *task, void *vmm, void *context, const UInt32 (&vmids)[2]) {
    for (const auto *hold = lease.tasks; hold; hold = hold->next) {
        if (hold->task == task)
            return hold->context == context && hold->vmm == vmm &&
                hold->vmid[0] == vmids[0] && hold->vmid[1] == vmids[1];
    }
    auto *storage = IOMallocZero(sizeof(ReplayTask));
    if (!storage)
        return false;
    retainObject(task);
    if (context)
        retainObject(context);
    lease.tasks = new (storage) ReplayTask{task, vmm, context, {vmids[0], vmids[1]}, lease.tasks};
    return true;
}

bool holdReplayUserQueue(void *storageOwner, const void *queue, const void *context, const UserQueueResources &resources,
                         UInt64 writePosition) {
    auto &lease = *static_cast<ReplayLease *>(storageOwner);
    auto *task = field<void *>(context, 0x28);
    auto *vmm = field<void *>(context, 0x18);
    UInt32 vmids[2]{};
    for (UInt32 hub = 0; hub < 2; ++hub) {
        const auto vmid = field<UInt32>(context, 0x118 + hub * sizeof(UInt32));
        if (vmid && (vmid < FirstClientVmid || vmid > LastClientVmid ||
                     field<const void *>(vmidSlot(vmm, hub, vmid), 0) != context))
            return false;
        vmids[hub] = vmid;
    }
    if (!holdReplayTask(lease, task, vmm, const_cast<void *>(context), vmids))
        return false;
    const UserQueueMapping mappings[]{resources.ring, resources.writeback, resources.shared};
    for (const auto &resource : mappings) {
        if (!resource.object && !resource.range.start && !resource.range.size)
            continue;
        RenoirVm::GpuVaRange owned{};
        if (!resource.object || findOwnedReplayMapping(lease.accelerator, task, resource.range, owned) != resource.object ||
            !holdReplayMapping(lease, lease.accelerator, task, context, resource.object, owned))
            return false;
    }
    auto *storage = IOMallocZero(sizeof(ReplayUserQueue));
    if (!storage)
        return false;
    retainObject(queue);
    lease.userQueues = new (storage) ReplayUserQueue{queue, context, resources, writePosition, lease.userQueues};
    return true;
}

bool replayHoldsQueue(const void *queue) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    bool held = false;
    for (auto *entry = PreparedComputeQueues::active; entry && !held; entry = entry->next)
        held = entry->find(queue) != nullptr;
    for (auto *lease = replayLeases; lease && !held; lease = lease->next) {
        for (const auto *entry = lease->userQueues; entry && !held; entry = entry->next)
            held = entry->queue == queue && entry->reservedWords;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return held;
}

bool checkQueueStamp(void *queue) {
    return originalCheckQueueStamp(queue) && !replayHoldsQueue(queue);
}

bool queueAttached(void *queue) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    return (caller == queueEvictionAttachedReturn && replayHoldsQueue(queue)) || originalQueueAttached(queue);
}

bool computeReplayChannel(const void *channel) {
    return __atomic_load_n(&computeReplayBound, __ATOMIC_ACQUIRE) &&
        field<const mach_vm_address_t *>(channel, 0) == replayChannels[ReplayCompute].table;
}

enum DescriptorPredicate : UInt64 {
    DescriptorTask = 1ull << 0, DescriptorTaskOwner = 1ull << 1, DescriptorCount = 1ull << 2,
    DescriptorAux = 1ull << 3, DescriptorContext = 1ull << 4, DescriptorContextOwner = 1ull << 5,
    DescriptorVmm = 1ull << 6, DescriptorVmidMutation = 1ull << 7, DescriptorGfxVmid = 1ull << 8,
    DescriptorMmVmid = 1ull << 9, DescriptorQueue = 1ull << 10, DescriptorFrame = 1ull << 11,
    DescriptorRingSize = 1ull << 12, DescriptorRingCursor = 1ull << 13, DescriptorRingTail = 1ull << 14,
    DescriptorRingCapacity = 1ull << 15, DescriptorWriteback = 1ull << 16, DescriptorCapturedCommand = 1ull << 17,
    DescriptorTaskHold = 1ull << 18, DescriptorMapWalk = 1ull << 19, DescriptorIbRange = 1ull << 20,
    DescriptorIbMap = 1ull << 21, DescriptorIbHold = 1ull << 22, DescriptorRealtimeRing = 1ull << 23,
    DescriptorCommandHold = 1ull << 24, DescriptorMapOwner = 1ull << 25, DescriptorMapRange = 1ull << 26,
    DescriptorMapRetiring = 1ull << 27, DescriptorMapHold = 1ull << 28,
    DescriptorQueueIndex = 1ull << 29, DescriptorQueueOwner = 1ull << 30,
    DescriptorQueuePrepared = 1ull << 31, DescriptorQueueDoorbell = 1ull << 32,
    DescriptorRingAlignment = 1ull << 33, DescriptorRingPosition = 1ull << 34,
    DescriptorIbMapMissing = 1ull << 35,
    DescriptorVmidUnassigned = 1ull << 40, DescriptorVmidOutOfRange = 1ull << 41,
    DescriptorVmidOwnerMismatch = 1ull << 42,
    DescriptorAuxBinding = 1ull << 43, DescriptorAuxSubmitter = 1ull << 44,
    DescriptorAuxLock = 1ull << 45, DescriptorAuxPending = 1ull << 46,
    DescriptorAuxOwner = 1ull << 47, DescriptorAuxEvent = 1ull << 48,
};
static DescriptorChecks descriptorTrialChecks[ReplayChannelCount];
static IOLock *fifoTraceLock;
static char fifoTrace[64 * 1024];
static size_t fifoTraceLength;
static bool fifoTraceTruncated;
static bool fifoTraceSampled[2];
struct SchedulerCompletionRange {
    const volatile UInt32 *backing;
    UInt64 generation;
    UInt32 first;
    UInt32 last;
    UInt32 hardwareStamp;
    UInt64 lifetime;
    RenoirVm::FifoHistory history;
    RenoirAdmission::BindingWitness source;
};
static SchedulerCompletionRange schedulerCompletions[128];
static UInt64 schedulerCompletionLifetime = 1;

template <typename... Args>
void appendFifoTrace(const char *format, Args... args) {
    IOLockLock(fifoTraceLock);
    if (!fifoTraceTruncated) {
        constexpr char Truncated[] = "Renoir mode2-fifo truncated\n";
        const auto available = sizeof(fifoTrace) - fifoTraceLength - sizeof(Truncated);
        const auto written = snprintf(fifoTrace + fifoTraceLength, available, format, args...);
        if (written < 0 || static_cast<size_t>(written) >= available) {
            __builtin_memcpy(fifoTrace + fifoTraceLength, Truncated, sizeof(Truncated));
            fifoTraceTruncated = true;
        } else {
            fifoTraceLength += static_cast<size_t>(written);
        }
    }
    IOLockUnlock(fifoTraceLock);
}

inline bool descriptorCheck(DescriptorChecks &checks, UInt64 predicate, bool passed) {
    if (!passed)
        checks.failed |= predicate;
    return passed;
}

ReplayUserQueue *savedComputeQueue(ReplayLease &lease, const void *channel, const void *task, const void *context,
                                    DescriptorChecks &checks) {
    // The signed native getUserQueue fast path indexes task's per-channel cache.
    constexpr UInt32 QueueSlots = (0xa80 - 0x680) / sizeof(void *);
    const auto channelId = field<UInt32>(channel, 0x20);
    if (!descriptorCheck(checks, DescriptorQueueIndex, channelId < QueueSlots)) {
        checks.skipped |= DescriptorQueue | DescriptorQueueOwner | DescriptorQueuePrepared | DescriptorQueueDoorbell;
        return nullptr;
    }
    const auto *queue = field<const void *>(task, 0x680 + channelId * sizeof(void *));
    auto *held = lease.userQueues;
    while (held && held->queue != queue)
        held = held->next;
    if (!descriptorCheck(checks, DescriptorQueue, held != nullptr)) {
        checks.skipped |= DescriptorQueueOwner | DescriptorQueuePrepared | DescriptorQueueDoorbell;
        return nullptr;
    }
    descriptorCheck(checks, DescriptorQueueOwner, held->context == context && field<const void *>(queue, 0xc0) == channel);
    descriptorCheck(checks, DescriptorQueuePrepared, field<UInt8>(queue, 0x118) == 1);
    descriptorCheck(checks, DescriptorQueueDoorbell, field<const void *>(queue, 0xd0) != nullptr);
    return held;
}

// The queue's first writeback dword is written by the compute RELEASE_MEM
// packet. Unlike the native software-channel stamp, reset bookkeeping does
// not advance it.
const volatile UInt32 *computeStamp(const ReplayUserQueue &held) {
    const auto cpu = field<uintptr_t>(held.queue, 0x78);
    if (!cpu || cpu % alignof(UInt32) || cpu != field<uintptr_t>(held.queue, 0xe8) ||
        held.resources.writeback.range.start != field<UInt64>(held.queue, 0xf0))
        return nullptr;
    return reinterpret_cast<const volatile UInt32 *>(cpu);
}

const char *prepareSavedComputeQueue(const void *accelerator, const void *channel, const void *descriptor,
                                     PreparedComputeQueues &prepared, bool &awaitingRunlist) {
    const auto inspect = __atomic_load_n(&inspectNativeComputeQueue, __ATOMIC_ACQUIRE);
    auto *task = field<void *>(descriptor, 8);
    if (!inspect || !task || field<mach_vm_address_t>(task, 0) != replayTaskVtable ||
        field<const void *>(task, 0x10) != accelerator || field<UInt8>(task, 0x268) != 1)
        return "compute_queue_task";
    const auto *context = field<const void *>(task, 0x260);
    constexpr UInt32 QueueSlots = (0xa80 - 0x680) / sizeof(void *);
    const auto channelId = field<UInt32>(channel, 0x20);
    if (channelId >= QueueSlots || !context || field<mach_vm_address_t>(context, 0) != x5000ContextVtable ||
        field<const void *>(context, 0x28) != task)
        return "compute_queue_context";
    auto *queue = field<void *>(task, 0x680 + channelId * sizeof(void *));
    if (!queue)
        queue = getComputeQueue(task, channel);
    if (!queue)
        return "compute_queue_allocation";
    switch (inspect(accelerator, queue, context)) {
    case ComputeQueueState::Resident:
        return nullptr;
    case ComputeQueueState::AwaitingRunlist:
        awaitingRunlist = true;
        return nullptr;
    case ComputeQueueState::Invalid:
        return "compute_queue_binding";
    case ComputeQueueState::Detached:
        break;
    }
    if (prepared.find(queue) || prepared.count == PreparedComputeQueues::Capacity ||
        field<const void *>(queue, 0xc0) != channel ||
        __atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return "compute_queue_preparation";
    const auto cpu = field<uintptr_t>(queue, 0x78);
    const auto written = field<UInt64>(queue, 0x58);
    if (!cpu || cpu % alignof(UInt64) || cpu > UINTPTR_MAX - 16 ||
        cpu != field<uintptr_t>(queue, 0xe8) || !field<const void *>(queue, 0x68) ||
        field<uintptr_t>(queue, 0xf8) != cpu + 8 || field<uintptr_t>(queue, 0x108) != cpu + 16 ||
        (written && (__atomic_load_n(reinterpret_cast<const volatile UInt64 *>(cpu + 16), __ATOMIC_ACQUIRE) != written ||
         __atomic_load_n(reinterpret_cast<const volatile UInt32 *>(cpu + 8), __ATOMIC_ACQUIRE) != static_cast<UInt32>(written))))
        return "compute_queue_writeback";
    const auto stamp = __atomic_load_n(reinterpret_cast<const volatile UInt32 *>(cpu), __ATOMIC_ACQUIRE);
    thread_t available = nullptr;
    if (!__atomic_compare_exchange_n(&boundedQueuePrepare, &available, current_thread(), false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return "compute_queue_preparation";
    retainObject(queue);
    retainObject(task);
    const bool ready = prepareComputeQueue(queue);
    __atomic_store_n(&boundedQueuePrepare, thread_t{}, __ATOMIC_RELEASE);
    if (!ready) {
        releaseObject(queue);
        releaseObject(task);
        return "compute_queue_resources";
    }
    prepared.add({queue, task, stamp, written != 0});
    // Native addUserQueue starts its own workloop timer to install the
    // updated roster. Yield the accelerator before inspecting residency.
    awaitingRunlist = true;
    return nullptr;
}

bool holdComputeAddressSpace(ReplayLease &lease, const void *task, const void *context, bool capture,
                             DescriptorChecks &checks) {
    if (!descriptorCheck(checks, DescriptorMapWalk, __atomic_load_n(&computeMapListsBound, __ATOMIC_ACQUIRE)))
        return false;
    auto *heldTask = lease.tasks;
    while (heldTask && heldTask->task != task)
        heldTask = heldTask->next;
    if (!descriptorCheck(checks, DescriptorMapWalk, heldTask && heldTask->context == context))
        return false;
    auto &checked = capture ? heldTask->computeMappingsHeld : heldTask->computeMappingsRechecked;
    if (checked)
        return true;
    // Compute IBs can reference resources through shader state and GPU
    // pointers. Walk both native task map lists under the accelerator lock.
    constexpr UInt32 MaxMappings = 4096;
    constexpr size_t MapLists[] = {0x200, 0x1e8};
    const auto bytes = MaxMappings * sizeof(void *);
    auto **snapshot = static_cast<const void **>(IOMallocZero(bytes));
    if (!descriptorCheck(checks, DescriptorMapWalk, snapshot != nullptr))
        return false;
    bool valid = true;
    for (const auto offset : MapLists) {
        const auto *list = static_cast<const UInt8 *>(task) + offset;
        IOLockLock(replayMapTopology);
        const auto count = field<UInt32>(list, 0x10);
        const auto *map = field<const void *>(list, 0);
        UInt32 retained = 0;
        if (count <= MaxMappings) {
            while (map && retained < count) {
                retainObject(map);
                snapshot[retained++] = map;
                map = field<const void *>(map, 0x30);
            }
        }
        valid &= descriptorCheck(checks, DescriptorMapWalk, retained == count && !map);
        IOLockUnlock(replayMapTopology);
        for (UInt32 index = 0; index < retained; ++index) {
            map = snapshot[index];
            const bool owned = descriptorCheck(checks, DescriptorMapOwner,
                field<const void *>(map, 0x88) == lease.accelerator && field<const void *>(map, 0x90) == task);
            valid &= owned;
            if (owned && hasPtes(map)) {
                const auto range = mappingRange(map, field<UInt64>(map, 0x98));
                const bool rangeValid = descriptorCheck(checks, DescriptorMapRange, range.valid());
                const bool stable = descriptorCheck(checks, DescriptorMapRetiring, !blocksMapping(map));
                valid &= rangeValid && stable;
                if (rangeValid && stable) {
                    bool held = false;
                    if (capture) {
                        held = holdReplayMapping(lease, lease.accelerator, const_cast<void *>(task), context, map, range);
                    } else {
                        const auto *entry = lease.mappings;
                        while (entry && entry->mapping != map)
                            entry = entry->next;
                        ReplayMappingOwner current{};
                        held = entry && entry->task == task && readReplayMappingOwner(lease.accelerator,
                            const_cast<void *>(task), context, map, range, current) &&
                            entry->backing == current.backing &&
                            entry->resources.ownsAddress(current.allocator, current.reservation);
                    }
                    valid &= descriptorCheck(checks, DescriptorMapHold, held);
                } else {
                    checks.skipped |= DescriptorMapHold;
                }
            } else if (!owned) {
                checks.skipped |= DescriptorMapRange | DescriptorMapRetiring | DescriptorMapHold;
            }
            originalReleaseMap(const_cast<void *>(map));
        }
    }
    IOFree(snapshot, bytes);
    if (!valid)
        return false;
    checked = true;
    return true;
}

// The FIFO stores a borrowed pointer. Establish ownership by identity in
// the native pending list before reading or retaining the fence object.
UInt64 holdPendingBlockFence(const void *accelerator, const void *hardware, const void *descriptor,
                             UInt32 channelId, UInt32 stamp, const void *fence) {
    const auto *machine = field<const void *>(accelerator, 0x390);
    if (!replayFenceMachineVtable || !replayBlockFenceVtable || !machine ||
        field<mach_vm_address_t>(machine, 0) != replayFenceMachineVtable ||
        field<const void *>(machine, 0x10) != accelerator ||
        field<const void *>(machine, 0x18) != field<const void *>(accelerator, 0x380))
        return DescriptorAuxBinding;
    const auto *publisher = field<const void *>(descriptor, 0);
    if (!publisher)
        return DescriptorAuxSubmitter;
    auto *lock = field<IOLock *>(machine, 0x28);
    if (!lock || !IOLockTryLock(lock))
        return DescriptorAuxLock;

    constexpr size_t MaxPending = 4096;
    auto error = UInt64{DescriptorAuxSubmitter};
    size_t visited = 0;
    auto *submitter = field<const void *>(machine, 0x40);
    while (submitter && submitter != publisher && ++visited < MaxPending)
        submitter = field<const void *>(submitter, 0x538);
    if (submitter == publisher) {
        error = DescriptorAuxPending;
        visited = 0;
        auto *candidate = field<const void *>(submitter, 0x528);
        while (candidate && candidate != fence && ++visited < MaxPending)
            candidate = field<const void *>(candidate, 0xa8);
        if (candidate == fence) {
            if (field<mach_vm_address_t>(fence, 0) != replayBlockFenceVtable ||
                field<const void *>(fence, 0x10) != accelerator || field<const void *>(fence, 0xe8) != hardware ||
                field<const void *>(fence, 0xb8) != publisher || field<UInt64>(fence, 0x20)) {
                error = DescriptorAuxOwner;
            } else {
                error = DescriptorAuxEvent;
                for (size_t word = 0; word < 8; ++word) {
                    const auto event = field<UInt64>(fence, 0x68 + word * sizeof(UInt64));
                    if (static_cast<UInt32>(event) == channelId && static_cast<UInt32>(event >> 32) == stamp) {
                        retainObject(fence);
                        error = 0;
                        break;
                    }
                }
            }
        }
    }
    IOLockUnlock(lock);
    return error;
}

bool verifyReplayDescriptor(const void *accelerator, const void *hardware, const void *channel,
                            const void *descriptor, ReplayLease &batch, bool capture, DescriptorChecks &checks) {
    auto *lease = capture ? &batch : nullptr;
    const auto *hardwareChannel = field<const void *>(channel, 0xe8);
    const bool compute = computeReplayChannel(hardwareChannel);
    const auto *task = field<const void *>(descriptor, 8);
    const auto count = field<UInt32>(descriptor, 0x90);
    const auto stamp = field<UInt32>(descriptor, 0x2c);
    const bool taskBound = descriptorCheck(checks, DescriptorTask,
        task && field<mach_vm_address_t>(task, 0) == replayTaskVtable);
    const bool taskOwned = taskBound && descriptorCheck(checks, DescriptorTaskOwner,
        field<const void *>(task, 0x10) == accelerator);
    if (!taskBound)
        checks.skipped |= DescriptorTaskOwner;
    const bool countValid = descriptorCheck(checks, DescriptorCount, count <= 4);
    const auto *fence = field<const void *>(descriptor, 0x138);
    const auto channelId = field<UInt32>(channel, 0x20);
    const void *retainedFence = nullptr;
    if (capture && fence) {
        const auto error = holdPendingBlockFence(accelerator, hardware, descriptor, channelId, stamp, fence);
        checks.failed |= error;
        if (descriptorCheck(checks, DescriptorAux, !error))
            retainedFence = fence;
    } else if (!capture) {
        auto *held = batch.commands;
        while (held && (held->hardwareChannel != hardwareChannel || held->channelId != channelId || held->stamp != stamp))
            held = held->next;
        descriptorCheck(checks, DescriptorAux, held ? held->blockFence == fence : !fence);
    }

    void *context = nullptr;
    void *vmm = nullptr;
    UInt32 vmids[2]{};
    bool translations = taskOwned;
    if (taskOwned && (compute || field<UInt8>(task, 0x268) == 1)) {
        context = field<void *>(task, 0x260);
        translations = descriptorCheck(checks, DescriptorContext, field<UInt8>(task, 0x268) == 1 &&
            context && field<mach_vm_address_t>(context, 0) == x5000ContextVtable);
        if (translations) {
            const bool contextOwned = descriptorCheck(checks, DescriptorContextOwner,
                field<const void *>(context, 0x10) == hardware && field<const void *>(context, 0x28) == task);
            vmm = field<void *>(context, 0x18);
            const bool vmmBound = descriptorCheck(checks, DescriptorVmm, vmm &&
                field<mach_vm_address_t>(vmm, 0) == x5000VmmVtable && field<const void *>(vmm, 0x10) == hardware);
            translations = contextOwned && vmmBound;
        } else {
            checks.skipped |= DescriptorContextOwner | DescriptorVmm;
        }
        if (translations) {
            const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            bool stable = true;
            for (auto *mutation = VmidMutation::active; mutation; mutation = mutation->next)
                stable &= mutation->vmm != vmm;
            translations = descriptorCheck(checks, DescriptorVmidMutation, stable);
            for (UInt32 hub = 0; hub < 2; ++hub) {
                const auto vmid = field<UInt32>(context, 0x118 + hub * sizeof(UInt32));
                // The HIQ descriptor proves the PASID and page-table root
                // for compute. These slots are cached client VMIDs and may
                // be unassigned. Every assigned slot still needs its owner.
                const bool validSlot = vmid >= FirstClientVmid && vmid <= LastClientVmid;
                const bool slotOwned = validSlot && field<void *>(vmidSlot(vmm, hub, vmid), 0) == context;
                const bool accepted = (compute && !vmid) || slotOwned;
                translations &= descriptorCheck(checks, hub ? DescriptorMmVmid : DescriptorGfxVmid, accepted);
                if (!accepted)
                    checks.failed |= !vmid ? DescriptorVmidUnassigned :
                        validSlot ? DescriptorVmidOwnerMismatch : DescriptorVmidOutOfRange;
                vmids[hub] = vmid;
                if (compute && !vmid)
                    checks.unassignedVmids |= 1u << hub;
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        } else {
            checks.skipped |= DescriptorVmidMutation | DescriptorGfxVmid | DescriptorMmVmid;
        }
    } else if (!taskOwned) {
        checks.skipped |= DescriptorContext | DescriptorContextOwner | DescriptorVmm |
            DescriptorVmidMutation | DescriptorGfxVmid | DescriptorMmVmid;
    }

    ReplayUserQueue *userQueue = nullptr;
    bool completedBeforeReset = false;
    if (compute) {
        if (taskOwned && context && !(checks.failed & DescriptorContext))
            userQueue = savedComputeQueue(batch, channel, task, context, checks);
        else
            checks.skipped |= DescriptorQueue | DescriptorQueueIndex | DescriptorQueueOwner |
                DescriptorQueuePrepared | DescriptorQueueDoorbell;
        if (userQueue) {
            const auto ringWords = field<UInt32>(userQueue->queue, 0x30);
            const auto frameWords = field<UInt32>(hardwareChannel, 0xd8);
            const auto ringOffset = field<UInt32>(userQueue->queue, 0x54);
            const bool frameValid = descriptorCheck(checks, DescriptorFrame, frameWords == 0x80);
            const bool ringValid = descriptorCheck(checks, DescriptorRingSize, ringWords > 0x80 && ringWords % 0x80 == 0);
            descriptorCheck(checks, DescriptorRingCursor, ringOffset < ringWords);
            descriptorCheck(checks, DescriptorRingAlignment, ringOffset % 0x80 == 0);
            if (ringWords)
                descriptorCheck(checks, DescriptorRingPosition, userQueue->writePosition % ringWords == ringOffset);
            else
                checks.skipped |= DescriptorRingPosition;
            descriptorCheck(checks, DescriptorRingTail, field<UInt64>(userQueue->queue, 0x58) == userQueue->writePosition);
            if (capture) {
                // Each descriptor consumes a native frame even for stamp-only replay.
                if (frameValid && ringValid && descriptorCheck(checks, DescriptorRingCapacity,
                    userQueue->reservedWords < ringWords && frameWords < ringWords - userQueue->reservedWords))
                    userQueue->reservedWords += frameWords;
                else if (!frameValid || !ringValid)
                    checks.skipped |= DescriptorRingCapacity;
            }
            const auto *writeback = computeStamp(*userQueue);
            if (descriptorCheck(checks, DescriptorWriteback, writeback != nullptr) && capture) {
                const auto *prior = batch.preparation ? batch.preparation->find(userQueue->queue) : nullptr;
                completedBeforeReset = (prior && prior->published && static_cast<int32_t>(prior->stamp - stamp) >= 0) ||
                    (userQueue->writePosition && static_cast<int32_t>(__atomic_load_n(writeback, __ATOMIC_ACQUIRE) - stamp) >= 0);
            }
            if (!capture) {
                const auto *held = batch.commands;
                while (held && (held->hardwareChannel != hardwareChannel || held->userQueue != userQueue ||
                               held->channelId != field<UInt32>(channel, 0x20) || held->stamp != stamp))
                    held = held->next;
                descriptorCheck(checks, DescriptorCapturedCommand, held != nullptr);
            }
        } else {
            checks.skipped |= DescriptorFrame | DescriptorRingSize | DescriptorRingCursor | DescriptorRingTail |
                DescriptorRingAlignment | DescriptorRingPosition |
                DescriptorWriteback | (capture ? DescriptorRingCapacity : DescriptorCapturedCommand);
        }
    }
    bool taskHeld = translations;
    if (lease) {
        if (translations)
            taskHeld = descriptorCheck(checks, DescriptorTaskHold, holdReplayTask(*lease, const_cast<void *>(task), vmm, context, vmids));
        else
            checks.skipped |= DescriptorTaskHold;
    }
    if (compute) {
        if (userQueue && taskHeld)
            holdComputeAddressSpace(batch, task, context, capture, checks);
        else
            checks.skipped |= DescriptorMapWalk | DescriptorMapOwner | DescriptorMapRange | DescriptorMapRetiring | DescriptorMapHold;
    }
    RenoirVm::GpuVaRange intervals[4]{};
    if (!countValid)
        checks.skipped |= DescriptorIbRange | DescriptorIbMap | (capture ? DescriptorIbHold : 0ull);
    for (UInt32 index = 0; countValid && index < count; ++index) {
        const auto *ib = static_cast<const UInt8 *>(descriptor) + 0x98 + index * 0x28;
        const auto dwords = field<UInt32>(ib, 4);
        if (!dwords)
            continue;
        const RenoirVm::GpuVaRange range{field<UInt64>(ib, 0x10), UInt64(dwords) * sizeof(UInt32)};
        intervals[index] = range;
        const bool span = descriptorCheck(checks, DescriptorIbRange, dwords <= 0xfffff && !(range.start & 3) && range.valid());
        if (!span || !taskOwned) {
            checks.skipped |= DescriptorIbMap | (capture ? DescriptorIbHold : 0ull);
            continue;
        }
        RenoirVm::GpuVaRange owned{};
        ReplayMapLookupFailure failure{};
        const auto *map = findOwnedReplayMapping(accelerator, task, range, owned, true, &failure);
        if (failure != ReplayMapLookupFailure::None)
            checks.failed |= DescriptorIbMapMissing << (static_cast<UInt8>(failure) - 1);
        if (descriptorCheck(checks, DescriptorIbMap, map != nullptr)) {
            if (lease && taskHeld)
                descriptorCheck(checks, DescriptorIbHold,
                    holdReplayMapping(*lease, accelerator, const_cast<void *>(task), context, map, owned));
            else if (lease)
                checks.skipped |= DescriptorIbHold;
            if (originalReleaseMap)
                originalReleaseMap(const_cast<void *>(map));
            else
                releaseObject(map);
        } else if (lease) {
            checks.skipped |= DescriptorIbHold;
        }
    }
    if (lease) {
        const auto *ring = userQueue ? userQueue->queue : field<const void *>(hardwareChannel, 0x30);
        if (!compute) {
            const auto *ringTable = ring ? field<const mach_vm_address_t *>(ring, 0) : nullptr;
            descriptorCheck(checks, DescriptorRealtimeRing, ringTable && ringTable[0x168 / sizeof(*ringTable)] ==
                __atomic_load_n(&replayRingHead, __ATOMIC_ACQUIRE));
        }
        if (checks.failed) {
            checks.skipped |= DescriptorCommandHold;
            if (retainedFence)
                releaseObject(retainedFence);
            return false;
        }
        auto *storage = IOMallocZero(sizeof(ReplayCommand));
        if (!descriptorCheck(checks, DescriptorCommandHold, storage != nullptr)) {
            if (retainedFence)
                releaseObject(retainedFence);
            return false;
        }
        auto *command = new (storage) ReplayCommand{
            hardwareChannel, field<UInt64>(channel, 0x198),
            field<UInt32>(channel, 0x20), stamp, count,
            {vmids[0], vmids[1]}, {}, lease->commands,
        };
        command->ring = ring;
        command->blockFence = retainedFence;
        command->userQueue = userQueue;
        command->completedBeforeReset = completedBeforeReset;
        retainObject(hardwareChannel);
        retainObject(ring);
        __builtin_memcpy(command->ib, intervals, sizeof(intervals));
        lease->commands = command;
    }
    return !checks.failed;
}

struct SavedFifo {
    uintptr_t first, end, tail;
    size_t stride;

    uintptr_t next(uintptr_t cursor) const {
        return cursor + stride == end ? first : cursor + stride;
    }
};

bool selectSavedFifo(const void *accelerator, const void *channel, SavedFifo ring,
                     uintptr_t &candidate, size_t &count) {
    if (!ring.first || ring.end <= ring.first || ring.stride != 0x190 ||
        (ring.end - ring.first) % ring.stride || (ring.end - ring.first) / ring.stride > 0x400 ||
        ring.tail < ring.first || ring.tail >= ring.end || (ring.tail - ring.first) % ring.stride)
        return false;
    const auto *channelTable = field<const mach_vm_address_t *>(channel, 0);
    const auto *machine = field<const void *>(accelerator, 0x380);
    const auto *table = machine ? field<const mach_vm_address_t *>(machine, 0) : nullptr;
    if (!channelTable || !replayPruneRing || channelTable[0x1b8 / sizeof(*channelTable)] != replayPruneRing ||
        !table || !replayTestEvent || !replayTestEventUnlocked ||
        table[0x190 / sizeof(*table)] != replayTestEvent ||
        table[0x180 / sizeof(*table)] != replayTestEventUnlocked)
        return false;
    // Native prune starts at the producer cursor, scans a contiguous
    // completed prefix and can return a full ring when the first test fails.
    // Only already-cleared event words prove that native must skip an entry.
    // A logical timestamp may be fabricated during native reset, so every
    // entry after the certified prefix retains the normal ownership checks.
    candidate = ring.tail;
    count = (ring.end - ring.first) / ring.stride;
    while (count) {
        bool cleared = true;
        for (size_t slot = 0; slot < 8; ++slot) {
            const auto *index = reinterpret_cast<const UInt32 *>(candidate + 0x30 + slot * sizeof(UInt64));
            cleared &= __atomic_load_n(index, __ATOMIC_ACQUIRE) == UINT32_MAX;
        }
        if (!cleared)
            break;
        candidate = ring.next(candidate);
        --count;
    }
    return true;
}


// Reconstruct the native logical pruning boundary without executing Fast2
// or changing its cache. The backing words are software-writable, so this
// observation cannot prove that a descriptor's DMA has retired.
bool sampleLogicalFifo(const void *accelerator, SavedFifo ring, size_t &remaining) {
    if (field<UInt32>(accelerator, 0xdc8))
        return false;
    const auto *machine = field<const void *>(accelerator, 0x380);
    const auto count = field<UInt32>(machine, 0x30);
    const auto *const *backing = field<const UInt32 *const *>(machine, 0x28);
    constexpr UInt32 MaxStamps = 128;
    if (count > MaxStamps || !backing)
        return false;
    UInt32 cached[MaxStamps];
    for (UInt32 index = 0; index < count; ++index) {
        const auto *cache = reinterpret_cast<const UInt32 *>(
            static_cast<const UInt8 *>(machine) + 0xf8 + index * 0x18);
        cached[index] = __atomic_load_n(cache, __ATOMIC_ACQUIRE);
    }

    const auto reached = [](UInt32 have, UInt32 required) {
        return static_cast<int32_t>(required - have) <= 0;
    };
    remaining = (ring.end - ring.first) / ring.stride;
    for (auto cursor = ring.tail; remaining; cursor = ring.next(cursor), --remaining) {
        for (unsigned slot = 0; slot < 8; ++slot) {
            const auto *word = reinterpret_cast<const UInt64 *>(cursor + 0x30 + slot * sizeof(UInt64));
            const auto event = __atomic_load_n(word, __ATOMIC_ACQUIRE);
            const auto index = static_cast<UInt32>(event);
            if (index == UINT32_MAX)
                continue;
            if (index >= count || !backing[index])
                return false;
            const auto required = static_cast<UInt32>(event >> 32);
            if (reached(cached[index], required))
                continue;
            cached[index] = __atomic_load_n(backing[index], __ATOMIC_ACQUIRE);
            if (!reached(cached[index], required))
                return !field<UInt32>(accelerator, 0xdc8);
        }
    }
    return !field<UInt32>(accelerator, 0xdc8);
}

// The cache and its backing word are native logical completion observations.
// X5000 can advance stamp memory in software. Neither reading authorizes retirement.
void reportFifoSlot(const void *accelerator, const void *channel, SavedFifo ring,
                    uintptr_t cursor, const char *role) {
    const auto *machine = field<const void *>(accelerator, 0x380);
    const auto stampCount = field<UInt32>(machine, 0x30);
    const auto *const *backing = field<const UInt32 *const *>(machine, 0x28);
    const auto channelId = field<UInt32>(channel, 0x20);
    const auto channelCount = field<UInt32>(accelerator, 0x1e78);
    const auto *entry = reinterpret_cast<const void *>(cursor);
    const auto slot = static_cast<unsigned>((cursor - ring.first) / ring.stride);
    appendFifoTrace("Renoir mode2-fifo slot channel=%u slot=%u role=%s publisher=%u descriptor_stamp=%#x "
          "submitter=%u task=%u ibs=%u aux=%u epoch=%llu\n", channelId, slot, role,
          field<UInt32>(entry, 0x28), field<UInt32>(entry, 0x2c),
          field<const void *>(entry, 0) != nullptr, field<const void *>(entry, 8) != nullptr,
          field<UInt32>(entry, 0x90), field<const void *>(entry, 0x138) != nullptr,
          RenoirVm::hardwareResetEpoch.generation());
    for (unsigned slotIndex = 0; slotIndex < 8; ++slotIndex) {
        const auto *event = reinterpret_cast<const UInt64 *>(cursor + 0x30 + slotIndex * sizeof(UInt64));
        const auto value = __atomic_load_n(event, __ATOMIC_ACQUIRE);
        const auto index = static_cast<UInt32>(value);
        if (index == UINT32_MAX)
            continue;
        if (stampCount > 128 || index >= stampCount) {
            appendFifoTrace("Renoir mode2-fifo event channel=%u slot=%u word=%u index=%u invalid=1\n",
                  channelId, slot, slotIndex, index);
            continue;
        }
        const auto *cache = reinterpret_cast<const UInt32 *>(
            static_cast<const UInt8 *>(machine) + 0xf8 + index * 0x18);
        const auto *word = backing ? backing[index] : nullptr;
        const auto *source = index < channelCount ?
            field<const void *>(accelerator, 0x1a78 + index * sizeof(void *)) : nullptr;
        const bool softwareAlias = source && word && word == field<const UInt32 *>(source, 0x1b0);
        const auto generation = RenoirVm::hardwareResetEpoch.available();
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto &completion = schedulerCompletions[index];
        const bool observed = word && completion.backing == word && generation && generation == completion.generation &&
            completion.lifetime == schedulerObservationLifetime() && completion.source.valid();
        const auto observedFirst = observed ? completion.first : 0;
        const auto observedLast = observed ? completion.last : 0;
        const auto observedFence = observed ? completion.hardwareStamp : 0;
        const bool exact = observed && completion.history.contains(static_cast<UInt32>(value >> 32));
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        appendFifoTrace("Renoir mode2-fifo event channel=%u slot=%u word=%u index=%u stamp=%#x cached=%#x "
              "allocated=%#x logged_submission=%#x backing_present=%u backing_word=%#x software_alias=%u "
              "scheduler_hw_observed=%u scheduler_hw_exact=%u scheduler_hw_first=%#x scheduler_hw_last=%#x scheduler_hw_fence=%#x\n",
              channelId, slot, slotIndex, index, static_cast<UInt32>(value >> 32),
              __atomic_load_n(cache, __ATOMIC_ACQUIRE), __atomic_load_n(cache + 1, __ATOMIC_ACQUIRE),
              __atomic_load_n(cache + 3, __ATOMIC_ACQUIRE), word != nullptr, word ? __atomic_load_n(word, __ATOMIC_ACQUIRE) : 0, softwareAlias,
              observed, exact, observedFirst, observedLast, observedFence);
    }
}

// A native logical prefix becomes excludable only when every populated
// event in it is tied to an exact hardware-observed stamp. Invoke the bound
// native test on just those events, leaving the producer and pending slots
// unchanged. Later capture and replay consume the already-cleared prefix.
bool clearWitnessedFifoPrefix(const void *accelerator, const void *channel, SavedFifo ring,
                              uintptr_t cursor, size_t count, bool trace) {
    const auto generation = RenoirVm::hardwareResetEpoch.available();
    const auto lifetime = schedulerObservationLifetime();
    auto *machine = field<void *>(accelerator, 0x380);
    const auto *table = field<const mach_vm_address_t *>(machine, 0);
    const auto channelId = field<UInt32>(channel, 0x20);
    const auto channelCount = field<UInt32>(accelerator, 0x1e78);
    const auto stampCount = field<UInt32>(machine, 0x30);
    const auto *const *backing = field<const UInt32 *const *>(machine, 0x28);
    if (!generation || field<UInt32>(accelerator, 0xdc8) || !replayCleanEvent ||
        table[0x148 / sizeof(*table)] != replayCleanEvent || !backing || stampCount > arrsize(schedulerCompletions))
        return false;

    RenoirAdmission::FifoPrefixProof proof{};
    size_t missed = 0;
    UInt32 firstMissingIndex = UINT32_MAX;
    UInt32 firstMissingStamp = 0;
    auto entry = cursor;
    for (size_t slot = 0; slot < count; ++slot, entry = ring.next(entry)) {
        RenoirAdmission::BindingWitness entryProof{};
        const auto *words = reinterpret_cast<const UInt64 *>(entry + 0x30);
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        for (size_t i = 0; i < 8; ++i) {
            const auto value = __atomic_load_n(words + i, __ATOMIC_ACQUIRE);
            const auto index = static_cast<UInt32>(value);
            const auto stamp = static_cast<UInt32>(value >> 32);
            if (index == UINT32_MAX)
                continue;
            const auto *source = index < channelCount ?
                field<const void *>(accelerator, 0x1a78 + index * sizeof(void *)) : nullptr;
            const auto *word = index < stampCount ? backing[index] : nullptr;
            // A different channel's allocation lifetime cannot be inferred
            // from this descriptor's slot. Only its own published event is
            // eligible for this certified prefix.
            if (index == channelId && source == channel && word && word == field<const UInt32 *>(source, 0x1b0) &&
                field<UInt32>(reinterpret_cast<const void *>(entry), 0x28) == channelId &&
                field<UInt32>(reinterpret_cast<const void *>(entry), 0x2c) == stamp) {
                const auto &witness = schedulerCompletions[index];
                if (witness.backing == word && witness.generation == generation && witness.lifetime == lifetime &&
                    witness.source.valid() && (!entryProof.serial || entryProof.same(witness.source)) &&
                    witness.history.contains(stamp)) {
                    entryProof = witness.source;
                    continue;
                }
            }
            if (!missed++) {
                firstMissingIndex = index;
                firstMissingStamp = stamp;
            }
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (!proof.accept(entryProof)) return false;
    }

    if (trace)
        appendFifoTrace("Renoir mode2-fifo hardware_prefix channel=%u slots=%lu missing_words=%lu "
                        "first_missing_index=%u first_missing_stamp=%#x\n",
                        channelId, count, missed, firstMissingIndex, firstMissingStamp);
    if (missed || !proof.valid())
        return false;

    using TestEvent = bool (*)(void *, void *);
    auto test = reinterpret_cast<TestEvent>(replayTestEvent);
    for (entry = cursor; count; --count, entry = ring.next(entry)) {
        if (!proof.valid() || RenoirVm::hardwareResetEpoch.available() != generation || schedulerObservationLifetime() != lifetime ||
            field<UInt32>(accelerator, 0xdc8) || !test(machine, reinterpret_cast<void *>(entry + 0x30)))
            return false;
    }
    return proof.valid() && RenoirVm::hardwareResetEpoch.available() == generation && schedulerObservationLifetime() == lifetime &&
        !field<UInt32>(accelerator, 0xdc8);
}

bool supportsSavedReplay(const void *hardwareChannel) {
    const auto *table = field<const mach_vm_address_t *>(hardwareChannel, 0);
    for (size_t kind = ReplayPm4; kind < ReplayChannelCount; ++kind) {
        if (kind == ReplayCompute && !__atomic_load_n(&computeReplayBound, __ATOMIC_ACQUIRE))
            continue;
        const auto &binding = replayChannels[kind];
        if (table && table == binding.table && table[0x148 / sizeof(*table)] == binding.predicate &&
            table[0x2f8 / sizeof(*table)] == binding.commit)
            return true;
    }
    return false;
}

const char *savedReplayBlocker(const LockedWorkloop &scope, ReplayLease *lease, bool capture,
                               PreparedComputeQueues *preparation, bool *awaitingRunlist) {
    const auto replay = __atomic_load_n(&replayBuffersEntry, __ATOMIC_ACQUIRE);
    const auto *accelerator = scope.accelerator();
    if (!replay || !findReplayMap ||
        !__atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE) || !replayTaskVtable ||
        field<mach_vm_address_t>(accelerator, 0) != __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE))
        return "saved_replay_bindings";
    const auto *hardware = field<const void *>(accelerator, 0x1a38);
    const auto channels = field<UInt32>(accelerator, 0x1e78);
    constexpr size_t channelSlots = (0x1e78 - 0x1a78) / sizeof(void *);
    if (!hardware || channels > channelSlots)
        return "saved_replay_channels";
    DescriptorChecks totals[ReplayChannelCount]{};
    const auto traceLock = IOSimpleLockLockDisableInterrupt(eventsLock);
    const bool traceFifo = fifoTraceLock && trial.accelerator == accelerator &&
        (trial.phase == TrialPhase::Held || trial.phase == TrialPhase::Running) && !fifoTraceSampled[capture];
    if (traceFifo)
        fifoTraceSampled[capture] = true;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, traceLock);
    if (traceFifo)
        appendFifoTrace("Renoir mode2-fifo preflight physical_idle_preparation=%u native_reset_state=%u epoch=%llu\n",
                        !capture, field<UInt32>(accelerator, 0xdc8), RenoirVm::hardwareResetEpoch.generation());
    const char *blocker = nullptr;
    for (UInt32 index = 0; index < channels; ++index) {
        const auto *channel = field<const void *>(accelerator, 0x1a78 + index * sizeof(void *));
        if (!channel || !field<const void *>(channel, 0xe8))
            continue;
        const auto *hwChannel = field<const void *>(channel, 0xe8);
        const auto *table = field<const mach_vm_address_t *>(channel, 0);
        const auto first = field<uintptr_t>(channel, 0x98);
        const auto end = field<uintptr_t>(channel, 0xa0);
        const auto head = field<uintptr_t>(channel, 0x78);
        const auto tail = field<uintptr_t>(channel, 0x80);
        constexpr UInt32 stride = 0x190;
        const auto inRing = [first, end](uintptr_t pointer) {
            return pointer >= first && pointer < end && (pointer - first) % stride == 0;
        };
        if (field<const void *>(channel, 0x18) != accelerator || field<const void *>(channel, 0x5c8) != hardware ||
            !table || table[0x250 / sizeof(*table)] != replay ||
            !first || end <= first || (end - first) % stride || (end - first) / stride > 0x400 ||
            field<UInt32>(channel, 0x8c) != stride || !inRing(head) || !inRing(tail))
        {
            blocker = "saved_fifo_layout";
            continue;
        }
        const SavedFifo ring{first, end, tail, stride};
        uintptr_t cursor = 0;
        size_t remaining = 0;
        if (!selectSavedFifo(accelerator, channel, ring, cursor, remaining)) {
            blocker = "saved_fifo_events";
            continue;
        }
        const auto previousScanDistance = (tail >= head ? tail - head : end - head + tail - first) / stride;
        size_t logicalRemaining = 0;
        const bool beforeReset = capture || preparation;
        const bool logicalSampled = beforeReset && (!remaining || sampleLogicalFifo(accelerator, ring, logicalRemaining));
        if (traceFifo) {
            appendFifoTrace("Renoir mode2-fifo window channel=%u capacity=%lu head=%lu producer=%lu candidate=%lu "
                  "candidates=%lu logical_valid=%u logical_candidates=%lu cursor_distance=%lu "
                  "publications_counter=%llu native_reset_state=%u capture=%u\n",
                  field<UInt32>(channel, 0x20), (end - first) / stride, (head - first) / stride,
                  (tail - first) / stride, (cursor - first) / stride, remaining, logicalSampled, logicalRemaining,
                  previousScanDistance, field<UInt64>(channel, 0x70), field<UInt32>(accelerator, 0xdc8), capture);
            if (remaining)
                reportFifoSlot(accelerator, channel, ring, cursor, "first_candidate");
            if (remaining > 1)
                reportFifoSlot(accelerator, channel, ring, (tail == first ? end : tail) - stride, "last_candidate");
            if (logicalSampled && logicalRemaining < remaining) {
                const auto capacity = (end - first) / stride;
                const auto logicalSlot = ((tail - first) / stride + capacity - logicalRemaining) % capacity;
                const auto previous = (logicalSlot + capacity - 1) % capacity;
                reportFifoSlot(accelerator, channel, ring, first + previous * stride, "last_logically_pruned");
                if (logicalRemaining)
                    reportFifoSlot(accelerator, channel, ring, first + logicalSlot * stride, "first_logical_candidate");
            }
        }
        if (!remaining)
            continue;
        // A logical completion without a cleared event may hide a stale
        // task pointer. Stop before touching the descriptor until retirement
        // is independently proven. The old scan cursor is only a diagnostic.
        if (beforeReset && (!logicalSampled || logicalRemaining > remaining)) {
            blocker = "saved_fifo_events";
            continue;
        }
        if (beforeReset && logicalRemaining != remaining) {
            if (!preparation || !clearWitnessedFifoPrefix(accelerator, channel, ring, cursor, remaining - logicalRemaining, traceFifo) ||
                !selectSavedFifo(accelerator, channel, ring, cursor, remaining) || remaining != logicalRemaining) {
                blocker = "saved_fifo_retirement_unproven";
                continue;
            }
            if (!remaining)
                continue;
        }
        // Preserve the prior limit as a fail-closed restriction until a
        // producer lifetime witness supports candidates beyond that limit.
        if (remaining > previousScanDistance) {
            blocker = "saved_fifo_lifetime_unproven";
            continue;
        }
        if (!supportsSavedReplay(hwChannel)) {
            blocker = "saved_channel_binding";
            continue;
        }
        const auto *hardwareTable = field<const mach_vm_address_t *>(hwChannel, 0);
        const auto kind = computeReplayChannel(hwChannel) ? ReplayCompute :
            hardwareTable == replayChannels[ReplaySdma].table ? ReplaySdma : ReplayPm4;
        for (; remaining; --remaining, cursor = ring.next(cursor)) {
            const auto *descriptor = reinterpret_cast<const void *>(cursor);
            if (preparation) {
                if (computeReplayChannel(hwChannel)) {
                    if (const auto *preparationBlocker = prepareSavedComputeQueue(
                            accelerator, channel, descriptor, *preparation, *awaitingRunlist))
                        return preparationBlocker;
                }
            } else {
                DescriptorChecks checks{};
                if (!verifyReplayDescriptor(accelerator, hardware, channel, descriptor, *lease, capture, checks) && !blocker)
                    blocker = "saved_descriptor_ownership";
                totals[kind].failed |= checks.failed;
                totals[kind].skipped |= checks.skipped;
                totals[kind].unassignedVmids |= checks.unassignedVmids;
            }
        }
    }
    if (lease) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (trial.phase == TrialPhase::Running && trial.accelerator == accelerator) {
            for (size_t kind = 0; kind < ReplayChannelCount; ++kind) {
                descriptorTrialChecks[kind].failed |= totals[kind].failed;
                descriptorTrialChecks[kind].skipped |= totals[kind].skipped;
                descriptorTrialChecks[kind].unassignedVmids |= totals[kind].unassignedVmids;
            }
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }
    return blocker;
}

template <typename Match, typename Defer>
bool deferReplayMapping(Match match, Defer defer) {
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    for (auto *lease = replayLeases; lease; lease = lease->next) {
        for (auto *entry = lease->mappings; entry; entry = entry->next) {
            if (match(*entry)) {
                defer(*entry);
                lease->deferred = true;
                IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                return true;
            }
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return false;
}

bool deferReplayUnwire(void *backing, Operation unwire) {
    return deferReplayMapping([backing](const ReplayMapping &entry) { return entry.backing == backing; },
                              [unwire](ReplayMapping &entry) { entry.unwire = unwire; });
}

void releaseReplayPtes(void *mapping) {
    const ReplayMapMutation mutation;
    if (!deferReplayMapping([mapping](const ReplayMapping &entry) { return entry.mapping == mapping; },
                            [](ReplayMapping &entry) { entry.releasePtes = true; }) &&
        !deferStandalonePte(mapping, false, nullptr, nullptr, 0, false, true))
        releasePte(mapping);
}

void freeReplayAddress(void *mapping) {
    const ReplayMapMutation mutation;
    if (!deferReplayMapping([mapping](const ReplayMapping &entry) { return entry.mapping == mapping; },
                            [](ReplayMapping &entry) { entry.freeAddress = true; }) &&
        !deferStandalonePte(mapping, true))
        originalFreeReplayAddress(mapping);
}

void unwireReplayVidMemory(void *memory) {
    const ReplayMapMutation mutation;
    if (!deferReplayUnwire(memory, originalReplayVidUnwire) &&
        !deferStandaloneBacking(memory, originalReplayVidUnwire, true))
        originalReplayVidUnwire(memory);
}

void unwireReplayRemoteMemory(void *memory) {
    const ReplayMapMutation mutation;
    if (!deferReplayUnwire(memory, originalReplayRemoteUnwire) &&
        !deferStandaloneBacking(memory, originalReplayRemoteUnwire, true))
        originalReplayRemoteUnwire(memory);
}

bool deferReplayDeallocate(void *task, const void *map, UInt64 address, TaskDeallocate deallocate) {
    return deferReplayMapping([task, map, address](const ReplayMapping &entry) {
        return entry.task == task && entry.mapping == map && entry.resources.heldRange().start == address;
    }, [address, deallocate](ReplayMapping &entry) {
        entry.deallocate = deallocate;
        entry.deallocateAddress = address;
    });
}

void dropReplayLeases(ReplayLease *leases) {
    // Called only after an unstarted capture or after the batch's consumers
    // have been reconciled. Merge teardown that was deferred in different
    // epochs, and keep every reference through the native operations.
    for (auto *lease = leases; lease; lease = lease->next) {
        for (auto *entry = lease->mappings; entry; entry = entry->next) {
            for (auto *older = lease->next; older; older = older->next) {
                for (auto *other = older->mappings; other; other = other->next) {
                    if (other->mapping == entry->mapping) {
                        entry->releasePtes |= other->releasePtes;
                        entry->freeAddress |= other->freeAddress;
                        if (!entry->deallocate && other->deallocate) {
                            entry->deallocate = other->deallocate;
                            entry->deallocateAddress = other->deallocateAddress;
                        }
                        other->releasePtes = other->freeAddress = false;
                        other->deallocate = nullptr;
                    }
                    if (other->backing == entry->backing && other->unwire) {
                        entry->unwire = other->unwire;
                        other->unwire = nullptr;
                    }
                }
            }
            auto *mapping = const_cast<void *>(entry->mapping);
            if (entry->releasePtes)
                releasePte(mapping);
            if (entry->freeAddress)
                originalFreeReplayAddress(mapping);
            else if (entry->deallocate)
                entry->deallocate(entry->task, mapping, entry->deallocateAddress);
        }
    }
    for (auto *lease = leases; lease; lease = lease->next) {
        for (auto *entry = lease->mappings; entry; entry = entry->next) {
            if (entry->unwire)
                entry->unwire(entry->backing);
        }
    }
    while (auto *lease = leases) {
        leases = lease->next;
        while (auto *entry = lease->tasks) {
            lease->tasks = entry->next;
            for (auto *older = leases; entry->context && older; older = older->next) {
                for (auto *other = older->tasks; other; other = other->next) {
                    if (other->context != entry->context)
                        continue;
                    if (other->close)
                        entry->close = other->close;
                    if (other->release)
                        entry->release = other->release;
                    other->close = other->release = nullptr;
                }
            }
            if (entry->close)
                entry->close(entry->vmm, entry->context);
            else if (entry->release)
                entry->release(entry->vmm, entry->context);
            if (entry->context)
                releaseObject(entry->context);
            releaseObject(entry->task);
            IOFree(entry, sizeof(*entry));
        }
        while (auto *entry = lease->mappings) {
            lease->mappings = entry->next;
            entry->resources.settle(RenoirVm::Outcome::Completed);
            entry->~ReplayMapping();
            IOFree(entry, sizeof(*entry));
        }
        while (auto *command = lease->commands) {
            lease->commands = command->next;
            if (command->blockFence)
                releaseObject(command->blockFence);
            releaseObject(command->ring);
            releaseObject(command->hardwareChannel);
            IOFree(command, sizeof(*command));
        }
        while (auto *queue = lease->userQueues) {
            lease->userQueues = queue->next;
            releaseObject(queue->queue);
            IOFree(queue, sizeof(*queue));
        }
        releaseObject(lease->accelerator);
        IOFree(lease, sizeof(*lease));
    }
}

// Apple walks these levels relative to context +0x80 and uses the map's
// +0x168 size, independently of the size used by IOAccelTask::deallocate.
size_t sdmaBlockReservation(void *context, RenoirVm::GpuVaRange range) {
    constexpr uint64_t levelSpans[] = {0x10000000, 0x10000, 0x1000};
    const auto base = field<UInt64>(context, 0x80);
    const auto limit = field<UInt64>(context, 0x88);
    const auto *levels = field<const UInt64 *>(context, 0xd8);
    if (!range.fits(base, limit) ||
        !levels || (((range.start - base) | range.size) & (levelSpans[2] - 1)))
        return 0;
    for (size_t level = 0; level < arrsize(levelSpans); ++level) {
        if (levels[level * (0x20 / sizeof(UInt64))] != levelSpans[level])
            return 0;
    }

    const auto first = range.start - base;
    const auto last = first + range.size - 1;
    // The root can retire once. Each touched interval below it can retire
    // one child allocation, even if every touched PTE was previously empty.
    return 3 + (last / levelSpans[0] - first / levelSpans[0]) +
               (last / levelSpans[1] - first / levelSpans[1]);
}

void releaseGartAddress(void *allocator, RenoirVm::GpuVaRange range) {
    using Release = void (*)(void *, uint64_t, uint64_t);
    const auto *table = *static_cast<const uintptr_t *const *>(allocator);
    reinterpret_cast<Release>(table[0x128 / sizeof(uintptr_t)])(allocator, range.start, range.size);
}

void walkRetirementPtes(Pending pending, const Owner &active, void *standalone = nullptr) {
    // Match the temporary native prepare reference and reload the map list
    // after every release. A release can call back into the backing object.
    // Keep the handoff visible through that recursion and until settlement.
    auto *memory = pending.memory;
    auto &prepared = field<UInt32>(memory, 0x10);
    ++prepared;
    if (standalone) {
        releasePte(standalone);
    } else {
        for (int index = 0; index < field<int16_t>(memory, 0x5a); ++index) {
            auto *map = mapping(memory, index);
            if (hasPtes(map))
                releasePte(map);
        }
    }
    --prepared;
    active.endPteRelease(pending);
}

DeferredUnwire **unwireRecordLink(const void *memory) {
    const auto address = reinterpret_cast<uintptr_t>(memory);
    auto **link = &unwireRecords[((address >> 4) ^ (address >> 12)) % UnwireBuckets];
    while (*link && (*link)->pending.memory != memory)
        link = &(*link)->next;
    return link;
}

DeferredUnwire *findUnwireRecord(const void *memory) {
    return *unwireRecordLink(memory);
}

void beginUnwireHandoff(DeferredUnwire &record, Pending pending) {
    record.pending = pending;
    record.queueing = true;
    record.nextPending = pendingUnwires;
    pendingUnwires = &record;
    __atomic_fetch_add(&queuedUnwires, 1, __ATOMIC_RELEASE);
}

bool queuedUnwire(const void *memory) {
    if (!__atomic_load_n(&queuedUnwires, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *record = findUnwireRecord(memory);
    const bool queued = record && (record->queued || record->queueing);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return queued;
}

bool hasDeferredUnwire(const void *accelerator) {
    for (const auto *record = pendingUnwires; record; record = record->nextPending) {
        if (record->pending.accelerator == accelerator)
            return true;
    }
    return false;
}

bool hasLiveUnwireCall(const void *memory, thread_t thread = nullptr) {
    for (const auto *call = liveUnwireCalls; call; call = call->next) {
        if (call->memory == memory && (!thread || call->thread == thread))
            return true;
    }
    return false;
}

void liveUnwireOperation(void *memory, Operation original) {
    if (!nativeWakeRequired() || !__atomic_load_n(&unwireLifetimeRoutesReady, __ATOMIC_ACQUIRE)) {
        original(memory);
        return;
    }
    LiveUnwireCall call{memory, current_thread()};
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    call.next = liveUnwireCalls;
    liveUnwireCalls = &call;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    original(memory);
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto **link = &liveUnwireCalls;
    while (*link != &call)
        link = &(*link)->next;
    *link = call.next;
    const auto *record = findUnwireRecord(memory);
    if (record && record->queued)
        requestDeferredUnwire(record->pending.accelerator);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void completeSysMemory(void *memory) {
    liveUnwireOperation(memory, originalCompleteSysMemory);
}

void decrementWireCount(void *memory) {
    liveUnwireOperation(memory, originalDecrementWireCount);
}

void freeSysMemory(void *memory) {
    if (__atomic_load_n(&unwireLifetimeRoutesReady, __ATOMIC_ACQUIRE)) {
        DeferredUnwire *record = nullptr;
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **entry = unwireRecordLink(memory);
        if (*entry) {
            record = *entry;
            if (record->queued || record->queueing) {
                // The handoff owns destruction while it still has a native
                // release to discharge. Keep the attachment and record live.
                IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                return;
            }
            *entry = record->next;
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (record)
            IOFree(record, sizeof(*record));
    }
    originalFreeSysMemory(memory);
}

inline void unwire(void *memory) {
    const ReplayMapMutation mutation;
    if (queuedUnwire(memory) || deferReplayUnwire(memory, originalUnwire) ||
        deferStandaloneBacking(memory, originalUnwire, false))
        return;
    const auto *active = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
    if (!active) {
        originalUnwire(memory);
        return;
    }

    const auto pending = snapshot(memory);
    const auto acceleratorTable = __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE);
    if (nativeWakeRequired() && (!pending.accelerator ||
        field<mach_vm_address_t>(pending.accelerator, 0) != acceleratorTable)) {
        originalUnwire(memory);
        return;
    }
    if (!pending.dmaCommand && !nativeWakeRequired()) {
        originalUnwire(memory);
        return;
    }
    const ScopedWakeHold wake{pending.accelerator ? field<void *>(pending.accelerator, 0x1a38) : nullptr};
    if (!wake.ready() || (nativeWakeRequired() && !RenoirVm::hardwareResetEpoch.available())) {
        if (!deferOwnedUnwire(pending) && !deferStandaloneBacking(memory, originalUnwire, true) &&
            !deferLiveUnwire(pending))
            originalUnwire(memory);
        return;
    }
    auto handoff = __atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) ? active->begin(pending) : Handoff::Native;
    if (handoff == Handoff::Native) {
        const auto admission = prepareRetirement(pending, wake);
        if (admission == Admission::Reentrant)
            return;
        if (admission == Admission::Owned)
            handoff = Handoff::RetirePtes;
    }
    if (handoff == Handoff::Native) {
        if (nativeWakeRequired()) {
            for (int index = 0; index < field<int16_t>(memory, 0x5a); ++index) {
                if (hasPtes(mapping(memory, index))) {
                    if (deferStandaloneBacking(memory, originalUnwire, true) || deferLiveUnwire(pending))
                        return;
                    break;
                }
            }
        }
        originalUnwire(memory);
        return;
    }
    if (handoff == Handoff::InProgress)
        return;

    walkRetirementPtes(pending, *active);
}

void restart(void *eventMachine) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto *active = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
    if (active && caller == recoveryRestartReturn) {
        const auto *loop = field<IOWorkLoop *>(eventMachine, 0x58);
        auto *accelerator = field<void *>(eventMachine, 0x10);
        if (loop && accelerator && loop->onThread()) {
            const LockedWorkloop scope{accelerator};
            const ScopedWakeHold wake{field<void *>(accelerator, 0x1a38)};
            // Release anything already certified before the native reset
            // invalidates completion evidence for the remaining tickets.
            if (wake.ready())
                active->settleReady(scope);
            if (RenoirVm::hardwareResetEpoch.blocksRecoveryPublication() || hasPendingRetirements(accelerator)) {
                const auto recover = __atomic_load_n(&recoverRetirements, __ATOMIC_ACQUIRE);
                // Keep the original restart on this stack. Its hardware
                // reset dispatch is the one owner of the Mode 2 transition.
                if (!restartWithRecovery(eventMachine, scope, recover, originalRestart))
                    deferNativeRestart(eventMachine, scope);
                return;
            }
            active->beforeNativeRestart(scope);
        }
    }
    originalRestart(eventMachine);
}

} // namespace Detail
} // namespace RenoirDmaUnwire

namespace Detail = RenoirDmaUnwire::Detail;

// OpenCore's kext vtable linker expects a global IOKit class name.
class SurfaceRenoirRetirementEvent final : public IOEventSource {
    OSDeclareDefaultStructors(SurfaceRenoirRetirementEvent)

    using BackingRetirement = RenoirDmaUnwire::BackingRetirement;
    using Handoff = RenoirDmaUnwire::Handoff;
    using LockedWorkloop = RenoirDmaUnwire::LockedWorkloop;
    using MappingRetirement = RenoirDmaUnwire::MappingRetirement;
    using Pending = RenoirDmaUnwire::Pending;

public:
    Detail::PreparedComputeQueues preparedCompute;
    const char *attach(void *nativeMachine, OSObject *nativeAccelerator, IOWorkLoop *loop, IOLock *nativeMutex) {
        if (!IOEventSource::init(nativeAccelerator))
            return "event_init";
        machine = nativeMachine;
        accelerator = nativeAccelerator;
        mutex = nativeMutex;
        retryCall = thread_call_allocate_with_options(retry, this, THREAD_CALL_PRIORITY_KERNEL,
                                                     THREAD_CALL_OPTIONS_ONCE);
        if (!retryCall)
            return "retry_allocation";
        return loop->addEventSource(this) == kIOReturnSuccess ? nullptr : "workloop_attach";
    }

    bool reattach(IOWorkLoop *loop, IOLock *nativeMutex) {
        return mutex == nativeMutex && loop->addEventSource(this) == kIOReturnSuccess;
    }

    void resume(void *nativeMachine) {
        machine = nativeMachine;
        stopping = false;
        pending = false;
        workloopReplaced = true;
        request();
    }

    void free() override {
        if (retryCall)
            thread_call_free(retryCall);
        IOEventSource::free();
    }

    // Invoke under eventsLock, including callers from interrupt context.
    void request() {
        if (!pending) {
            pending = true;
            signalWorkAvailable();
        }
    }

    void queueRetry(UInt64 deadline) {
        if (stopping || permanentStop || retryQueued)
            return;
        retryQueued = true;
        retain();
        accelerator->retain();
        if (deadline)
            thread_call_enter_delayed(retryCall, deadline);
        else
            thread_call_enter(retryCall);
    }

    IOInterruptEventSource *nativeRestartSource() const {
        auto *source = OSDynamicCast(IOInterruptEventSource, Detail::field<OSObject *>(machine, 0x80));
        return source && source->isEnabled() && source->getWorkLoop() == getWorkLoop() ? source : nullptr;
    }

    // List changes use eventsLock. The accelerator mutex serializes resource
    // callbacks and the workloop's use of the list across native calls.
    bool insert(BackingRetirement &record, bool startWalk) {
        if (closing || stopping || record.phase != BackingRetirement::Phase::Idle || find(record.pending.memory))
            return false;
        const void *vmm = nullptr;
        UInt32 leases[2]{};
        for (size_t index = 0; index < record.count; ++index) {
            auto &entry = record.mappings[index];
            if (entry.path == RenoirVm::Path::Sdma) {
                // Both hub register groups are shared by native SDMA
                // packets. A second retirement would overwrite this proof.
                if (vmm || drainingSdma != &entry ||
                    entry.sdmaProof != MappingRetirement::ProofPending || !Detail::captureVmidLease(entry))
                    return false;
                vmm = entry.vmidLease.vmm;
                leases[0] = entry.vmidLease.masks[0];
                leases[1] = entry.vmidLease.masks[1];
            }
        }
        if (vmm) {
            if (!__atomic_load_n(&Detail::directAdmissionReady, __ATOMIC_ACQUIRE) || blitBatches)
                return false;
            for (auto *producer = Detail::directProducers; producer; producer = producer->next) {
                if ((!producer->accelerator || producer->accelerator == accelerator) && !producer->blocked)
                    return false;
            }
            for (const auto *event = Detail::events; event; event = event->next) {
                if (event->ownsSdmaVmm(vmm))
                    return false;
            }
            // Apple can pin one context per hub. Leave two candidates
            // so allocation never has to take a still-leased VMID.
            for (const auto mask : leases) {
                const UInt32 available = Detail::ClientVmids & ~mask;
                if (!(available & (available - 1)))
                    return false;
            }
        }
        record.phase = startWalk ? BackingRetirement::Phase::WalkingPtes : BackingRetirement::Phase::Armed;
        if (startWalk)
            record.walkingThread = current_thread();
        // armLocked holds its ScopedWakeHold across admission. Transfer
        // exclusion before that scope can end, including on the disabled path.
        RenoirAdmission::retainOutstanding(RenoirAdmission::Retirement);
        record.next = retirements;
        retirements = &record;
        if (vmm) {
            record.protectsClientVmid = true;
            ++vmidRetirements;
            __atomic_fetch_add(&Detail::activeVmidRetirements, 1, __ATOMIC_RELEASE);
        }
        __atomic_fetch_add(&Detail::activeRetirements, 1, __ATOMIC_RELEASE);
        return true;
    }

    Handoff begin(Pending pendingUnwire) {
        auto *record = find(pendingUnwire.memory);
        if (!record)
            return Handoff::Native;
        if (record->phase != BackingRetirement::Phase::Armed || stopping ||
            record->pending.dmaCommand != pendingUnwire.dmaCommand)
            return Handoff::InProgress;
        const auto epoch = RenoirVm::hardwareResetEpoch.available();
        if (!epoch || workloopReplaced)
            return Handoff::InProgress;
        for (size_t index = 0; index < record->count; ++index) {
            if (record->mappings[index].ticket.generation != epoch)
                return Handoff::InProgress;
        }
        record->phase = BackingRetirement::Phase::WalkingPtes;
        record->wakePending = false;
        record->walkingThread = current_thread();
        return Handoff::RetirePtes;
    }

    bool deferUnwire(Pending pendingUnwire) {
        auto *record = find(pendingUnwire.memory);
        if (!record)
            return false;
        if (record->phase == BackingRetirement::Phase::Armed && !stopping &&
            record->pending.dmaCommand == pendingUnwire.dmaCommand) {
            record->wakePending = true;
            request();
        }
        return true;
    }

    void walkDeferredPtes(const RenoirDmaUnwire::Owner &owner) {
        using namespace RenoirDmaUnwire;
        using namespace RenoirDmaUnwire::Detail;
        for (;;) {
            Pending pendingUnwire{};
            auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            for (auto *record = retirements; record; record = record->next) {
                if (record->wakePending && begin(record->pending) == Handoff::RetirePtes) {
                    pendingUnwire = record->pending;
                    break;
                }
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (!pendingUnwire.memory)
                return;
            walkRetirementPtes(pendingUnwire, owner);
        }
    }

    void endPteRelease(Pending pendingUnwire) {
        auto *record = find(pendingUnwire.memory);
        if (record && record->phase == BackingRetirement::Phase::WalkingPtes &&
            record->walkingThread == current_thread()) {
            for (size_t index = 0; index < record->count; ++index) {
                auto *pte = *Detail::pteRecordLink(record->mappings[index].resources.heldMapping());
                if (pte && pte->pending && !Detail::hasPtes(pte->map))
                    pte->issued = true;
            }
            record->walkingThread = nullptr;
            record->phase = BackingRetirement::Phase::AwaitingEvidence;
            if (!stopping)
                request();
        }
    }

    void invalidateCompletions() {
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                auto &mapping = record->mappings[index];
                if (!mapping.settled)
                    mapping.invalidation.requireRecovery(mapping.ticket);
            }
        }
    }

    MappingRetirement *findMapping(const void *map, RenoirVm::Path path, bool walkingOnly) const {
        for (auto *record = retirements; record; record = record->next) {
            if (walkingOnly && (record->phase != BackingRetirement::Phase::WalkingPtes ||
                                record->walkingThread != current_thread()))
                continue;
            for (size_t index = 0; index < record->count; ++index) {
                auto &mapping = record->mappings[index];
                if (mapping.path == path && mapping.resources.ownsMapping(map))
                    return &mapping;
            }
        }
        return nullptr;
    }

    bool deferContext(void *vmm, void *context, RenoirVm::ReleaseVmid release, bool close) const {
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                auto &mapping = record->mappings[index];
                if (mapping.resources.deferContext(vmm, context, release, close))
                    return true;
            }
        }
        return false;
    }

    // Direct mapVA may bind different backing at the same address without
    // visiting assignAddress. Protect both the allocator and PTE spans.
    bool retiringContextRange(const void *context, RenoirVm::GpuVaRange range) const {
        if (drainingSdma && drainingSdma->reservation.blocks(context, range))
            return true;
        for (auto *record = retirements; record; record = record->next) {
            for (size_t i = 0; i < record->count; ++i) {
                const auto &entry = record->mappings[i];
                if (entry.reservation.blocks(context, range))
                    return true;
            }
        }
        return false;
    }

    bool reservesAddress(const void *allocator, RenoirVm::GpuVaRange range) const {
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                const auto &mapping = record->mappings[index];
                if (mapping.resources.reservesAddress(allocator, range))
                    return true;
            }
        }
        return false;
    }

    template <typename Visit>
    bool visitSdma(const void *channel, uint64_t epoch, Visit visit) {
        for (auto *record = retirements; record; record = record->next) {
            if (record->phase != BackingRetirement::Phase::WalkingPtes &&
                record->phase != BackingRetirement::Phase::AwaitingEvidence)
                continue;
            for (size_t index = 0; index < record->count; ++index) {
                auto &mapping = record->mappings[index];
                if (mapping.path == RenoirVm::Path::Sdma && !mapping.settled &&
                    mapping.sdmaInvalidate.tracks(epoch, channel) && visit(mapping))
                    return true;
            }
        }
        return false;
    }

    static bool collectSdmaAcks(BackingRetirement &record, const LockedWorkloop &scope) {
        const auto *active = __atomic_load_n(&Detail::owner, __ATOMIC_ACQUIRE);
        const auto epoch = RenoirVm::hardwareResetEpoch.available();
        const auto read = __atomic_load_n(&Detail::readSdmaRegisters, __ATOMIC_ACQUIRE);
        if (!epoch || !active || !active->ownsSdmaInvalidate || !read)
            return false;
        bool releaseDispatch = false;
        // The record is in Settling under the accelerator mutex. The IRQ
        // traversal excludes it until this pass completes.
        for (size_t index = 0; index < record.count; ++index) {
            auto &entry = record.mappings[index];
            auto &pending = entry.sdmaInvalidate;
            const auto *channel = pending.fencedChannel(epoch);
            if (entry.path != RenoirVm::Path::Sdma || entry.settled || !channel)
                continue;
            releaseDispatch = true;
            if (!entry.sdmaDispatchSelected ||
                __atomic_load_n(&entry.sdmaProof, __ATOMIC_ACQUIRE) != MappingRetirement::ProofPending) {
                entry.invalidation.requireRecovery(entry.ticket);
                continue;
            }
            for (UInt32 hub = 0; hub < 2; ++hub) {
                const auto *request = pending.pendingRequest(epoch, hub);
                RenoirSdma::OrderedAck ack{};
                if (!request)
                    continue;
                const auto *vmm = entry.vmidLease.vmm;
                if (!active->ownsSdmaInvalidate(scope.accelerator(), vmm, entry.ticket) ||
                    !read(scope, vmm, channel, entry.ticket, hub, *request, ack) ||
                    !active->ownsSdmaInvalidate(scope.accelerator(), vmm, entry.ticket) ||
                    RenoirVm::hardwareResetEpoch.available() != epoch || !pending.observeAck(epoch, ack) ||
                    !entry.invalidation.acknowledge({entry.ticket, hub})) {
                    __atomic_store_n(&entry.sdmaProof, MappingRetirement::ProofDisturbed, __ATOMIC_RELEASE);
                    entry.invalidation.requireRecovery(entry.ticket);
                    break;
                }
            }
            RenoirVm::SdmaStamp stamp{};
            if (RenoirVm::hardwareResetEpoch.available() == epoch && pending.takeCompletion(epoch, stamp)) {
                unsigned proof = MappingRetirement::ProofPending;
                if (__atomic_compare_exchange_n(&entry.sdmaProof, &proof, MappingRetirement::ProofConfirmed,
                                                false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                    entry.invalidation.observeStamp(stamp);
                else
                    entry.invalidation.requireRecovery(entry.ticket);
            }
        }
        return releaseDispatch;
    }

    void drain(const LockedWorkloop &scope, uint64_t recoveryGeneration = 0, const void *onlyBacking = nullptr) {
        using namespace Detail;
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (workloopReplaced) {
            invalidateCompletions();
            workloopReplaced = false;
        }
        auto *record = retirements;
        while (record) {
            auto *nextRetirement = record->next;
            if (record->phase != BackingRetirement::Phase::AwaitingEvidence ||
                (onlyBacking && record->pending.memory != onlyBacking)) {
                record = nextRetirement;
                continue;
            }
            if (!recoveryGeneration && record->protectsClientVmid) {
                const auto epoch = RenoirVm::hardwareResetEpoch.available();
                bool fencePending = false;
                for (size_t index = 0; index < record->count; ++index) {
                    const auto &mapping = record->mappings[index];
                    if (mapping.path == RenoirVm::Path::Sdma && !mapping.settled &&
                        !mapping.sdmaInvalidate.fencedChannel(epoch) &&
                        !mapping.invalidation.readyToRetire(mapping.ticket, epoch)) {
                        fencePending = true;
                        break;
                    }
                }
                // Descriptor, submission and timestamp callbacks visit this
                // record only while it is walking PTEs or awaiting evidence.
                // Keep it visible until the last native callback has bound
                // the fence. Recovery supplies independent evidence.
                if (fencePending) {
                    record = nextRetirement;
                    continue;
                }
            }
            record->phase = BackingRetirement::Phase::Settling;
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

            auto *memory = static_cast<OSObject *>(record->pending.memory);
            if (!recoveryGeneration && record->protectsClientVmid && collectSdmaAcks(*record, scope))
                RenoirSdmaHooks::wakeDeferredDispatch(scope.accelerator());
            const bool completed = settle(*record, scope, recoveryGeneration);
            irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            if (!completed) {
                record->phase = BackingRetirement::Phase::AwaitingEvidence;
            } else {
                const auto proofEpoch = settlementEpoch(recoveryGeneration);
                for (size_t index = 0; index < record->count; ++index) {
                    auto *pte = *pteRecordLink(record->mappings[index].nativeMapping);
                    if (pte && pte->pending && pte->issued && !hasPtes(pte->map)) {
                        pte->certifiedEpoch = proofEpoch;
                        pte->certifiedMachine = machine;
                    }
                }
                auto **entry = &retirements;
                while (*entry != record)
                    entry = &(*entry)->next;
                *entry = nextRetirement;
                const bool wakeClients = record->protectsClientVmid && --vmidRetirements == 0;
                if (record->protectsClientVmid)
                    __atomic_fetch_sub(&activeVmidRetirements, 1, __ATOMIC_RELEASE);
                __atomic_fetch_sub(&activeRetirements, 1, __ATOMIC_RELEASE);
                IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                if (record->protectsClientVmid)
                    RenoirSdmaHooks::wakeDeferredDispatch(scope.accelerator());
                if (wakeClients)
                    thread_wakeup(reinterpret_cast<event_t>(this));
                record->releaseStorage(record);
                memory->release();
                accelerator->release();
                RenoirAdmission::releaseOutstanding(RenoirAdmission::Retirement);
                irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            }
            record = nextRetirement;
        }
        const bool retryRestart = !onlyBacking && restartDeferred &&
            (!retirements || recoveryProgress || preparedCompute.nativeWaiting) &&
            !stopping &&
            !recoveryGeneration && !RenoirVm::hardwareResetEpoch.blocksRecoveryPublication();
        if (retryRestart) {
            restartDeferred = false;
            recoveryProgress = false;
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (retryRestart) {
            if (auto *source = nativeRestartSource())
                source->interruptOccurred(nullptr, nullptr, 0);
        }
    }

    bool reconcileMode2(const LockedWorkloop &scope, uint64_t generation) {
        using namespace Detail;
        size_t count = 0;
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        for (const auto *record = retirements; record; record = record->next) {
            if (record->count > SIZE_MAX / sizeof(RenoirVm::ReconciledReset) - count) {
                IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                return false;
            }
            count += record->count;
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (!count)
            return true;
        const auto bytes = count * sizeof(RenoirVm::ReconciledReset);
        auto *proofs = static_cast<RenoirVm::ReconciledReset *>(IOMallocZero(bytes));
        if (!proofs)
            return false;
        size_t used = 0;
        bool covered = true;
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        for (const auto *record = retirements; record && covered; record = record->next) {
            if (record->count > count - used) {
                covered = false;
                break;
            }
            for (size_t index = 0; index < record->count; ++index) {
                // The Mode 2 owner reached this callback with PM4, SDMA,
                // VCN and JPEG quiescent and fresh ACKs on both hubs.
                proofs[used++] = {record->mappings[index].ticket, generation, {0b11, 0b1111}};
            }
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        const bool completed = covered && reconcile(scope, proofs, used, generation, false);
        IOFree(proofs, bytes);
        return completed;
    }

    bool reconcile(const LockedWorkloop &scope, const RenoirVm::ReconciledReset *proofs, size_t count,
                   uint64_t generation, bool shutdown) {
        using namespace Detail;
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (shutdown)
            closing = true;
        const auto certificateFor = [proofs, count, generation](RenoirVm::Ticket ticket) {
            const RenoirVm::ReconciledReset *certificate = nullptr;
            for (size_t index = 0; index < count; ++index) {
                if (!(proofs[index].interrupted == ticket))
                    continue;
                if (certificate || proofs[index].newGeneration != generation)
                    return static_cast<const RenoirVm::ReconciledReset *>(nullptr);
                certificate = &proofs[index];
            }
            return certificate;
        };

        // Validate the entire batch while holding the list lock. A failed
        // reset may keep this event and retry reconciliation in a new epoch.
        for (auto *record = retirements; record; record = record->next) {
            if (record->phase != BackingRetirement::Phase::AwaitingEvidence) {
                IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                return false;
            }
            for (size_t index = 0; index < record->count; ++index) {
                const auto &mapping = record->mappings[index];
                if (mapping.settled || mapping.invalidation.readyToRetire(mapping.ticket, generation))
                    continue;
                const auto *proof = certificateFor(mapping.ticket);
                if (!proof || !mapping.invalidation.canFinishRecovery(*proof)) {
                    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                    return false;
                }
            }
        }

        // The accelerator mutex keeps each retained mapping and its range
        // owned while inspecting GART storage. Keep interrupts enabled for
        // the potentially large page-table walk.
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        const auto verify = __atomic_load_n(&verifyRecoveredGart, __ATOMIC_ACQUIRE);
        for (const auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                const auto &entry = record->mappings[index];
                if (!shutdown && entry.path == RenoirVm::Path::Sdma && !entry.settled &&
                    !verifyRetainedSdmaAddress(scope.accelerator(), entry))
                    return false;
                if (entry.path == RenoirVm::Path::Gart && !entry.settled &&
                    (!verify || !verify(scope.accelerator(), entry.resources.heldMapping(), entry.resources.heldRange())))
                    return false;
            }
        }
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (RenoirVm::hardwareResetEpoch.activeGeneration() != generation) {
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            return false;
        }
        // The GART walk dropped the list lock. Recheck all retained native
        // client bindings under that lock before accepting any certificate.
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                const auto &mapping = record->mappings[index];
                if (!shutdown && !mapping.settled && mapping.path == RenoirVm::Path::Sdma &&
                    !matchesVmidLease(mapping)) {
                    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                    return false;
                }
            }
        }
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                auto &mapping = record->mappings[index];
                if (!mapping.settled && !mapping.invalidation.readyToRetire(mapping.ticket, generation))
                    mapping.invalidation.finishRecovery(*certificateFor(mapping.ticket));
            }
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

        drain(scope, generation);
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const bool empty = retirements == nullptr;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return empty;
    }

    void beginBlitBatch() {
        // Native begin only records the stamp. getBlitBuffer checks
        // admission separately if an enable already owns the gate.
        RenoirAdmission::retainOutstanding();
        ++blitBatches;
    }
    bool endBlitBatch() {
        if (!blitBatches)
            return false;
        --blitBatches;
        return true;
    }
    bool hasBlitBatches() const { return blitBatches != 0; }

    void *blitWakeManager = nullptr;
    UInt64 blitPublication = 0;
    UInt64 blitWakeStamp = 0, blitWakeGeneration = 0;
    RenoirDmaUnwire::NativeWakeReference blitWake;

    bool hasRetirements() const { return retirements != nullptr; }
    bool ownsTeardownResources() const {
        using namespace Detail;
        if (retirements || preparing || blitBatches || blitWake.hardware || blitWakeReleases ||
            settlementDepth || hasDeferredUnwire(accelerator) ||
            hasDeferredPte(accelerator))
            return true;
        for (const auto *producer = directProducers; producer; producer = producer->next) {
            if (!producer->accelerator || producer->accelerator == accelerator)
                return true;
        }
        for (const auto *lease = replayLeases; lease; lease = lease->next) {
            if (lease->accelerator == accelerator)
                return true;
        }
        return false;
    }

    bool deferClose(unsigned kind) {
        if (permanentStop || (!nativeCloseRequested && !ownsTeardownResources()))
            return false;
        nativeCloseRequested |= kind;
        if (!stopping)
            request();
        return true;
    }

    void notifyCloseProgress() {
        if (nativeCloseRequested && !stopping && !permanentStop)
            request();
    }
    bool hasWakePending() const {
        const auto epoch = RenoirVm::hardwareResetEpoch.available();
        for (const auto *record = retirements; epoch && record; record = record->next) {
            if (record->wakePending && record->mappings[0].ticket.generation == epoch)
                return true;
        }
        return false;
    }
    bool canInspectSavedReplay() const { return !stopping && !preparing && !blitBatches; }
    bool restartDeferred = false;
    void notifyRecoveryProgress() {
        recoveryProgress |= restartDeferred;
        if (!stopping)
            request();
    }
    bool hasVmidRetirements() const { return vmidRetirements || drainingSdma; }

    bool beginSdmaDrain(MappingRetirement &mapping) {
        if (stopping || closing || hasVmidRetirements() || blitBatches || !Detail::captureVmidLease(mapping))
            return false;
        for (auto *producer = Detail::directProducers; producer; producer = producer->next) {
            if ((!producer->accelerator || producer->accelerator == accelerator) && !producer->blocked)
                return false;
        }
        drainingSdma = &mapping;
        __atomic_fetch_add(&Detail::activeVmidRetirements, 1, __ATOMIC_RELEASE);
        return true;
    }

    bool endSdmaDrain() {
        drainingSdma = nullptr;
        __atomic_fetch_sub(&Detail::activeVmidRetirements, 1, __ATOMIC_RELEASE);
        return !vmidRetirements;
    }

    bool ownsSdmaTicket(const void *vmm, RenoirVm::Ticket ticket) const {
        for (const auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                const auto &entry = record->mappings[index];
                if (entry.vmidLease.vmm == vmm && entry.ticket == ticket && entry.sdmaDispatchSelected &&
                    __atomic_load_n(&entry.sdmaProof, __ATOMIC_ACQUIRE) == MappingRetirement::ProofPending)
                    return true;
            }
        }
        return false;
    }
    UInt32 leasedVmids(const void *vmm, UInt32 hub) const {
        UInt32 mask = 0;
        for (const auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                const auto &lease = record->mappings[index].vmidLease;
                if (lease.vmm == vmm)
                    mask |= lease.masks[hub];
            }
        }
        return mask;
    }

    void noteSdmaWriter(const void *hardware, const MappingRetirement *authorized) {
        using namespace Detail;
        if (field<const void *>(accelerator, 0x1a38) != hardware)
            return;
        if (drainingSdma)
            drainingSdma->sdmaProof = MappingRetirement::ProofDisturbed;
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                auto &entry = record->mappings[index];
                if (entry.path != RenoirVm::Path::Sdma || &entry == authorized)
                    continue;
                unsigned proof = MappingRetirement::ProofPending;
                if (__atomic_compare_exchange_n(&entry.sdmaProof, &proof, MappingRetirement::ProofDisturbed,
                                                false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
                    record->phase == BackingRetirement::Phase::AwaitingEvidence && !stopping)
                    request();
            }
        }
    }

    bool ownsSdmaVmm(const void *vmm) const {
        for (const auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                const auto &mapping = record->mappings[index];
                if (mapping.path == RenoirVm::Path::Sdma && mapping.vmidLease.vmm == vmm)
                    return true;
            }
        }
        return false;
    }

    bool allowSdmaDispatch(const void *channel, const void *info, uint64_t epoch) {
        using namespace Detail;
        if (drainingSdma && field<const void *>(drainingSdma->vmidLease.vmm, 0x30) == channel)
            drainingSdma->sdmaProof = MappingRetirement::ProofDisturbed;
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                auto &entry = record->mappings[index];
                const auto *vmm = entry.vmidLease.vmm;
                if (!vmm || field<const void *>(vmm, 0x30) != channel || entry.ticket.generation != epoch ||
                    __atomic_load_n(&entry.sdmaProof, __ATOMIC_ACQUIRE) != MappingRetirement::ProofPending)
                    continue;
                if (entry.sdmaDispatchSelected)
                    return false;
                if (entry.sdmaInvalidate.matchesDispatch(epoch, channel, info)) {
                    entry.sdmaDispatchSelected = true;
                    return true;
                }
                // There is work ahead of the selected IB. Leave that work
                // runnable and withdraw the retirement's readback proof.
                __atomic_store_n(&entry.sdmaProof, MappingRetirement::ProofDisturbed, __ATOMIC_RELEASE);
                if (record->phase == BackingRetirement::Phase::AwaitingEvidence && !stopping)
                    request();
            }
        }
        return true;
    }

    void observeSdmaCommit(const void *channel, const void *info, uint64_t epoch) {
        using namespace Detail;
        if (drainingSdma && field<const void *>(drainingSdma->vmidLease.vmm, 0x30) == channel)
            drainingSdma->sdmaProof = MappingRetirement::ProofDisturbed;
        for (auto *record = retirements; record; record = record->next) {
            for (size_t index = 0; index < record->count; ++index) {
                auto &entry = record->mappings[index];
                const auto *vmm = entry.vmidLease.vmm;
                if (!vmm || field<const void *>(vmm, 0x30) != channel || entry.ticket.generation != epoch ||
                    __atomic_load_n(&entry.sdmaProof, __ATOMIC_ACQUIRE) != MappingRetirement::ProofPending)
                    continue;
                RenoirVm::SdmaStamp stamp{};
                if ((record->phase == BackingRetirement::Phase::WalkingPtes ||
                     record->phase == BackingRetirement::Phase::AwaitingEvidence) &&
                    entry.sdmaDispatchSelected && entry.sdmaInvalidate.bindHardwareSubmission(epoch, channel, info) &&
                    entry.sdmaInvalidate.boundStamp(epoch, stamp) && entry.invalidation.bindSdmaStamp(stamp))
                    continue;
                // This also covers a native direct commit outside the
                // scheduler. Withdraw proof before its ring is written.
                unsigned proof = MappingRetirement::ProofPending;
                if (__atomic_compare_exchange_n(&entry.sdmaProof, &proof, MappingRetirement::ProofDisturbed,
                                                false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
                    record->phase == BackingRetirement::Phase::AwaitingEvidence && !stopping)
                    request();
            }
        }
    }
    bool blocksBacking(const void *memory) const { return preparing == memory || find(memory) != nullptr; }

    void settleNativeGartRelease(void *map) {
        using namespace Detail;
        if (!onThread())
            return;
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const bool allowed = !nativeCloseRunning && !permanentStop;
        if (allowed)
            ++settlementDepth;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (!allowed)
            return;
        {
            const LockedWorkloop scope{accelerator};
            const RenoirDmaUnwire::ScopedWakeHold wake{field<void *>(accelerator, 0x1a38)};
            if (wake.ready()) {
                finishDeferredPtes(scope, wake, map);
                drain(scope, 0, field<void *>(map, 0x18));
                finishDeferredPtes(scope, wake, map);
            }
        }
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        --settlementDepth;
        notifyCloseProgress();
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    void *machine = nullptr;
    OSObject *accelerator = nullptr;
    SurfaceRenoirRetirementEvent *next = nullptr;
    bool stopping = false;
    bool reattaching = false;
    bool permanentStop = false;
    unsigned blitWakeReleases = 0;
    thread_t nativeLockThread = nullptr;
    const void *preparing = nullptr;

protected:
    bool checkForWork() override {
        using namespace Detail;
        if (!onThread())
            return false;
        auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
        const bool work = pending && !stopping && !permanentStop && !nativeCloseRunning;
        pending = false;
        settlementDepth += work;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
        if (!work)
            return false;

        if (!IOLockTryLock(mutex)) {
            UInt64 deadline = 0;
            clock_interval_to_deadline(1, NSEC_PER_MSEC, &deadline);
            state = IOSimpleLockLockDisableInterrupt(eventsLock);
            --settlementDepth;
            queueRetry(deadline);
            IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
            return false;
        }

        retain();
        accelerator->retain();
        lockBusy(accelerator);
        // Enter the same native lock/busy scope as acceleratorLock().
        using DidLock = void (*)(void *, const char *, int);
        const auto *table = *reinterpret_cast<const uintptr_t *const *>(accelerator);
        reinterpret_cast<DidLock>(table[0x850 / sizeof(uintptr_t)])(accelerator, __func__, 0);
        if (const auto *active = __atomic_load_n(&Detail::owner, __ATOMIC_ACQUIRE)) {
            const LockedWorkloop scope{accelerator};
            const RenoirDmaUnwire::ScopedWakeHold wake{field<void *>(accelerator, 0x1a38)};
            if (wake.ready()) {
                walkDeferredPtes(*active);
                if (finishReplayIfIdle(scope))
                    wakeRecoveryPublication(scope);
                else if (const auto deadline = replayRetryDeadline(scope)) {
                    state = IOSimpleLockLockDisableInterrupt(eventsLock);
                    queueRetry(deadline);
                    IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
                }
                active->settleReady(scope);
                finishDeferredPtes(scope, wake);
                finishDeferredUnwires(scope, wake);
                runRecoveryTrial(scope);
            }
            state = IOSimpleLockLockDisableInterrupt(eventsLock);
            if ((hasDeferredUnwire(accelerator) || hasDeferredPte(accelerator) || hasWakePending()) &&
                !RenoirVm::hardwareResetEpoch.sealed()) {
                UInt64 deadline = 0;
                clock_interval_to_deadline(20, NSEC_PER_MSEC, &deadline);
                queueRetry(deadline);
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
        }
        unlockAccelerator(accelerator);
        state = IOSimpleLockLockDisableInterrupt(eventsLock);
        --settlementDepth;
        if (nativeCloseRequested && !ownsTeardownResources())
            queueRetry(0);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
        accelerator->release();
        release();
        return false;
    }

private:

    static uint64_t settlementEpoch(uint64_t recoveryGeneration) {
        auto &epoch = RenoirVm::hardwareResetEpoch;
        if (!recoveryGeneration)
            return epoch.available();
        return epoch.activeGeneration() == recoveryGeneration ? recoveryGeneration : 0;
    }

    static bool settle(BackingRetirement &record, const LockedWorkloop &scope, uint64_t recoveryGeneration) {
        const auto epoch = settlementEpoch(recoveryGeneration);
        if (!epoch)
            return false;
        for (size_t index = 0; index < record.count; ++index) {
            const auto &mapping = record.mappings[index];
            if (!mapping.settled && !mapping.invalidation.readyToRetire(mapping.ticket, epoch))
                return false;
        }
        if (settlementEpoch(recoveryGeneration) != epoch ||
            (!record.standaloneMapping && !record.pending.finished && !finish(record.pending, scope)))
            return false;
        for (size_t index = 0; index < record.count; ++index) {
            auto &mapping = record.mappings[index];
            if (!mapping.settled && (settlementEpoch(recoveryGeneration) != epoch ||
                !mapping.invalidation.settleReady(mapping.ticket, epoch)))
                return false;
        }
        return true;
    }

    BackingRetirement *find(const void *memory) const {
        auto *record = retirements;
        while (record && record->pending.memory != memory)
            record = record->next;
        return record;
    }

    static void retry(thread_call_param_t argument, thread_call_param_t) {
        using namespace Detail;
        auto *event = static_cast<SurfaceRenoirRetirementEvent *>(argument);
        // A retry owns references across native stop. Only the attached
        // workloop is allowed to touch the native accelerator mutex.
        const auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
        event->retryQueued = false;
        unsigned close = 0;
        if (!event->stopping && !event->permanentStop && !event->ownsTeardownResources()) {
            close = event->nativeCloseRequested;
            event->nativeCloseRequested = 0;
            event->nativeCloseRunning = close != 0;
        }
        if (!close && !event->stopping && !event->permanentStop)
            event->request();
        IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
        if (close & 1)
            originalDeviceClose(event->accelerator);
        if (close & 2) {
            const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            const bool live = !event->stopping && !event->permanentStop;
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (live)
                originalDisplayClose(event->accelerator);
        }
        if (close) {
            const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            event->nativeCloseRunning = false;
            if (!event->stopping && !event->permanentStop)
                event->request();
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        }
        event->accelerator->release();
        event->release();
    }

    IOLock *mutex = nullptr;
    BackingRetirement *retirements = nullptr;
    MappingRetirement *drainingSdma = nullptr;
    size_t vmidRetirements = 0;
    size_t blitBatches = 0;
    thread_call_t retryCall = nullptr;
    bool pending = false;
    bool retryQueued = false;
    bool workloopReplaced = false;
    unsigned nativeCloseRequested = 0;
    unsigned settlementDepth = 0;
    bool nativeCloseRunning = false;
    bool recoveryProgress = false;
    bool closing = false;
};

OSDefineMetaClassAndStructors(SurfaceRenoirRetirementEvent, IOEventSource)

namespace RenoirDmaUnwire {
namespace Detail {

RetirementEvent *findEvent(const void *accelerator) {
    auto *event = events;
    while (event && event->accelerator != accelerator)
        event = event->next;
    return event;
}

// Removal from the workloop and final retirement can finish in either order.
// The list owns its reference until both operations have finished.
bool unlinkDetachedEvent(RetirementEvent *event) {
    if (event->machine || event->reattaching || event->hasRetirements() || event->hasBlitBatches() ||
        event->blitWake.hardware ||
        event->blitWakeReleases)
        return false;
    if (hasDeferredUnwire(event->accelerator) || hasDeferredPte(event->accelerator))
        return false;
    if (trial.accelerator == event->accelerator &&
        (trial.phase == TrialPhase::Armed || trial.phase == TrialPhase::Held || trial.phase == TrialPhase::Running)) {
        trial.phase = trial.phase == TrialPhase::Running ? TrialPhase::Failed : TrialPhase::Rejected;
        trial.accelerator = nullptr;
    }
    auto **entry = &events;
    while (*entry && *entry != event)
        entry = &(*entry)->next;
    if (!*entry)
        return false;
    *entry = event->next;
    return true;
}

using GetBlitBuffer = bool (*)(void *, void *, UInt32, const void *);
static GetBlitBuffer originalGetBlitBuffer;

class DirectAdmission {
public:
    explicit DirectAdmission(const void *nativeOwner, const void *manager = nullptr, bool hardwareOwner = false)
        : wake{const_cast<void *>(nativeOwner && !hardwareOwner ? field<const void *>(nativeOwner, 0x1a38) : nativeOwner), true},
          producer{hardwareOwner ? nullptr : nativeOwner, manager, current_thread()} {
        producer.wakeGeneration = wakeGeneration;
        producer.blocked = !wake.ready() || (wake.heldHardware() &&
            (!wakeGeneration || wakeGeneration != RenoirVm::hardwareResetEpoch.available()));
        producer.heldHardware = wake.heldHardware();
        producer.hold = &wake;
        if (!__atomic_load_n(&directAdmissionReady, __ATOMIC_ACQUIRE) || !ready())
            return;

        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (hardwareOwner) {
            for (const auto *event = events; event; event = event->next) {
                if (nativeOwner && field<const void *>(event->accelerator, 0x1a38) == nativeOwner) {
                    producer.accelerator = event->accelerator;
                    break;
                }
            }
        }
        for (const auto *event = events; event; event = event->next) {
            if ((!producer.accelerator || event->accelerator == producer.accelerator) &&
                (event->hasVmidRetirements() || RenoirVm::hardwareResetEpoch.blocksRecoveryPublication())) {
                producer.blocked = true;
                break;
            }
        }
        producer.next = directProducers;
        directProducers = &producer;
        active = true;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    ~DirectAdmission() {
        if (!active)
            return;
        releaseWakeReference(wake.takeReference());
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **entry = &directProducers;
        while (*entry != &producer)
            entry = &(*entry)->next;
        *entry = producer.next;
        for (auto *event = events; event; event = event->next) {
            if (!producer.accelerator || producer.accelerator == event->accelerator)
                event->notifyCloseProgress();
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }

    DirectAdmission(const DirectAdmission &) = delete;
    DirectAdmission &operator=(const DirectAdmission &) = delete;
    bool blocked() const {
        return producer.blocked || (producer.heldHardware &&
            wakeGeneration != RenoirVm::hardwareResetEpoch.available());
    }

private:
    const UInt64 wakeGeneration = RenoirVm::hardwareResetEpoch.available();
    ScopedWakeHold wake;
    DirectProducer producer;
    bool active = false;
};

#include "BlitAdmission.inc"

enum class BlitOperation { Clear, Resolve, VLineStretch, Stretch, Expand, Compress, Memset, Memcpy, Copy, Retile, Count };
using Blit = UInt32 (*)(void *, void *, const void *);
using VLineBlit = UInt32 (*)(void *, void *, const void *, const void *, const void *);
static Blit originalBlit[static_cast<size_t>(BlitOperation::Count)];
static VLineBlit originalVLineBlit;

template <BlitOperation Operation>
UInt32 blit(void *manager, void *info, const void *options) {
    const DirectAdmission admission{field<void *>(manager, 0x10), manager};
    return originalBlit[static_cast<size_t>(Operation)](manager, info, options);
}

UInt32 blitVLine(void *manager, void *info, const void *options, const void *surface, const void *sync) {
    const DirectAdmission admission{field<void *>(manager, 0x10), manager};
    return originalVLineBlit(manager, info, options, surface, sync);
}

using DrmCopy = bool (*)(void *, void *, void *, void *, void *, void *);
using EngineCopy = bool (*)(void *, UInt64, UInt64, UInt32, void *);
using PageTexture = bool (*)(void *, bool, void *, void *, void *);
static DrmCopy originalDrmCopy;
static EngineCopy originalEngineCopy;
enum class TextureCopy { Memcpy, MemcpyNoVendBuf, SurfaceCopy, Stretch, StretchNoVendBuf, DepthStencil, Count };
static PageTexture originalPageTexture[static_cast<size_t>(TextureCopy::Count)];

bool drmCopy(void *manager, void *input, void *output, void *source, void *destination, void *aes) {
    const DirectAdmission admission{field<void *>(manager, 0x30)};
    return !admission.blocked() && originalDrmCopy(manager, input, output, source, destination, aes);
}

bool engineCopy(void *engine, UInt64 source, UInt64 destination, UInt32 bytes, void *aes) {
    const DirectAdmission admission{field<void *>(engine, 0x18), nullptr, true};
    return !admission.blocked() && originalEngineCopy(engine, source, destination, bytes, aes);
}

template <TextureCopy Operation>
bool pageTexture(void *resource, bool direction, void *first, void *second, void *channel) {
    const DirectAdmission admission{field<void *>(resource, 0x18)};
    return !admission.blocked() &&
        originalPageTexture[static_cast<size_t>(Operation)](resource, direction, first, second, channel);
}

using BlitBatch = void (*)(void *, UInt64);
static BlitBatch originalBeginBlitBatch;
static BlitBatch originalEndBlitBatch;

void beginBlitBatch(void *manager, UInt64 stamp) {
    if (!__atomic_load_n(&directAdmissionReady, __ATOMIC_ACQUIRE) || !ready()) {
        originalBeginBlitBatch(manager, stamp);
        return;
    }

    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(field<void *>(manager, 0x10));
    if (event && !field<UInt8>(manager, 0x28))
        event->beginBlitBatch();
    // The verified start only stores the batch flag and stamp. Publish
    // them with the count before another thread can admit a retirement.
    originalBeginBlitBatch(manager, stamp);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

#include "BlitEnd.inc"

bool isClientQueue(void *queue) {
    const auto target = __atomic_load_n(&x5000CommandQueueVtable, __ATOMIC_ACQUIRE);
    const auto table = field<mach_vm_address_t>(queue, 0);
    return target && table == target &&
        field<mach_vm_address_t>(reinterpret_cast<void *>(table), 0xa78) == canSubmitTarget &&
        field<mach_vm_address_t>(reinterpret_cast<void *>(table), 0xa80) == pauseSubmitTarget;
}

bool canSubmitClient(void *queue) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (__atomic_load_n(&clientAdmissionReady, __ATOMIC_ACQUIRE) &&
        (__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE) ||
         RenoirVm::hardwareResetEpoch.blocksRecoveryPublication()) &&
        (caller == canSubmitReturn || caller == retryCanSubmitReturn) && isClientQueue(queue) &&
        field<UInt32>(queue, 0x610) == 0) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto *event = findEvent(field<void *>(queue, 0x5c0));
        const bool blocked = event && (event->hasVmidRetirements() ||
                                       RenoirVm::hardwareResetEpoch.blocksRecoveryPublication());
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (blocked)
            return false;
    }
    return originalCanSubmit(queue);
}

void pauseClientSubmit(void *queue) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (!__atomic_load_n(&clientAdmissionReady, __ATOMIC_ACQUIRE) || caller != pauseSubmitReturn ||
        !isClientQueue(queue)) {
        originalPauseSubmit(queue);
        return;
    }

    // Apple has released the accelerator mutex and busy reference. Arm the
    // wait under the lock used to publish completion. The native retry owns
    // the descriptor and tests its submission error after reacquiring both.
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(field<void *>(queue, 0x5c0));
    wait_result_t wait = THREAD_AWAKENED;
    if (event && (event->hasVmidRetirements() || RenoirVm::hardwareResetEpoch.blocksRecoveryPublication())) {
        event->retain();
        wait = assert_wait(reinterpret_cast<event_t>(event), THREAD_UNINT);
    } else {
        event = nullptr;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (wait == THREAD_WAITING)
        thread_block(THREAD_CONTINUE_NULL);
    if (event)
        event->release();
}

bool deferOwnedUnwire(Pending pending) {
    if (!__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(pending.accelerator);
    const bool owned = event && event->deferUnwire(pending);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return owned;
}

bool deferLiveUnwire(Pending pending) {
    if (!__atomic_load_n(&unwireLifetimeRoutesReady, __ATOMIC_ACQUIRE))
        return false;
    const auto thread = current_thread();
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *record = findUnwireRecord(pending.memory);
    const bool admitted = record && hasLiveUnwireCall(pending.memory, thread);
    const bool alreadyQueued = admitted && (record->queued || record->queueing);
    if (admitted && !alreadyQueued)
        beginUnwireHandoff(*record, pending);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!admitted || alreadyQueued)
        return alreadyQueued;

    retainObject(pending.memory);
    retainObject(pending.accelerator);
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    record->retirementStarted = false;
    record->retainedBacking = true;
    record->queueing = false;
    record->queued = true;
    // The outermost native caller requests settlement after it returns.
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return true;
}

void requestDeferredUnwire(const void *accelerator) {
    if (auto *event = findEvent(accelerator); event && !event->stopping && !event->permanentStop)
        event->request();
}

enum class ReleaseDecision { Native, Released, Transfer };

ReleaseDecision transferFinalReference(void *object, const void *tag, int threshold,
                                       bool transferred, int &deferredThreshold) {
    // Apply the native retain-word decrement with its collection count.
    // Leave the caller's exact reference intact at the terminal transition.
    const UInt32 decrement = tag == surfaceRenoirCollectionReleaseTag ? 0x10001 : 1;
    auto *references = &field<UInt32>(object, 8);
    auto expected = __atomic_load_n(references, __ATOMIC_ACQUIRE);
    while ((~expected & 0xfffe) != 0) {
        const auto next = expected - decrement;
        const auto count = static_cast<UInt16>(next);
        if (count < (next >> 16))
            break;
        const bool terminal = count < threshold;
        const bool transfer = terminal && !transferred;
        if (transferred && !count)
            return ReleaseDecision::Released;
        if (!__atomic_compare_exchange_n(references, &expected, transfer ? expected : next,
                                         false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            continue;
        if (transfer)
            return ReleaseDecision::Transfer;
        if (terminal && threshold > deferredThreshold)
            deferredThreshold = threshold;
        return ReleaseDecision::Released;
    }
    return ReleaseDecision::Native;
}

void taggedRelease(const void *object, const void *tag, int threshold) {
    if (!__atomic_load_n(&unwireLifetimeRoutesReady, __ATOMIC_ACQUIRE) || !nativeWakeRequired()) {
        originalTaggedRelease(object, tag, threshold);
        return;
    }

    const auto table = field<mach_vm_address_t>(object, 0);
    auto *memory = const_cast<void *>(object);
    if ((table == baseMapVtable || table == __atomic_load_n(&amdMapVtable, __ATOMIC_ACQUIRE)) &&
        __atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE)) {
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto *record = *pteRecordLink(memory);
        if (record && (record->pending || (field<UInt8>(memory, 0x10) & 5))) {
            const auto decision = transferFinalReference(memory, tag, threshold, record->finalRelease,
                                                         record->releaseThreshold);
            if (decision == ReleaseDecision::Transfer) {
                record->releaseTag = tag;
                record->releaseThreshold = threshold;
                record->finalRelease = true;
                record->freeAddress = true;
                if (!record->pending) {
                    record->releaseInProgress = true;
                    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                    deferStandalonePte(memory, true, nullptr, nullptr, 0, true);
                    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
                    record->releaseInProgress = false;
                    requestDeferredUnwire(record->accelerator);
                }
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (decision != ReleaseDecision::Native)
                return;
        } else {
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        }
    } else if (table == sysMemoryVtable) {
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto *record = findUnwireRecord(memory);
        if (record && ((field<UInt8>(memory, 0xc) & 2) || record->queued || record->queueing)) {
            const auto decision = transferFinalReference(memory, tag, threshold, record->finalRelease,
                                                         record->releaseThreshold);
            if (decision == ReleaseDecision::Transfer) {
                record->releaseTag = tag;
                record->releaseThreshold = threshold;
                record->finalRelease = true;
                if (!record->queued && !record->queueing) {
                    beginUnwireHandoff(*record, snapshot(memory));
                    auto *accelerator = record->pending.accelerator;
                    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                    retainObject(accelerator);
                    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
                    record->queueing = false;
                    record->queued = true;
                    requestDeferredUnwire(accelerator);
                }
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (decision != ReleaseDecision::Native)
                return;
        } else {
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        }
    }
    originalTaggedRelease(object, tag, threshold);
}

void finishDeferredUnwires(const LockedWorkloop &scope, const ScopedWakeHold &wake) {
    if (!__atomic_load_n(&queuedUnwires, __ATOMIC_ACQUIRE) || !wake.ready() ||
        RenoirVm::hardwareResetEpoch.blocksRecoveryPublication())
        return;
    const auto pass = __atomic_add_fetch(&unwirePass, 1, __ATOMIC_RELAXED);
    for (;;) {
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        DeferredUnwire *record = nullptr;
        auto *event = findEvent(scope.accelerator());
        if (event && event->machine != field<void *>(scope.accelerator(), 0x380))
            event = nullptr;
        for (auto *entry = pendingUnwires; event && !event->stopping && entry; entry = entry->nextPending) {
            if (entry->queued && entry->pending.accelerator == scope.accelerator() &&
                entry->lastAttempt != pass && !event->blocksBacking(entry->pending.memory) &&
                !hasLiveUnwireCall(entry->pending.memory) &&
                !hasDeferredPte(scope.accelerator(), entry->pending.memory)) {
                record = entry;
                record->lastAttempt = pass;
                break;
            }
        }
        const bool finalReleaseRequested = record && record->finalRelease;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        const auto epoch = RenoirVm::hardwareResetEpoch.available();
        if (!record || !epoch || !wake.ready())
            return;
        const auto pending = record->pending;
        const auto current = snapshot(pending.memory);
        if (current.accelerator != pending.accelerator)
            continue;

        const ReplayMapMutation mutation;
        bool mapped = false;
        for (int index = 0; index < field<int16_t>(pending.memory, 0x5a); ++index)
            mapped |= hasPtes(mapping(pending.memory, index));
        const bool wired = field<UInt8>(pending.memory, 0xc) & 2;
        if (RenoirVm::hardwareResetEpoch.available() != epoch)
            return;
        if (record->retirementStarted) {
            // That transaction must have settled and detached its command
            // before this handoff may release either retained object.
            if (current.dmaCommand || wired || mapped)
                continue;
        } else if (current.dmaCommand != pending.dmaCommand ||
                   (!finalReleaseRequested &&
                    (field<UInt32>(pending.memory, 0x14) || getNativePrepareCount(pending.memory)))) {
            continue;
        } else if (finalReleaseRequested &&
                   (!field<void *>(pending.accelerator, 0x388) || !testNativeBackingEvents(pending.memory))) {
            continue;
        } else if (mapped) {
            const auto *active = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
            if (!active || !prepareNativeRecord(pending, wake))
                continue;
            record->retirementStarted = true;
            walkRetirementPtes(pending, *active);
            continue;
        } else if (wired) {
            originalUnwire(pending.memory);
        }

        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto tag = record->releaseTag;
        const auto threshold = record->releaseThreshold;
        const auto finalRelease = record->finalRelease;
        const auto retainedBacking = record->retainedBacking;
        record->queued = false;
        record->finalRelease = false;
        record->retainedBacking = false;
        record->retirementStarted = false;
        auto **link = &pendingUnwires;
        while (*link != record)
            link = &(*link)->nextPending;
        *link = record->nextPending;
        record->nextPending = nullptr;
        __atomic_fetch_sub(&queuedUnwires, 1, __ATOMIC_RELEASE);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (retainedBacking)
            releaseObject(pending.memory);
        if (finalRelease)
            originalTaggedRelease(pending.memory, tag, threshold);
        releaseObject(pending.accelerator);
    }
}

Handoff beginNativeUnwire(Pending pending) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(pending.accelerator);
    const auto result = event ? event->begin(pending) : Handoff::Native;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return result;
}

void endNativePteRelease(Pending pending) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *event = findEvent(pending.accelerator))
        event->endPteRelease(pending);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void beginNativeRecovery(const LockedWorkloop &scope) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *event = findEvent(scope.accelerator()))
        event->invalidateCompletions();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void wakeRecoveryPublication(const LockedWorkloop &scope) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(scope.accelerator());
    if (event)
        event->retain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (event) {
        thread_wakeup(reinterpret_cast<event_t>(event));
        event->release();
    }
    RenoirSdmaHooks::wakeDeferredDispatch(scope.accelerator());
}

bool canInspectReplay(const LockedWorkloop &scope) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *event = findEvent(scope.accelerator());
    bool canInspect = event && event->canInspectSavedReplay() && !VmidMutation::active;
    for (auto *producer = directProducers; producer && canInspect; producer = producer->next) {
        if (!producer->blocked && (!producer->accelerator || producer->accelerator == scope.accelerator()))
            canInspect = false;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return canInspect;
}

bool restartWithRecovery(void *target, const LockedWorkloop &scope, RecoverRetirements recover, Operation invoke,
                         bool diagnostic, const PreparedComputeQueues *preparation) {
    const auto blocked = [diagnostic](const char *reason) {
        if (diagnostic)
            __atomic_store_n(&trialBlocker, reason, __ATOMIC_RELEASE);
        return false;
    };
    const auto canEnter = __atomic_load_n(&canEnterRecovery, __ATOMIC_ACQUIRE);
    if (!recover || !invoke || !retirementRecoveryReady() || !canEnter)
        return blocked("recovery_binding");
    if (!canEnter(scope.accelerator()))
        return blocked("native_owner");
    if (!canInspectReplay(scope))
        return blocked("replay_producer_active");
    if (!diagnostic) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto *event = findEvent(scope.accelerator());
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (!event)
            return false;
        // The native error callback owns its own retry decision. Prepare
        // only within its existing awake, quiescent recovery admission.
        const auto idle = __atomic_load_n(&checkReplayIdle, __ATOMIC_ACQUIRE);
        if (!idle || !idle(field<const void *>(scope.accelerator(), 0x1a38)))
            return false;
        auto &prepared = event->preparedCompute;
        if (!prepared.nativeDeadline)
            clock_interval_to_deadline(1, NSEC_PER_SEC, &prepared.nativeDeadline);
        bool waiting = false;
        if (mach_absolute_time() >= prepared.nativeDeadline ||
            savedReplayBlocker(scope, nullptr, false, &prepared, &waiting)) {
            prepared.clear();
            return false;
        }
        prepared.nativeWaiting = waiting;
        if (waiting) {
            UInt64 retry = 0;
            clock_interval_to_deadline(2, NSEC_PER_MSEC, &retry);
            const auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
            event->queueRetry(retry);
            IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
            return false;
        }
        preparation = &prepared;
    }
    bool recovered = false;
    {
        const RenoirVm::ScopedReset reset{RenoirVm::ScopedReset::Entry::Exclusive};
        if (!reset.ownsExclusiveEpoch())
            return blocked("exclusive_epoch");
        auto *storage = IOMallocZero(sizeof(ReplayLease));
        if (!storage)
            return blocked("replay_lease_allocation");
        retainObject(scope.accelerator());
        auto *lease = new (storage) ReplayLease{
            scope.accelerator(), field<const void *>(scope.accelerator(), 0x1a38), reset.generation,
        };
        lease->preparation = preparation;
        const auto capture = __atomic_load_n(&captureReplayUserQueues, __ATOMIC_ACQUIRE);
        const auto mapIrq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto mapGeneration = ReplayMapMutation::generation;
        const bool mapStable = !ReplayMapMutation::active;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, mapIrq);
        const char *savedBlocker = "replay_producer_active";
        if (mapStable && canInspectReplay(scope)) {
            savedBlocker = capture && capture(scope.accelerator(), lease, holdReplayUserQueue) ?
                savedReplayBlocker(scope, lease, true) : "user_queue_lease";
        }
        lease->preparation = nullptr;
        if (savedBlocker) {
            blocked(savedBlocker);
        } else {
            auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            auto *event = findEvent(scope.accelerator());
            bool owned = event && !VmidMutation::active && !ReplayMapMutation::active &&
                ReplayMapMutation::generation == mapGeneration;
            for (const auto *other = replayLeases; other && owned; other = other->next) {
                owned = other->accelerator != lease->accelerator ||
                    (other->replayClosed && other->generation < lease->generation);
                if (other->accelerator == lease->accelerator) {
                    for (auto *task = other->tasks; task && owned; task = task->next)
                        owned = !task->computeMappingsHeld;
                }
            }
            void *vmm = nullptr;
            UInt32 masks[2]{};
            for (const auto *task = lease->tasks; task && owned; task = task->next) {
                if (!task->context)
                    continue;
                if (vmm && task->vmm != vmm) {
                    owned = false;
                    break;
                }
                vmm = task->vmm;
                for (UInt32 hub = 0; hub < 2; ++hub) {
                    const auto vmid = task->vmid[hub];
                    owned &= field<void *>(task->context, 0x18) == vmm &&
                        field<UInt32>(task->context, 0x118 + hub * sizeof(UInt32)) == vmid &&
                        (!vmid || field<void *>(vmidSlot(vmm, hub, vmid), 0) == task->context);
                    if (vmid)
                        masks[hub] |= 1u << vmid;
                }
            }
            if (owned && vmm) {
                for (const auto *other = replayLeases; other; other = other->next) {
                    for (const auto *task = other->tasks; task; task = task->next) {
                        if (task->vmm == vmm) {
                            for (UInt32 hub = 0; hub < 2; ++hub) {
                                if (task->vmid[hub])
                                    masks[hub] |= 1u << task->vmid[hub];
                            }
                        }
                    }
                }
                for (UInt32 hub = 0; hub < 2; ++hub)
                    owned &= __builtin_popcount(ClientVmids & ~(event->leasedVmids(vmm, hub) | masks[hub])) >= 2;
            }
            if (owned && diagnostic) {
                const auto *command = lease->commands;
                while (command && (command->hardwareChannel != trial.hardwareChannel ||
                                   command->channelId != trial.channelId || command->stamp != trial.stamp))
                    command = command->next;
                owned = command && trial.phase == TrialPhase::Running;
            }
            NativeRecovery recovery{scope, reset, recover, current_thread(), nativeRecoveries, *lease};
            if (owned) {
                event->retain();
                lease->next = replayLeases;
                replayLeases = lease;
                __atomic_fetch_add(&replayLeaseCount, 1, __ATOMIC_RELEASE);
                nativeRecoveries = &recovery;
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

            if (!owned) {
                blocked("replay_lease_ownership");
            } else {
                invoke(target);
                UInt64 deadline = 0;
                clock_interval_to_deadline(1, NSEC_PER_SEC, &deadline);
                irq = IOSimpleLockLockDisableInterrupt(eventsLock);
                auto **link = &nativeRecoveries;
                while (*link != &recovery)
                    link = &(*link)->next;
                *link = recovery.next;
                if (diagnostic && (!recovery.resetEntered || !lease->replayStarted)) {
                    if (!__atomic_load_n(&trialBlocker, __ATOMIC_ACQUIRE))
                        blocked(recovery.resetEntered ? "native_replay_not_started" : "native_reset_not_entered");
                    trial.phase = recovery.resetEntered ? TrialPhase::Failed : TrialPhase::Rejected;
                }
                if (recovery.resetEntered || lease->deferred) {
                    // Enqueue can outlive the restart stack, as can GPU
                    // execution on the direct path. Keep ownership visible.
                    lease->replayClosed = true;
                    lease->pollDeadline = deadline;
                    if (!event->stopping)
                        event->request();
                    lease = nullptr;
                } else {
                    auto **entry = &replayLeases;
                    while (*entry != lease)
                        entry = &(*entry)->next;
                    *entry = lease->next;
                    __atomic_fetch_sub(&replayLeaseCount, 1, __ATOMIC_RELEASE);
                }
                IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
                event->release();
                recovered = true;
            }
        }
        if (lease)
            dropReplayLeases(lease);
    }
    finishReplayIfIdle(scope);
    if (!RenoirVm::hardwareResetEpoch.blocksRecoveryPublication())
        wakeRecoveryPublication(scope);
    return recovered;
}

NativeRecovery *currentRecovery(const void *accelerator) {
    if (!eventsLock)
        return nullptr;
    const auto thread = current_thread();
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *item = nativeRecoveries;
    while (item && (item->thread != thread || item->scope.accelerator() != accelerator))
        item = item->next;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return item;
}

ReplayLease *replayLeaseForHardware(const void *hardware) {
    const auto generation = RenoirVm::hardwareResetEpoch.generation();
    auto *lease = replayLeases;
    while (lease && (lease->hardware != hardware || lease->generation != generation))
        lease = lease->next;
    return lease;
}

UInt64 replayRetryDeadline(const LockedWorkloop &scope) {
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return 0;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *lease = replayLeaseForHardware(field<const void *>(scope.accelerator(), 0x1a38));
    const bool pending = lease && lease->replayStarted && lease->replayClosed && !lease->failed &&
        mach_absolute_time() < lease->pollDeadline;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    UInt64 deadline = 0;
    if (pending)
        clock_interval_to_deadline(10, NSEC_PER_MSEC, &deadline);
    return deadline;
}

ReplayCommand *findReplayCommand(ReplayLease &lease, const void *info) {
    if (!(field<UInt32>(info, 0) & 0x20))
        return nullptr;
    const auto queue = field<UInt32>(info, 0x1c);
    const auto stamp = field<UInt32>(info, 0x18);
    auto *command = lease.commands;
    while (command && (command->channelId != queue || command->stamp != stamp))
        command = command->next;
    if (!command || field<UInt32>(info, 0x14) != command->count ||
        field<const void *>(info, 0x40) != command->blockFence)
        return nullptr;
    const auto vmid = field<UInt32>(info, 4);
    const bool skip = field<UInt32>(info, 0) & 2;
    if (command->userQueue) {
        // Native replay takes the VMID from the restored user MQD and
        // leaves the submit-info VMID zero for the user-queue path.
        if (vmid || field<const void *>(info, 8) != command->userQueue->queue ||
            skip != command->completedBeforeReset)
            return nullptr;
    } else if ((!skip && vmid != command->vmid[0] && vmid != command->vmid[1]) || (skip && vmid)) {
        return nullptr;
    }
    for (UInt32 index = 0; index < command->count; ++index) {
        const auto *ib = static_cast<const UInt8 *>(info) + 0x48 + index * 0x28;
        const auto size = UInt64(field<UInt32>(ib, 4)) * sizeof(UInt32);
        if (size != (skip ? 0 : command->ib[index].size) ||
            (size && field<UInt64>(ib, 0x10) != command->ib[index].start))
            return nullptr;
    }
    return command;
}

bool finishReplayIfIdle(const LockedWorkloop &scope) {
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return false;
    const auto check = __atomic_load_n(&checkReplayIdle, __ATOMIC_ACQUIRE);
    const auto headEntry = __atomic_load_n(&replayRingHead, __ATOMIC_ACQUIRE);
    if (!check || !headEntry)
        return false;
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *lease = replayLeaseForHardware(field<const void *>(scope.accelerator(), 0x1a38));
    bool done = lease && lease->replayStarted && lease->replayClosed && !lease->failed;
    for (const auto *command = done ? lease->commands : nullptr; command && done; command = command->next)
        done = command->phase == ReplayCommand::Submitted ||
            (command->phase == ReplayCommand::Saved && (!command->userQueue || command->completedBeforeReset));
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!done)
        return false;

    const RenoirVm::ScopedReset reset{RenoirVm::ScopedReset::Entry::ReplayCompletion, lease->generation};
    if (!reset.ownsExclusiveEpoch())
        return false;
    // Check actual consumers and physical ring heads. A synthetic stamp,
    // a scheduler cursor, or a logical timestamp interrupt cannot settle
    // an IB lease.
    if (!check(lease->hardware))
        return false;
    for (const auto *queue = lease->userQueues; queue; queue = queue->next) {
        if (!queue->replayPublished)
            continue;
        const auto *stamp = computeStamp(*queue);
        const auto *read = field<const volatile UInt32 *>(queue->queue, 0xf8);
        const auto *write = field<const volatile UInt64 *>(queue->queue, 0x108);
        if (!stamp || !read || !write || !field<UInt8>(queue->queue, 0x118) ||
            __atomic_load_n(write, __ATOMIC_ACQUIRE) != queue->replayTail ||
            __atomic_load_n(read, __ATOMIC_ACQUIRE) != static_cast<UInt32>(queue->replayTail) ||
            __atomic_load_n(stamp, __ATOMIC_ACQUIRE) != queue->replayStamp)
            return false;
    }
    for (const auto *command = lease->commands; command; command = command->next) {
        if (command->userQueue || command->phase == ReplayCommand::Saved)
            continue;
        const auto *ring = command->ring;
        const auto *table = ring ? field<const mach_vm_address_t *>(ring, 0) : nullptr;
        if (!table || table[0x168 / sizeof(*table)] != headEntry)
            return false;
        // Read the same hardware source as AMDRTRing::getHead, before its
        // modulo operation can turn an unavailable MMIO value into an RPTR.
        UInt64 head = 0;
        if (field<UInt8>(ring, 0xa4) & 1) {
            const auto *writeback = field<const volatile UInt64 *>(ring, 0xb0);
            if (!writeback || reinterpret_cast<uintptr_t>(writeback) % alignof(UInt64))
                return false;
            head = __atomic_load_n(writeback, __ATOMIC_ACQUIRE);
            if (head == UINT64_MAX)
                return false;
        } else {
            using ReadRegister = UInt32 (*)(const void *, UInt32);
            const auto reg = field<UInt32>(ring, 0x8c);
            const auto *access = field<const void *>(ring, 0x68);
            const auto *methods = access ? field<const mach_vm_address_t *>(access, 0) : nullptr;
            if (!reg || !methods || !methods[0x118 / sizeof(*methods)])
                return false;
            head = reinterpret_cast<ReadRegister>(methods[0x118 / sizeof(*methods)])(access, reg);
            if (head == UINT32_MAX)
                return false;
        }
        const auto shift = field<UInt8>(ring, 0x9c);
        const auto count = field<UInt32>(ring, 0x30);
        if (shift >= 64 || !count || (head >> shift) % count != field<UInt32>(ring, 0x54))
            return false;
    }
    if (!check(lease->hardware) || !reset.ownsExclusiveEpoch())
        return false;
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (lease->failed) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return false;
    }
    ReplayLease *completed = nullptr;
    auto **tail = &completed;
    auto **link = &replayLeases;
    while (*link) {
        auto *entry = *link;
        if (entry->accelerator != lease->accelerator || entry->generation > reset.generation) {
            link = &entry->next;
            continue;
        }
        *link = entry->next;
        *tail = entry;
        tail = &entry->next;
        __atomic_fetch_sub(&replayLeaseCount, 1, __ATOMIC_RELEASE);
    }
    *tail = nullptr;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    UInt32 mappings = 0;
    for (const auto *batch = completed; batch; batch = batch->next) {
        for (const auto *mapping = batch->mappings; mapping; mapping = mapping->next)
            ++mappings;
    }
    dropReplayLeases(completed);
    const bool reconciled = RenoirVm::hardwareResetEpoch.reconcile(reset.generation);
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (trial.phase == TrialPhase::Running && trial.accelerator == scope.accelerator()) {
        trial.retiredMappings = mappings;
        trial.phase = !reconciled ? TrialPhase::Failed : trial.executed ? TrialPhase::Complete : TrialPhase::MissingReplay;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return reconciled;
}

bool allowRecoveryTrialDispatch(const void *channel, const void *info) {
    using namespace Detail;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    bool hold = false;
    const auto phase = trial.phase;
    if (phase == TrialPhase::Armed || phase == TrialPhase::Held || phase == TrialPhase::Running) {
        if (phase != TrialPhase::Running && mach_absolute_time() >= trial.deadline) {
            __atomic_store_n(&trialBlocker, phase == TrialPhase::Armed ? "no_eligible_submission" : "engine_idle_timeout",
                             __ATOMIC_RELEASE);
            trial.phase = TrialPhase::Rejected;
        } else if (field<const void *>(channel, 0x20) == field<const void *>(trial.accelerator, 0x1a38)) {
            const auto id = field<UInt32>(info, 0x1c);
            const auto stamp = field<UInt32>(info, 0x18);
            if (phase != TrialPhase::Armed) {
                hold = trial.hardwareChannel == channel && trial.channelId == id && trial.stamp == stamp;
            } else {
                const auto count = field<UInt32>(info, 0x14);
                const auto flags = field<UInt32>(info, 0);
                bool hasIb = false;
                for (UInt32 index = 0; index < count && count <= 4; ++index)
                    hasIb |= field<UInt32>(info, 0x4c + index * 0x28) != 0;
                auto *event = findEvent(trial.accelerator);
                if (hasIb && !(flags & 0x22) && event && !event->stopping && supportsSavedReplay(channel)) {
                    trial.phase = TrialPhase::Held;
                    trial.hardwareChannel = channel;
                    trial.channelId = id;
                    trial.stamp = stamp;
                    event->request();
                    hold = true;
                }
            }
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return !hold;
}

void runRecoveryTrial(const LockedWorkloop &scope) {
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(scope.accelerator());
    const bool pending = trial.phase == TrialPhase::Held && trial.accelerator == scope.accelerator();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!event)
        return;
    if (!pending) {
        if (!event->preparedCompute.nativeWaiting)
            event->preparedCompute.clear();
        return;
    }

    const auto *hardware = field<const void *>(scope.accelerator(), 0x1a38);
    const auto idle = __atomic_load_n(&checkReplayIdle, __ATOMIC_ACQUIRE);
    const bool quiescent = idle && idle(hardware) && canInspectReplay(scope) &&
        !event->preparedCompute.nativeWaiting && !RenoirVm::hardwareResetEpoch.blocksRecoveryPublication();
    auto *accelerator = scope.accelerator();
    bool awaitingRunlist = false;
    const auto *preparationBlocker = quiescent ?
        savedReplayBlocker(scope, nullptr, false, &event->preparedCompute, &awaitingRunlist) : nullptr;
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (trial.phase != TrialPhase::Held) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return;
    }
    if (preparationBlocker || mach_absolute_time() >= trial.deadline) {
        const auto *reason = preparationBlocker ? preparationBlocker :
            awaitingRunlist ? "compute_runlist_timeout" : "engine_idle_timeout";
        __atomic_store_n(&trialBlocker, reason, __ATOMIC_RELEASE);
        trial.phase = TrialPhase::Rejected;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        event->preparedCompute.clear();
        wakeRecoveryPublication(scope);
        return;
    }
    if (!quiescent || awaitingRunlist) {
        UInt64 retry = 0;
        clock_interval_to_deadline(2, NSEC_PER_MSEC, &retry);
        event->queueRetry(retry);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return;
    }
    trial.phase = TrialPhase::Running;
    const auto *heldChannel = trial.hardwareChannel;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

    // Use a native channel with an empty FIFO as the initiator. X5000
    // can attribute the initiating channel's outstanding task to the
    // failure and deliberately omit its IBs during replay.
    void *initiator = nullptr;
    const auto count = field<UInt32>(accelerator, 0x1e78);
    constexpr size_t Slots = (0x1e78 - 0x1a78) / sizeof(void *);
    for (UInt32 index = 0; index < count && count <= Slots; ++index) {
        auto *channel = field<void *>(accelerator, 0x1a78 + index * sizeof(void *));
        if (!channel || !field<const void *>(channel, 0xe8) ||
            field<const void *>(channel, 0xe8) == heldChannel ||
            field<uintptr_t>(channel, 0x78) != field<uintptr_t>(channel, 0x80))
            continue;
        const SavedFifo ring{field<uintptr_t>(channel, 0x98), field<uintptr_t>(channel, 0xa0),
                            field<uintptr_t>(channel, 0x80), field<UInt32>(channel, 0x8c)};
        uintptr_t firstCandidate = 0;
        size_t candidates = 0;
        if (!selectSavedFifo(accelerator, channel, ring, firstCandidate, candidates) || candidates)
            continue;
        initiator = channel;
        break;
    }
    const auto recover = __atomic_load_n(&recoverRetirements, __ATOMIC_ACQUIRE);
    const auto invoke = __atomic_load_n(&trialReplayEntry, __ATOMIC_ACQUIRE);
    if (!initiator)
        __atomic_store_n(&trialBlocker, static_cast<const char *>("no_empty_initiator"), __ATOMIC_RELEASE);
    if (!initiator || !restartWithRecovery(initiator, scope, recover, invoke, true, &event->preparedCompute)) {
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        trial.phase = TrialPhase::Rejected;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        wakeRecoveryPublication(scope);
    }
    event->preparedCompute.clear();
}

bool deferNativeRestart(void *machine, const LockedWorkloop &scope) {
    if (!restartNotificationVerified)
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(scope.accelerator());
    const bool owned = event && event->machine == machine && !event->stopping;
    const bool pending = owned && (event->hasRetirements() || RenoirVm::hardwareResetEpoch.blocksRecoveryPublication());
    if (owned)
        event->restartDeferred = pending;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    // The native caller still owns the recovery request. By returning
    // before restart_channel consumes it, keep the scheduler running and
    // leave the request available for the same native event after settlement.
    return pending;
}

bool ownsNativeSdmaTicket(const void *accelerator, const void *vmm, RenoirVm::Ticket ticket) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *event = findEvent(accelerator);
    const bool owned = event && event->ownsSdmaTicket(vmm, ticket);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return owned;
}

template <typename Visit>
bool visitSdma(const void *channel, Visit visit) {
    if (!__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    bool matched = false;
    for (auto *event = events; event && epoch && !matched; event = event->next)
        matched |= event->visitSdma(channel, epoch, [&](MappingRetirement &entry) {
            return visit(*event, entry, epoch);
        });
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return matched;
}

bool hasSdmaPending(const void *channel) {
    return visitSdma(channel, [](RetirementEvent &, MappingRetirement &, uint64_t) { return true; });
}

void bindSdmaDescriptor(const void *channel, const void *descriptor, UInt32 stamp) {
    const auto *hardware = field<const void *>(const_cast<void *>(channel), 0xe8);
    visitSdma(hardware, [&](RetirementEvent &, MappingRetirement &entry, uint64_t epoch) {
        entry.sdmaInvalidate.bindDescriptor(epoch, channel, descriptor, stamp);
        return false;
    });
}

void bindSdmaSubmission(const void *channel, const void *submitInfo) {
    if (!__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE))
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    for (auto *event = events; epoch && event; event = event->next)
        event->observeSdmaCommit(channel, submitInfo, epoch);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

bool allowSdmaDispatch(const void *channel, const void *info) {
    if (RenoirVm::hardwareResetEpoch.blocksRecoveryPublication())
        return false;
    if (!__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE))
        return true;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    bool allowed = !RenoirVm::hardwareResetEpoch.blocksRecoveryPublication();
    for (auto *event = events; epoch && event && allowed; event = event->next)
        allowed = event->allowSdmaDispatch(channel, info, epoch);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return allowed;
}

void observeSdmaProgress(const void *channel) {
    visitSdma(channel, [&](RetirementEvent &event, MappingRetirement &entry, uint64_t epoch) {
        if (entry.sdmaInvalidate.observeFence(epoch, channel))
            event.notifyRecoveryProgress();
        return false;
    });
}

constexpr RenoirSdmaHooks::Callbacks sdmaCallbacks{
    hasSdmaPending, bindSdmaDescriptor, bindSdmaSubmission, allowSdmaDispatch, observeSdmaProgress,
    allowReplayDispatch, notifyReplayHardwareProgress, allowRecoveryTrialDispatch,
};

void settleNativeRetirements(const LockedWorkloop &scope) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(scope.accelerator());
    if (event)
        event->retain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (event) {
        event->drain(scope);
        event->release();
    }
}

constexpr Owner nativeOwner{
    beginNativeUnwire, endNativePteRelease, beginNativeRecovery, settleNativeRetirements, ownsNativeSdmaTicket,
};

bool initializeEventMachine(void *machine, void *accelerator, UInt32 options, int channels) {
    const bool initialized = originalInit(machine, accelerator, options, channels);
    const auto table = __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE);
    const auto report = [](const char *status) { __atomic_store_n(&eventAttachStatus, status, __ATOMIC_RELEASE); };
    if (!initialized || !accelerator || !table || *static_cast<const mach_vm_address_t *>(accelerator) != table ||
        !__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE)) {
        report(!initialized ? "native_init" : !table ? "vega10_binding" : "accelerator_owner");
        return initialized;
    }

    auto *loop = field<IOWorkLoop *>(machine, 0x58);
    auto *mutex = field<IOLock *>(accelerator, 0x88);
    if (!loop || !mutex || field<void *>(machine, 0x10) != accelerator) {
        report("native_workloop_owner");
        return initialized;
    }

    auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *detached = findEvent(accelerator);
    if (detached && !detached->machine && detached->stopping && !detached->reattaching && !detached->permanentStop) {
        detached->reattaching = true;
        detached->retain();
    } else {
        detached = nullptr;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
    if (detached) {
        const bool attached = detached->reattach(loop, mutex);
        state = IOSimpleLockLockDisableInterrupt(eventsLock);
        detached->reattaching = false;
        if (attached)
            detached->resume(machine);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
        report(attached ? "reattached" : "workloop_reattach");
        detached->release();
        return initialized;
    }

    auto *event = new RetirementEvent;
    if (!event) {
        report("event_allocation");
        return initialized;
    }
    if (const auto *error = event->attach(machine, static_cast<OSObject *>(accelerator), loop, mutex)) {
        report(error);
        event->release();
        return initialized;
    }
    state = IOSimpleLockLockDisableInterrupt(eventsLock);
    const bool inserted = findEvent(accelerator) == nullptr;
    if (inserted) {
        event->next = events;
        events = event;
        report("attached");
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
    if (!inserted) {
        loop->removeEventSource(event);
        event->release();
    }
    return initialized;
}

void stopEventMachine(void *machine) {
    RetirementEvent *event = nullptr;
    if (__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE)) {
        const auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **entry = &events;
        while (*entry && (*entry)->machine != machine)
            entry = &(*entry)->next;
        event = *entry && !(*entry)->stopping ? *entry : nullptr;
        if (event) {
            invalidateSchedulerObservations();
            event->stopping = true;
            event->retain();
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
    }
    if (event) {
        field<IOWorkLoop *>(machine, 0x58)->removeEventSource(event);
    }
    originalStop(machine);
    if (event) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        event->machine = nullptr;
        event->nativeLockThread = nullptr;
        const bool unlinked = unlinkDetachedEvent(event);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (unlinked)
            event->release();
        event->release();
    }
}

void closeAcceleratorProvider(void *accelerator, unsigned kind, Operation original) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(accelerator);
    const bool deferred = event && originalDeviceClose && originalDisplayClose &&
        nativeWakeRequired() && event->deferClose(kind);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!deferred)
        original(accelerator);
}

void deviceClose(void *accelerator) {
    closeAcceleratorProvider(accelerator, 1, originalDeviceClose);
}

void displayClose(void *accelerator) {
    closeAcceleratorProvider(accelerator, 2, originalDisplayClose);
}

void acceleratorStop(void *accelerator, void *provider) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *event = findEvent(accelerator))
        event->permanentStop = true;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    originalAcceleratorStop(accelerator, provider);
}

void acceleratorLock(void *accelerator) {
    lockAccelerator(accelerator);
    if (!__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE))
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *event = findEvent(accelerator))
        event->nativeLockThread = current_thread();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void acceleratorUnlock(void *accelerator) {
    if (__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE)) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        if (auto *event = findEvent(accelerator)) {
            if (event->nativeLockThread == current_thread())
                event->nativeLockThread = nullptr;
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }
    unlockAccelerator(accelerator);
}

void deallocateGartAddress(void *task, const void *map, UInt64 address) {
    const ReplayMapMutation mutation;
    if (deferReplayDeallocate(task, map, address, originalDeallocate))
        return;
    if (__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&gartAddressRoutesReady, __ATOMIC_ACQUIRE) &&
        field<UInt8>(task, 0x268) != 1) {
        auto *allocator = field<void *>(task, 0x258);
        const auto range = mappingRange(map, address);
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto *event = findEvent(field<void *>(task, 0x10));
        auto *entry = event ? event->findMapping(map, RenoirVm::Path::Gart, false) : nullptr;
        const bool deferred = entry && entry->resources.deferAddress(allocator, range, releaseGartAddress);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (deferred)
            return;
    }
    if (!deferStandalonePte(const_cast<void *>(map), false, originalDeallocate, task, address))
        originalDeallocate(task, map, address);
}

void releaseSdmaAddress(void *allocator, RenoirVm::GpuVaRange range, void *cookie) {
    const auto *mapping = static_cast<const MappingRetirement *>(cookie);
    using Release = void (*)(void *, uint64_t, uint64_t);
    const auto *table = *static_cast<const uintptr_t *const *>(allocator);
    reinterpret_cast<Release>(table[0x160 / sizeof(uintptr_t)])(allocator, range.start, range.size);
    field<UInt64>(mapping->sdmaAddress.task, 0xe8 + mapping->sdmaAddress.zone * sizeof(UInt64)) -= range.size;
}

void deallocateSdmaAddress(void *task, const void *map, UInt64 address) {
    const ReplayMapMutation mutation;
    if (deferReplayDeallocate(task, map, address, originalSdmaDeallocate))
        return;
    if (__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE)) {
        const auto *accelerator = field<void *>(task, 0x10);
        const auto find = [accelerator, map] {
            const auto *event = findEvent(accelerator);
            return event ? event->findMapping(map, RenoirVm::Path::Sdma, false) : nullptr;
        };
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto *candidate = find();
        const bool pending = candidate && candidate->sdmaAddress.task == task;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (pending) {
            const auto range = sdmaRange(map, address);
            // The native virtual accessor must run without the spin lock.
            // Look up the lease again before using it to record the release.
            irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            auto *entry = find();
            const bool owned = entry && entry->sdmaAddress.task == task;
            if (owned) {
                const auto zone = entry->sdmaAddress.zone;
                auto *allocator = field<void *>(task, 0x168 + zone * sizeof(void *));
                if (!entry->resources.deferScopedAddress(allocator, range, releaseSdmaAddress, entry))
                    entry->invalidation.requireRecovery(entry->ticket);
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (owned)
                return;
        }
    }
    if (!deferStandalonePte(const_cast<void *>(map), false, originalSdmaDeallocate, task, address))
        originalSdmaDeallocate(task, map, address);
}

void freeVmBlock(void *vmm, RenoirVm::NativePageTableHead *head) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE) && caller == contextBlockFreeReturn) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto *scope = sdmaReleases;
        while (scope && scope->thread != current_thread())
            scope = scope->next;
        const bool owned = scope && scope->vmm == vmm;
        if (owned && !scope->mapping->resources.deferBlock(vmm, *head, originalFreeVmBlock))
            scope->mapping->invalidation.requireRecovery(scope->mapping->ticket);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (owned)
            return;
    }
    originalFreeVmBlock(vmm, head);
}

void releaseContextOperation(void *vmm, void *context, ReleaseContext release, bool close) {
    VmidMutation mutation;
    if (context && __atomic_load_n(&routesReady, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE) &&
        field<mach_vm_address_t>(vmm, 0) == x5000VmmVtable) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        bool deferred = false;
        for (auto *lease = replayLeases; lease && !deferred; lease = lease->next) {
            for (auto *entry = lease->tasks; entry && !deferred; entry = entry->next) {
                if (entry->context == context && entry->vmm == vmm) {
                    (close ? entry->close : entry->release) = release;
                    lease->deferred = deferred = true;
                }
            }
        }
        for (auto *record = pendingPtes; record && !deferred; record = record->nextPending) {
            if (record->vmm == vmm && record->context == context) {
                (close ? record->closeContext : record->releaseContext) = release;
                deferred = true;
            }
        }
        if (__atomic_load_n(&activeVmidRetirements, __ATOMIC_RELAXED)) {
            for (auto *event = events; event && !deferred; event = event->next)
                deferred = event->deferContext(vmm, context, release, close);
        }
        if (!deferred)
            mutation.beginLocked(vmm);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (deferred)
            return;
    }
    release(vmm, context);
}

void releaseVmContext(void *vmm, void *context) {
    releaseContextOperation(vmm, context, originalReleaseContext, true);
}

void releaseVmid(void *vmm, void *context) {
    releaseContextOperation(vmm, context, originalReleaseVmid, false);
}

bool assignVmid(void *vmm, void *context, UInt32 *vmid, void *channel, void **event, bool *update) {
    if (!__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE) ||
        field<mach_vm_address_t>(vmm, 0) != x5000VmmVtable)
        return originalAssignVmid(vmm, context, vmid, channel, event, update);

    // Retirement must not reserve the victim between Apple's selection
    // and the ownership-table update. The native wait can release locks or
    // call recovery, so publish this scope without holding the list lock.
    VmidMutation mutation;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    mutation.beginLocked(vmm);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return originalAssignVmid(vmm, context, vmid, channel, event, update);
}

UInt32 waitForVmid(void *vmm, UInt32 hub, void *context) {
    if ((!__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE) &&
         !__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE)) || hub >= 2 ||
        field<mach_vm_address_t>(vmm, 0) != x5000VmmVtable || field<UInt32>(context, 0x118 + hub * sizeof(UInt32)))
        return originalWaitForVmid(vmm, hub, context);

    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    UInt32 mask = 0;
    for (const auto *event = events; event; event = event->next)
        mask |= event->leasedVmids(vmm, hub);
    for (const auto *lease = replayLeases; lease; lease = lease->next) {
        for (const auto *task = lease->tasks; task; task = task->next) {
            if (task->vmm == vmm && task->vmid[hub])
                mask |= 1u << task->vmid[hub];
        }
    }
    if (!mask) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return originalWaitForVmid(vmm, hub, context);
    }

    // Admission always leaves two slots outside the lease, and the pinned
    // context occupies at most one on this hub. Use the native preference for
    // the first free slot, then the oldest eligible owner (rightmost tie).
    const auto *pinned = field<void *>(vmm, 0xb38);
    const auto serial = field<UInt32>(vmm, 0xa98);
    UInt32 selected = static_cast<UInt32>(__builtin_ctz(ClientVmids & ~mask));
    UInt32 age = 0;
    for (UInt32 candidate = FirstClientVmid; candidate <= LastClientVmid; ++candidate) {
        if (mask & (1u << candidate))
            continue;
        auto *slot = vmidSlot(vmm, hub, candidate);
        const auto *slotOwner = field<void *>(slot, 0);
        if (!slotOwner) {
            selected = candidate;
            break;
        }
        const auto candidateAge = serial - field<UInt32>(slot, 0x48);
        if (slotOwner != pinned && candidateAge >= age) {
            age = candidateAge;
            selected = candidate;
        }
    }
    auto *slot = vmidSlot(vmm, hub, selected);
    const auto *victim = field<void *>(slot, 0);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

    if (victim && victim != context) {
        // These are the event machine methods used by native waitForVMID.
        auto *machine = field<void *>(vmm, 0x20);
        const auto *table = *static_cast<const mach_vm_address_t *const *>(machine);
        using Test = bool (*)(void *, const void *);
        using Finish = void (*)(void *, const void *);
        if (!reinterpret_cast<Test>(table[0x190 / sizeof(*table)])(machine, slot + 8))
            reinterpret_cast<Finish>(table[0x188 / sizeof(*table)])(machine, slot + 8);
    }
    return selected;
}

bool assignAddress(void *map, UInt64 address) {
    const ReplayMapMutation mutation;
    if (__atomic_load_n(&queuedPtes, __ATOMIC_ACQUIRE) && blocksMapping(map))
        return false;
    if ((__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) ||
         __atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE) ||
         __atomic_load_n(&queuedPtes, __ATOMIC_ACQUIRE)) &&
        __atomic_load_n(&gartAddressRoutesReady, __ATOMIC_ACQUIRE)) {
        auto *task = field<void *>(map, 0x90);
        if (task) {
            const auto sdma = field<UInt8>(task, 0x268) == 1;
            const auto zone = field<UInt32>(map, 0x78);
            if (sdma && zone >= TaskZones)
                return false;
            const auto range = sdma ? sdmaRange(map, address) : mappingRange(map, address);
            if (!range.valid())
                return false;
            auto *allocator = sdma ? field<void *>(task, 0x168 + zone * sizeof(void *)) : field<void *>(task, 0x258);
            const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            auto *event = findEvent(field<void *>(task, 0x10));
            bool reserved = event && event->reservesAddress(allocator, range);
            for (const auto *record = pendingPtes; record && !reserved; record = record->nextPending)
                reserved = (!record->captured && record->accelerator == field<void *>(task, 0x10)) ||
                    (record->allocator == allocator && record->range.valid() && range.valid() &&
                     record->range.overlaps(range));
            for (const auto *lease = replayLeases; lease && !reserved; lease = lease->next) {
                for (const auto *mapping = lease->mappings; mapping && !reserved; mapping = mapping->next)
                    reserved = mapping->resources.reservesAddress(allocator, range);
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (reserved)
                return false;
        }
    }
    return (!__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE) ||
            !trackedPte(map) || reservePteRecord(map)) && originalAssignAddress(map, address);
}

bool prepareMapping(void *map) {
    const ReplayMapMutation mutation;
#ifdef RENOIR_SHARED_MAP
    return !blocksMapping(map) && SharedMap::prepare(map,originalPrepareMapping);
#else
    return !blocksMapping(map) && originalPrepareMapping(map);
#endif
}

UInt32 wireBacking(void *backing) {
    const ReplayMapMutation mutation;
    if (blocksBacking(backing))
        return 0;
    if (__atomic_load_n(&unwireLifetimeRoutesReady, __ATOMIC_ACQUIRE)) {
        const auto *accelerator = field<void *>(backing, 0x28);
        const auto table = __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE);
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const bool needsReservation = table && accelerator && field<mach_vm_address_t>(accelerator, 0) == table &&
            !findUnwireRecord(backing);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (needsReservation) {
            auto *storage = IOMallocZero(sizeof(DeferredUnwire));
            if (!storage)
                return 0;
            auto *record = new (storage) DeferredUnwire;
            record->pending.memory = backing;
            irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            auto **link = unwireRecordLink(backing);
            if (!*link) {
                *link = record;
                record = nullptr;
            }
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (record)
                IOFree(record, sizeof(*record));
        }
    }
    return originalWireBacking(backing);
}

} // namespace Detail

SdmaReleaseScope::SdmaReleaseScope(const void *accelerator, const void *mapping, void *context) {
    using namespace Detail;
    if (!context || !__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE))
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(accelerator);
    auto *entry = event ? event->findMapping(mapping, RenoirVm::Path::Sdma, true) : nullptr;
    if (entry && entry->resources.ownsContext(context)) {
        call = {current_thread(), context, field<void *>(context, 0x18), entry, sdmaReleases};
        sdmaReleases = &call;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

SdmaReleaseScope::~SdmaReleaseScope() {
    using namespace Detail;
    if (!call.mapping)
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    if (!call.mapping->sdmaInvalidate.tracks(epoch, field<const void *>(call.vmm, 0x30)))
        call.mapping->invalidation.requireRecovery(call.mapping->ticket);
    auto **entry = &sdmaReleases;
    while (*entry != &call)
        entry = &(*entry)->next;
    *entry = call.next;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void beginSdmaPacket(const void *channel, const void *range, bool retirementPacket) {
    using namespace Detail;
    if (!channel || !__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE))
        return;
    const auto *hardware = *reinterpret_cast<const void *const *>(static_cast<const UInt8 *>(channel) + 0x20);
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const MappingRetirement *authorized = nullptr;
    if (retirementPacket && range) {
        auto *scope = sdmaReleases;
        while (scope && scope->thread != current_thread())
            scope = scope->next;
        if (scope && field<const void *>(scope->vmm, 0x30) == channel) {
            RenoirVm::GpuVaRange actual{};
            __builtin_memcpy(&actual, range, sizeof(actual));
            const auto epoch = RenoirVm::hardwareResetEpoch.available();
            if (actual == scope->mapping->sdmaAddress.unmapRange && scope->mapping->ticket.generation == epoch &&
                !scope->mapping->sdmaInvalidate.tracks(epoch, channel))
                authorized = scope->mapping;
        }
    }
    for (auto *event = events; event; event = event->next)
        event->noteSdmaWriter(hardware, authorized);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

static bool matchesLiveSdmaRegisters(const void *vmm, const UInt32 *packet, UInt32 dwords,
                                      const UInt32 *masks, const UInt32 *leasedVmids) {
    constexpr UInt32 RegisterMask = 0x3ffff;
    constexpr UInt32 PacketDwords = 21;
    for (UInt32 hub = 0; hub < 2; ++hub) {
        if ((masks[hub] & leasedVmids[hub]) != leasedVmids[hub])
            return false;
        if (!masks[hub])
            continue;
        if (dwords < PacketDwords)
            return false;

        // X5000 stores separate CPU and SDMA register groups per hub.
        // Require the live SDMA slot for the range, request and ACK.
        const auto *regs = static_cast<const UInt8 *>(vmm) + 0xdc0 + hub * 0x358;
        UInt32 expected[4];
        __builtin_memcpy(expected, regs, sizeof(expected));
        if (!expected[0] || !expected[1] || !expected[2] || !expected[3] ||
            (packet[1] & RegisterMask) != expected[0] || (packet[4] & RegisterMask) != expected[1] ||
            (packet[7] & RegisterMask) != expected[2] || (packet[16] & 3u) || packet[16] >> 2 != expected[3])
            return false;

        dwords -= PacketDwords;
        packet += PacketDwords;
    }
    return dwords == 0;
}

void recordSdmaEmission(const void *channel, const UInt32 *packet, const void *range,
                        const UInt32 *masks, UInt32 dwords) {
    using namespace Detail;
    if (!packet || !range || !masks || !__atomic_load_n(&activeVmidRetirements, __ATOMIC_ACQUIRE))
        return;

    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *scope = sdmaReleases;
    while (scope && scope->thread != current_thread())
        scope = scope->next;
    if (scope && field<const void *>(scope->vmm, 0x30) == channel) {
        auto &entry = *scope->mapping;
        RenoirVm::GpuVaRange actual{};
        __builtin_memcpy(&actual, range, sizeof(actual));
        if (entry.ticket.generation != RenoirVm::hardwareResetEpoch.available() ||
            !(actual == entry.sdmaAddress.unmapRange) ||
            !matchesLiveSdmaRegisters(scope->vmm, packet, dwords, masks, entry.vmidLease.masks) ||
            !entry.sdmaInvalidate.recordEmission(entry.ticket, channel, packet, dwords, masks))
            entry.invalidation.requireRecovery(entry.ticket);
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

bool blocksBacking(const void *backing) {
    using namespace Detail;
    if (backing && queuedUnwire(backing))
        return true;
    if (!backing || (!__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) &&
                     !__atomic_load_n(&activePreflights, __ATOMIC_ACQUIRE) &&
                     !__atomic_load_n(&queuedPtes, __ATOMIC_ACQUIRE)))
        return false;
    const auto *accelerator = *reinterpret_cast<const void *const *>(static_cast<const UInt8 *>(backing) + 0x28);
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *event = findEvent(accelerator);
    const bool blocked = (event && event->blocksBacking(backing)) || hasDeferredPte(accelerator, backing);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return blocked;
}

bool blocksContextMap(const void *context, const void *backing, UInt64 address, UInt64 size) {
    using namespace Detail;
    const RenoirVm::GpuVaRange range{address, size};
    if (!context || !backing || !range.fits(field<UInt64>(context, 0x80), field<UInt64>(context, 0x88)) ||
        blocksBacking(backing))
        return true;
    if (!__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&queuedPtes, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    bool blocked = false;
    for (auto *event = events; event && !blocked; event = event->next)
        blocked = event->retiringContextRange(context, range);
    for (const auto *record = pendingPtes; record && !blocked; record = record->nextPending)
        blocked = RenoirVm::ContextReservation{record->context, record->range, record->pages}.blocks(context, range);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return blocked;
}

bool blocksMapping(const void *mapping) {
    if (mapping && __atomic_load_n(&Detail::queuedPtes, __ATOMIC_ACQUIRE)) {
        using namespace Detail;
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto *record = *pteRecordLink(mapping);
        const bool pending = record && record->pending;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (pending)
            return true;
    }
    if (!mapping || (!__atomic_load_n(&Detail::activeRetirements, __ATOMIC_ACQUIRE) &&
                      !__atomic_load_n(&Detail::activePreflights, __ATOMIC_ACQUIRE) &&
                      !__atomic_load_n(&Detail::queuedUnwires, __ATOMIC_ACQUIRE)))
        return false;
    return blocksBacking(*reinterpret_cast<const void *const *>(static_cast<const UInt8 *>(mapping) + 0x18));
}

bool hasPendingRetirements(const void *accelerator) {
    using namespace Detail;
    if (!accelerator || !__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *event = findEvent(accelerator);
    const bool pending = event && event->hasRetirements();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return pending;
}

bool requestSettlement(const void *accelerator) {
    using namespace Detail;
    if (!ready())
        return false;
    const auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(accelerator);
    const bool available = event && !event->stopping;
    if (available)
        event->request();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
    return available;
}

bool reconcile(const LockedWorkloop &workloop, const RenoirVm::ReconciledReset *proofs, size_t count,
               uint64_t generation, bool shutdown) {
    using namespace Detail;
    if (!ready() || (!proofs && count) || !generation ||
        RenoirVm::hardwareResetEpoch.activeGeneration() != generation)
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(workloop.accelerator());
    if (event)
        event->retain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!event)
        return false;
    const bool completed = event->reconcile(workloop, proofs, count, generation, shutdown);
    const auto state = IOSimpleLockLockDisableInterrupt(eventsLock);
    const bool unlinked = completed && unlinkDetachedEvent(event);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, state);
    if (unlinked)
        event->release();
    event->release();
    return completed && RenoirVm::hardwareResetEpoch.activeGeneration() == generation;
}

bool reconcileMode2Retirements(const LockedWorkloop &workloop, uint64_t generation) {
    using namespace Detail;
    const auto *recovery = currentRecovery(workloop.accelerator());
    if (!recovery || &recovery->scope != &workloop || !recovery->resetEntered ||
        recovery->reset.generation != generation || !recovery->reset.ownsExclusiveEpoch())
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(workloop.accelerator());
    if (event)
        event->retain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!event)
        return false;
    const bool completed = event->reconcileMode2(workloop, generation);
    event->release();
    return completed;
}

RenoirVm::Ticket beginGartRelease(const void *accelerator, const void *mapping, uint64_t epoch) {
    using namespace Detail;
    RenoirVm::Ticket ticket{};
    if (!epoch || !__atomic_load_n(&activeRetirements, __ATOMIC_ACQUIRE))
        return ticket;

    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(accelerator);
    auto *entry = event ? event->findMapping(mapping, RenoirVm::Path::Gart, true) : nullptr;
    if (entry && entry->ticket.generation == epoch) {
        if (!entry->gartDispatched) {
            entry->gartDispatched = true;
            ticket = entry->ticket;
        } else {
            entry->invalidation.requireRecovery(entry->ticket);
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return ticket;
}

void endGartRelease(const void *accelerator, const void *mapping, RenoirVm::Ticket ticket,
                    RenoirVm::GpuVaRange flushed, bool acknowledged) {
    using namespace Detail;
    if (!ticket.request || !ready())
        return;

    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(accelerator);
    auto *entry = event ? event->findMapping(mapping, RenoirVm::Path::Gart, true) : nullptr;
    if (entry && entry->gartDispatched && entry->ticket == ticket) {
        if (acknowledged && entry->resources.ownsRange(flushed) &&
            RenoirVm::hardwareResetEpoch.available() == ticket.generation) {
            entry->invalidation.acknowledge({ticket, 0});
            entry->invalidation.acknowledge({ticket, 1});
        } else {
            entry->invalidation.requireRecovery(ticket);
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

MappingRetirement::~MappingRetirement() {
    if (blockStorage)
        IOFree(blockStorage, blockStorageBytes);
}

bool MappingRetirement::reserveBlocks(size_t count) {
    if (resources.canDeferBlocks(count))
        return true;
    if (!count || count > SIZE_MAX / sizeof(RenoirVm::DeferredBlock) || blockStorage)
        return false;
    const auto bytes = count * sizeof(RenoirVm::DeferredBlock);
    auto *storage = static_cast<RenoirVm::DeferredBlock *>(IOMallocZero(bytes));
    if (!storage)
        return false;
    if (!resources.reserveBlocks(storage, count)) {
        IOFree(storage, bytes);
        return false;
    }
    blockStorage = storage;
    blockStorageBytes = bytes;
    return true;
}

bool MappingRetirement::hold(RenoirVm::Operation operation) const {
    return operation == RenoirVm::Operation::Retire && resources.hasHold() && !settled;
}

bool MappingRetirement::settle(RenoirVm::Operation operation, RenoirVm::Outcome outcome) {
    if (!hold(operation) || outcome == RenoirVm::Outcome::Unchanged || !resources.settle(outcome))
        return false;
    settled = true;
    return true;
}

static bool armLocked(BackingRetirement &retirement, const void *acceleratorOwner, bool startWalk,
                      const ScopedWakeHold &wake) {
    using namespace Detail;
    const auto pending = retirement.pending;
    if (!ready() || !restartNotificationVerified || !__atomic_load_n(&recoverRetirements, __ATOMIC_ACQUIRE) ||
        pending.accelerator != acceleratorOwner || !pending.memory ||
        !retirement.count || !retirement.mappings || !retirement.releaseStorage)
        return false;

    if (retirement.standaloneMapping) {
        if (field<void *>(retirement.standaloneMapping, 0x18) != pending.memory ||
            field<void *>(retirement.standaloneMapping, 0x88) != pending.accelerator)
            return false;
    } else {
        const auto current = snapshot(pending.memory);
        if (current.accelerator != pending.accelerator || current.dmaCommand != pending.dmaCommand)
            return false;
    }
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    if (!epoch || !__atomic_load_n(&gartAddressRoutesReady, __ATOMIC_ACQUIRE))
        return false;
    for (size_t index = 0; index < retirement.count; ++index) {
        const auto &mappingRetirement = retirement.mappings[index];
        if (mappingRetirement.ticket.generation != epoch ||
            !mappingRetirement.invalidation.pending())
            return false;
    }
    size_t covered = 0;
    MappingRetirement *sdma = nullptr;
    for (int index = 0; index < field<int16_t>(pending.memory, 0x5a); ++index) {
        auto *map = mapping(pending.memory, index);
        if (!hasPtes(map) || (retirement.standaloneMapping && retirement.standaloneMapping != map))
            continue;
        size_t entry = 0;
        while (entry < retirement.count && !retirement.mappings[entry].resources.ownsMapping(map))
            ++entry;
        if (entry == retirement.count)
            return false;
        auto &mappingRetirement = retirement.mappings[entry];
        const auto start = field<UInt64>(map, 0x98);
        if (mappingRetirement.path == RenoirVm::Path::Gart) {
            auto *allocator = gartAllocator(pending, map);
            if (!allocator || !mappingRetirement.resources.ownsAddress(allocator, mappingRange(map, start)))
                return false;
        } else {
            const auto *active = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
            if (!startWalk || sdma || !active || !active->ownsSdmaInvalidate ||
                !retirementRecoveryReady())
                return false;
            const auto zone = field<UInt32>(map, 0x78);
            auto *task = field<void *>(map, 0x90);
            auto *context = mappingRetirement.resources.heldContext();
            const auto *mapTable = *static_cast<const mach_vm_address_t *const *>(map);
            const auto releaseTarget = __atomic_load_n(&gartReleaseTarget, __ATOMIC_ACQUIRE);
            if (!task || !context || zone >= TaskZones || !releaseTarget ||
                mapTable[0x178 / sizeof(*mapTable)] != releaseTarget ||
                field<void *>(map, 0x88) != pending.accelerator ||
                field<void *>(task, 0x10) != pending.accelerator || field<UInt8>(task, 0x268) != 1 ||
                field<void *>(task, 0x260) != context || field<mach_vm_address_t>(context, 0) != x5000ContextVtable ||
                mappingRetirement.sdmaAddress.task != task || mappingRetirement.sdmaAddress.zone != zone)
                return false;
            const auto unmapRange = mappingRange(map, start);
            const auto count = sdmaBlockReservation(context, unmapRange);
            if (!count || !mappingRetirement.resources.ownsAddress(field<void *>(task, 0x168 + zone * sizeof(void *)),
                                                                    sdmaRange(map, start)) ||
                !mappingRetirement.reserveBlocks(count))
                return false;
            mappingRetirement.sdmaAddress.unmapRange = unmapRange;
            mappingRetirement.reservation = {context, mappingRetirement.resources.heldRange(), unmapRange};
            sdma = &mappingRetirement;
        }
        ++covered;
    }
    if (covered != retirement.count)
        return false;

    auto *memory = static_cast<OSObject *>(pending.memory);
    auto *accelerator = static_cast<OSObject *>(pending.accelerator);
    memory->retain();
    accelerator->retain();
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(pending.accelerator);
    bool drained = !sdma;
    const bool draining = sdma && event && event->beginSdmaDrain(*sdma);
    if (draining) {
        event->retain();
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        const auto idle = __atomic_load_n(&checkSdmaIdle, __ATOMIC_ACQUIRE);
        drained = idle && RenoirSdmaHooks::maintenanceDrained(pending.accelerator, sdma->vmidLease.vmm, epoch) &&
            idle(pending.accelerator, wake);
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    }
    const bool inserted = drained && event && RenoirVm::hardwareResetEpoch.available() == epoch &&
        event->insert(retirement, startWalk);
    const bool wakeClients = draining && event->endSdmaDrain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (wakeClients)
        thread_wakeup(reinterpret_cast<event_t>(event));
    if (draining)
        event->release();
    if (!inserted) {
        accelerator->release();
        memory->release();
    }
    return inserted;
}

bool arm(BackingRetirement &retirement, const LockedWorkloop &workloop) {
    const ScopedWakeHold wake{Detail::field<void *>(workloop.accelerator(), 0x1a38)};
    return wake.ready() && armLocked(retirement, workloop.accelerator(), false, wake);
}

namespace Detail {

struct NativeAdmission : BackingRetirement {
    RenoirVm::BackingRetirement backing;
    RenoirVm::ContextRetirement context;
    size_t allocationSize = 0;
};

static uint64_t retirementRequest;

void retainObject(const void *object) { static_cast<const OSObject *>(object)->retain(); }
void releaseObject(const void *object) { static_cast<const OSObject *>(object)->release(); }

void freeNativeAdmission(BackingRetirement *record) {
    auto *admission = static_cast<NativeAdmission *>(record);
    for (size_t index = 0; index < admission->count; ++index) {
        auto &entry = admission->mappings[index];
        if (entry.resources.hasHold())
            entry.resources.settle(RenoirVm::Outcome::Unchanged);
        entry.~MappingRetirement();
    }
    const auto size = admission->allocationSize;
    admission->~NativeAdmission();
    IOFree(admission, size);
}

struct MappingAdmission {
    void *task = nullptr;
    void *allocator = nullptr;
    void *context = nullptr;
    UInt32 zone = 0;
    RenoirVm::GpuVaRange range{};
};

MappingAdmission describeMapping(Pending pending, void *map) {
    auto *task = field<void *>(map, 0x90);
    const auto start = field<UInt64>(map, 0x98);
    if (auto *allocator = gartAllocator(pending, map))
        return {task, allocator, nullptr, 0, mappingRange(map, start)};
    const auto zone = field<UInt32>(map, 0x78);
    if (!task || zone >= TaskZones || field<void *>(task, 0x10) != pending.accelerator ||
        field<UInt8>(task, 0x268) != 1 || !__atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE))
        return {};
    auto *context = field<void *>(task, 0x260);
    if (!context || field<mach_vm_address_t>(context, 0) != x5000ContextVtable ||
        !field<UInt32>(context, 0x118) || !field<UInt32>(context, 0x11c))
        return {};
    return {task, field<void *>(task, 0x168 + zone * sizeof(void *)), context, zone, sdmaRange(map, start)};
}

DeferredPte **pteRecordLink(const void *map) {
    const auto address = reinterpret_cast<uintptr_t>(map);
    auto **link = &pteRecords[((address >> 4) ^ (address >> 12)) % UnwireBuckets];
    while (*link && (*link)->map != map)
        link = &(*link)->next;
    return link;
}

bool hasDeferredPte(const void *accelerator, const void *backing) {
    for (const auto *record = pendingPtes; record; record = record->nextPending) {
        if (record->accelerator == accelerator && (!backing || record->backing == backing))
            return true;
    }
    return false;
}

bool trackedPte(const void *map) {
    const auto *accelerator = field<void *>(map, 0x88);
    const auto table = __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE);
    const auto mapTable = field<mach_vm_address_t>(map, 0);
    return accelerator && table && field<mach_vm_address_t>(accelerator, 0) == table &&
        (mapTable == baseMapVtable || mapTable == __atomic_load_n(&amdMapVtable, __ATOMIC_ACQUIRE));
}

bool reservePteRecord(void *map) {
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const bool reserved = *pteRecordLink(map) != nullptr;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!reserved) {
        auto *storage = IOMallocZero(sizeof(DeferredPte));
        if (!storage)
            return false;
        auto *record = new (storage) DeferredPte;
        record->map = map;
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **link = pteRecordLink(map);
        if (!*link) {
            *link = record;
            record = nullptr;
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (record)
            IOFree(record, sizeof(*record));
    }
    return true;
}

bool commitNativePte(void *map) {
    const ReplayMapMutation mutation;
    if (__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE) && trackedPte(map) &&
        (blocksMapping(map) || !reservePteRecord(map))) return false;
#ifdef RENOIR_SHARED_MAP
    return SharedMap::commit(map,originalCommitNativePte);
#else
    return originalCommitNativePte(map);
#endif
}

void freeNativeMap(void *map) {
    DeferredPte *record = nullptr;
    if (__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE)) {
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto **link = pteRecordLink(map);
        if (*link && (*link)->pending) {
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            return;
        }
        if (*link) {
            record = *link;
            *link = record->next;
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    }
    if (record)
        IOFree(record, sizeof(*record));
    originalFreeNativeMap(map);
}

void freeAmdMap(void *map) {
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *record = *pteRecordLink(map);
    const bool owned = record && (record->pending || record->releaseInProgress);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!owned)
        originalFreeAmdMap(map);
}

bool deferStandalonePte(void *map, bool freeAddress, TaskDeallocate deallocate,
                        const void *task, UInt64 address, bool final, bool nativeRelease) {
    if (!__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE) ||
        (!final && (!nativeWakeRequired() || !trackedPte(map))))
        return false;

    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *record = *pteRecordLink(map);
    if (!record || (!final && !record->pending && !hasPtes(map))) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return false;
    }
    if (!final && record->settlementThread == current_thread()) {
        const bool done = deallocate && record->vaDeallocated;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return done;
    }
    if (deallocate && (task != field<void *>(map, 0x90) || address != field<UInt64>(map, 0x98))) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return false;
    }
    record->freeAddress |= freeAddress;
    if (deallocate)
        record->deallocate = deallocate;
    if (record->pending) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return true;
    }

    record->pending = true;
    record->requiresInvalidate = hasPtes(map) && usesNativePteInvalidate(map);
    record->address = field<UInt64>(map, 0x98);
    record->backing = field<void *>(map, 0x18);
    record->accelerator = field<void *>(map, 0x88);
    record->task = field<void *>(map, 0x90);
    if (record->task && field<UInt8>(record->task, 0x268) == 1) {
        record->context = field<void *>(record->task, 0x260);
        if (record->context)
            record->vmm = field<void *>(record->context, 0x18);
    }
    record->nextPending = pendingPtes;
    pendingPtes = record;
    __atomic_fetch_add(&queuedPtes, 1, __ATOMIC_RELEASE);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

    retainObject(map);
    retainObject(record->accelerator);
    if (record->task)
        retainObject(record->task);
    if (record->backing)
        retainObject(record->backing);
    if (record->context)
        retainObject(record->context);
    const auto description = describeMapping({record->backing, record->accelerator, nullptr}, map);
    const auto pages = record->context && description.context == record->context ?
        mappingRange(map, record->address) : RenoirVm::GpuVaRange{};
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    record->pages = pages;
    record->range = description.range;
    record->allocator = description.allocator;
    record->captured = true;
    requestDeferredUnwire(record->accelerator);
    auto *event = findEvent(record->accelerator);
    const bool synchronous = nativeRelease && !record->context && event && !event->stopping &&
        !event->permanentStop && event->nativeLockThread == current_thread();
    if (synchronous)
        event->retain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (synchronous) {
        event->settleNativeGartRelease(map);
        event->release();
    }
    return true;
}

bool deferStandaloneBacking(void *memory, Operation operation, bool includeLivePtes) {
    if (!__atomic_load_n(&standalonePteRoutesReady, __ATOMIC_ACQUIRE) || !nativeWakeRequired())
        return false;
    if (includeLivePtes) {
        for (int index = 0; index < field<int16_t>(memory, 0x5a); ++index) {
            auto *map = mapping(memory, index);
            if (hasPtes(map))
                deferStandalonePte(map, false);
        }
    }
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *record = pendingPtes;
    while (record && record->backing != memory)
        record = record->nextPending;
    if (record)
        record->unwire = operation;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return record != nullptr;
}

void finishDeferredPtes(const LockedWorkloop &scope, const ScopedWakeHold &wake, const void *onlyMap) {
    if (!__atomic_load_n(&queuedPtes, __ATOMIC_ACQUIRE))
        return;
    const auto pass = __atomic_add_fetch(&unwirePass, 1, __ATOMIC_RELAXED);
    for (;;) {
        auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        auto *event = findEvent(scope.accelerator());
        auto *record = pendingPtes;
        while (record && ((onlyMap && record->map != onlyMap) || !record->captured ||
               record->releaseInProgress || record->accelerator != scope.accelerator() ||
               record->lastAttempt == pass || (event && event->blocksBacking(record->backing))))
            record = record->nextPending;
        if (!event || event->stopping || event->machine != field<void *>(scope.accelerator(), 0x380) || !record) {
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            return;
        }
        record->lastAttempt = pass;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

        const auto epoch = RenoirVm::hardwareResetEpoch.available();
        if (!epoch || !wake.ready())
            return;
        const Pending pending{record->backing, record->accelerator, nullptr};
        auto *map = record->map;
        if (field<void *>(map, 0x18) != pending.memory || field<void *>(map, 0x88) != pending.accelerator ||
            field<void *>(map, 0x90) != record->task || field<UInt64>(map, 0x98) != record->address)
            continue;
        const ReplayMapMutation mutation;
        if (hasPtes(map) && !record->requiresInvalidate) {
            if (usesNativePteInvalidate(map))
                continue;
            auto &prepared = field<UInt32>(pending.memory, 0x10);
            ++prepared;
            releasePte(map);
            --prepared;
        }
        if (record->requiresInvalidate && !record->issued) {
            const auto *active = __atomic_load_n(&owner, __ATOMIC_ACQUIRE);
            const auto description = describeMapping(pending, map);
            if (!active || !hasPtes(map) || !record->allocator || description.allocator != record->allocator ||
                description.context != record->context || !(description.range == record->range) ||
                !prepareNativeRecord(pending, wake, map))
                continue;
            record->issued = true;
            walkRetirementPtes(pending, *active, map);
            continue;
        }
        if (hasPtes(map) || RenoirVm::hardwareResetEpoch.available() != epoch ||
            (record->requiresInvalidate && (record->certifiedEpoch != epoch || record->certifiedMachine != event->machine)))
            continue;

        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        record->settlementThread = current_thread();
        for (;;) {
            const bool freeAddress = record->freeAddress && (field<UInt8>(map, 0x10) & 1);
            const auto deallocate = record->vaDeallocated ? nullptr : record->deallocate;
            if (!freeAddress && !deallocate)
                break;
            IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
            if (freeAddress)
                originalFreeReplayAddress(map);
            else
                deallocate(record->task, map, record->address);
            irq = IOSimpleLockLockDisableInterrupt(eventsLock);
            record->vaDeallocated = true;
        }
        auto **link = &pendingPtes;
        while (*link != record)
            link = &(*link)->nextPending;
        *link = record->nextPending;
        auto unwire = record->unwire;
        auto releaseContext = record->releaseContext;
        auto closeContext = record->closeContext;
        for (auto *other = pendingPtes; other; other = other->nextPending) {
            if (unwire && other->backing == record->backing) {
                other->unwire = unwire;
                unwire = nullptr;
            }
            if (record->context && other->context == record->context && other->vmm == record->vmm) {
                if (releaseContext)
                    other->releaseContext = releaseContext;
                if (closeContext)
                    other->closeContext = closeContext;
                releaseContext = closeContext = nullptr;
            }
        }
        const auto completed = *record;
        *record = {};
        record->map = completed.map;
        record->next = completed.next;
        __atomic_fetch_sub(&queuedPtes, 1, __ATOMIC_RELEASE);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

        const bool sysMemory = field<mach_vm_address_t>(pending.memory, 0) == sysMemoryVtable;
        if (sysMemory && (field<UInt8>(pending.memory, 0xc) & 2) &&
            !field<UInt32>(pending.memory, 0x14) && !getNativePrepareCount(pending.memory))
            Detail::unwire(pending.memory);
        else if (!sysMemory && unwire)
            unwire(pending.memory);
        if (closeContext)
            releaseContextOperation(completed.vmm, completed.context, closeContext, true);
        else if (releaseContext)
            releaseContextOperation(completed.vmm, completed.context, releaseContext, false);
        if (completed.context)
            releaseObject(completed.context);
        releaseObject(map);
        if (completed.finalRelease)
            originalTaggedRelease(map, completed.releaseTag, completed.releaseThreshold);
        if (completed.task)
            releaseObject(completed.task);
        releaseObject(pending.memory);
        releaseObject(pending.accelerator);
    }
}

bool prepareNativeRecord(Pending pending, const ScopedWakeHold &wake, void *standalone) {
    const auto nativeCount = field<int16_t>(pending.memory, 0x5a);
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    if (nativeCount <= 0 || !epoch ||
        !__atomic_load_n(&gartAddressRoutesReady, __ATOMIC_ACQUIRE))
        return false;

    size_t count = 0;
    bool hasSdma = false;
    for (int index = 0; index < nativeCount; ++index) {
        auto *map = mapping(pending.memory, index);
        if (!hasPtes(map) || (standalone && standalone != map))
            continue;
        const auto description = describeMapping(pending, map);
        if (!description.allocator || (description.context && hasSdma))
            return false;
        hasSdma |= description.context != nullptr;
        ++count;
    }
    if (!count)
        return false;
    const auto readiness = wake.retirementReadiness();
    if (readiness != RenoirWake::Result::Ready)
        return false;

    static_assert(sizeof(NativeAdmission) % alignof(MappingRetirement) == 0);
    const auto size = sizeof(NativeAdmission) + count * sizeof(MappingRetirement);
    void *storage = IOMallocZero(size);
    if (!storage)
        return false;
    auto *record = new (storage) NativeAdmission;
    record->pending = pending;
    record->standaloneMapping = standalone;
    record->allocationSize = size;
    record->mappings = reinterpret_cast<MappingRetirement *>(record + 1);
    record->releaseStorage = freeNativeAdmission;

    // The native GART aperture is shared by the four consumer classes.
    constexpr RenoirVm::TranslationScope translationScope{0b11, 0b1111};
    for (int index = 0; index < nativeCount; ++index) {
        auto *map = mapping(pending.memory, index);
        if (!hasPtes(map) || (standalone && standalone != map))
            continue;
        const auto description = describeMapping(pending, map);
        auto *entry = new (&record->mappings[record->count++]) MappingRetirement;
        entry->nativeMapping = map;
        entry->ticket = {epoch, __atomic_add_fetch(&retirementRequest, 1, __ATOMIC_RELAXED)};
        auto *contextOwner = description.context ? &record->context : nullptr;
        entry->path = description.context ? RenoirVm::Path::Sdma : RenoirVm::Path::Gart;
        if (description.context)
            entry->sdmaAddress = {description.task, description.zone, {}};
        if (!entry->resources.retain(map, description.task, description.allocator, description.range,
                                     pending.memory, record->backing, description.context, contextOwner,
                                     retainObject, releaseObject, nullptr, 0) ||
            !entry->invalidation.begin(RenoirVm::Operation::Retire, entry->path, entry->ticket) ||
            !entry->invalidation.start(entry->ticket, translationScope, readiness)) {
            freeNativeAdmission(record);
            return false;
        }
    }
    if (!armLocked(*record, pending.accelerator, true, wake)) {
        freeNativeAdmission(record);
        return false;
    }
    return true;
}

Admission prepareRetirement(Pending pending, const ScopedWakeHold &wake) {
    if (!__atomic_load_n(&wakeControl, __ATOMIC_ACQUIRE) || !retirementRecoveryReady())
        return Admission::Native;
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(pending.accelerator);
    if (!event || event->nativeLockThread != current_thread() || event->stopping) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return Admission::Native;
    }
    if (event->preparing) {
        const auto decision = event->preparing == pending.memory ? Admission::Reentrant : Admission::Native;
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return decision;
    }
    event->retain();
    event->preparing = pending.memory;
    __atomic_fetch_add(&activePreflights, 1, __ATOMIC_RELEASE);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);

    const bool prepared = prepareNativeRecord(pending, wake);

    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    event->preparing = nullptr;
    __atomic_fetch_sub(&activePreflights, 1, __ATOMIC_RELEASE);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    event->release();
    return prepared ? Admission::Owned : Admission::Native;
}

} // namespace Detail

void setWakeControl(const WakeControl &control) {
    __atomic_store_n(&Detail::wakeControl, &control, __ATOMIC_RELEASE);
}

bool nativeWakeRequired() {
    const auto *control = __atomic_load_n(&Detail::wakeControl, __ATOMIC_ACQUIRE);
    return control && control->required();
}

#include "DirectParent.inc"
#include "ScopedWakeHold.inc"

void setSdmaRegisterReader(ReadSdmaRegisters read) {
    __atomic_store_n(&Detail::readSdmaRegisters, read, __ATOMIC_RELEASE);
}

void setSdmaIdleCheck(CheckSdmaIdle check) {
    __atomic_store_n(&Detail::checkSdmaIdle, check, __ATOMIC_RELEASE);
}

void setRetirementRecovery(RecoverRetirements recover, RecoveryBindingsReady ready, CanEnterRecovery canEnter) {
    if (recover && ready && canEnter) {
        RecoverRetirements empty = nullptr;
        __atomic_store_n(&Detail::recoveryBindingsReady, ready, __ATOMIC_RELEASE);
        __atomic_store_n(&Detail::canEnterRecovery, canEnter, __ATOMIC_RELEASE);
        __atomic_compare_exchange_n(&Detail::recoverRetirements, &empty, recover, false,
                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    }
}

const RenoirVm::ScopedReset *nativeReplayRecovery(const void *accelerator) {
    const auto *recovery = Detail::currentRecovery(accelerator);
    return recovery ? &recovery->reset : nullptr;
}

NativeResetResult recoverAtNativeReset(const void *accelerator, const RenoirVm::ScopedReset &reset, NativeChannelReset channels) {
    auto *recovery = Detail::currentRecovery(accelerator);
    if (!channels.complete || !recovery || &recovery->reset != &reset || recovery->resetEntered ||
        !reset.ownsExclusiveEpoch())
        return NativeResetResult::Rejected;
    struct Handoff {
        Detail::NativeRecovery &recovery;
        NativeChannelReset channels;
    } handoff{*recovery, channels};
    const auto complete = [](void *argument) {
        auto &handoff = *static_cast<Handoff *>(argument);
        auto &recovery = handoff.recovery;
        return recovery.reset.ownsExclusiveEpoch() && !hasPendingRetirements(recovery.scope.accelerator()) &&
            !Detail::savedReplayBlocker(recovery.scope, &recovery.lease, false) && handoff.channels.complete(handoff.channels.owner);
    };
    recovery->resetEntered = true;
    const auto result = recovery->recover(recovery->scope, reset, {&handoff, complete});
    // Mode 2 seals at the first possible hardware mutation. A refusal
    // before that point must release the lease and return the native pause.
    if (result == NativeResetResult::Rejected && reset.ownsExclusiveEpoch()) {
        recovery->resetEntered = false;
        return result;
    }
    recovery->reconciled = result == NativeResetResult::Reconciled && reset.ownsExclusiveEpoch();
    return recovery->reconciled ? NativeResetResult::Reconciled : NativeResetResult::Failed;
}

bool publishNativeReplay(const void *accelerator, const RenoirVm::ScopedReset &reset) {
    auto *recovery = Detail::currentRecovery(accelerator);
    if (!recovery || &recovery->reset != &reset || !recovery->reconciled || !reset.ownsExclusiveEpoch())
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(Detail::eventsLock);
    recovery->lease.replayStarted = true;
    IOSimpleLockUnlockEnableInterrupt(Detail::eventsLock, irq);
    return true;
}

void beginReplayEnqueue(const void *hardware, UInt64 queue, const void *info) {
    using namespace Detail;
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *lease = replayLeaseForHardware(hardware)) {
        auto *command = findReplayCommand(*lease, info);
        if (lease->replayStarted && !lease->replayClosed && command &&
            command->schedulerQueue == queue && command->phase == ReplayCommand::Saved)
            command->phase = ReplayCommand::Enqueuing;
        else
            lease->failed = true;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void endReplayEnqueue(const void *hardware, bool accepted) {
    using namespace Detail;
    if (accepted || !__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *lease = replayLeaseForHardware(hardware))
        lease->failed = true;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

bool allowReplayDispatch(const void *channel, const void *info) {
    using namespace Detail;
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *lease = replayLeaseForHardware(field<const void *>(channel, 0x20));
    const auto *command = lease && lease->replayStarted ? findReplayCommand(*lease, info) : nullptr;
    const bool allowed = command && command->hardwareChannel == channel && command->phase == ReplayCommand::Enqueuing;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return allowed;
}

ReplayHardwareSubmit beginReplayHardwareSubmit(const void *channel, const void *info, bool direct) {
    using namespace Detail;
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return ReplayHardwareSubmit::Native;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *lease = replayLeaseForHardware(field<const void *>(channel, 0x20));
    auto *command = lease && lease->replayStarted ? findReplayCommand(*lease, info) : nullptr;
    const bool owned = command && command->hardwareChannel == channel &&
        command->phase == (direct ? ReplayCommand::Saved : ReplayCommand::Enqueuing);
    const bool bound = owned && (command->userQueue ?
        command->ring == field<const void *>(info, 8) && field<UInt8>(command->ring, 0x118) == 1 :
        command->ring == field<const void *>(channel, 0x30));
    if (bound) {
        command->tailBefore = field<UInt64>(command->ring, 0x58);
        command->phase = ReplayCommand::Dispatching;
    } else if (lease && lease->replayStarted && (direct || (field<UInt32>(info, 0) & 0x20))) {
        lease->failed = true;
    }
    const bool reject = !bound && computeReplayChannel(channel) &&
        RenoirVm::hardwareResetEpoch.blocksRecoveryPublication();
    if (reject && lease)
        lease->failed = true;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (bound)
        return ReplayHardwareSubmit::Owned;
    return reject ? ReplayHardwareSubmit::Rejected : ReplayHardwareSubmit::Native;
}

void endReplayHardwareSubmit(const void *channel, const void *info, UInt32 result) {
    using namespace Detail;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (auto *lease = replayLeaseForHardware(field<const void *>(channel, 0x20))) {
        auto *command = findReplayCommand(*lease, info);
        const bool dispatching = command && command->phase == ReplayCommand::Dispatching && result == command->stamp;
        const auto tail = dispatching ? field<UInt64>(command->ring, 0x58) : 0;
        bool published = dispatching && tail != command->tailBefore;
        if (published && command->userQueue) {
            auto &queue = *command->userQueue;
            const auto *write = field<const volatile UInt64 *>(queue.queue, 0x108);
            const auto previous = queue.replayPublished ? queue.replayTail : queue.writePosition;
            published = field<const void *>(info, 8) == queue.queue && write &&
                command->tailBefore == previous && tail - previous == field<UInt32>(channel, 0xd8) &&
                tail - queue.writePosition <= queue.reservedWords &&
                __atomic_load_n(write, __ATOMIC_ACQUIRE) == tail;
            if (published) {
                queue.replayTail = tail;
                queue.replayStamp = result;
                queue.replayPublished = true;
            }
        } else if (published) {
            published = command->ring == field<const void *>(channel, 0x30);
        }
        if (published) {
            command->phase = ReplayCommand::Submitted;
            if (trial.phase == TrialPhase::Running && trial.accelerator == lease->accelerator) {
                ++trial.submitted;
                if (channel == trial.hardwareChannel && command->channelId == trial.channelId &&
                    command->stamp == trial.stamp && !(field<UInt32>(info, 0) & 2))
                    trial.executed = true;
            }
        } else {
            lease->failed = true;
        }
        if (auto *event = findEvent(lease->accelerator))
            event->request();
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void notifyReplayHardwareProgress(const void *channel) {
    using namespace Detail;
    if (!__atomic_load_n(&replayLeaseCount, __ATOMIC_ACQUIRE))
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (const auto *lease = replayLeaseForHardware(field<const void *>(channel, 0x20))) {
        if (auto *event = findEvent(lease->accelerator))
            event->request();
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void bindReplayCompletion(CheckReplayIdle check, mach_vm_address_t ringHead) {
    __atomic_store_n(&Detail::replayRingHead, ringHead, __ATOMIC_RELEASE);
    __atomic_store_n(&Detail::checkReplayIdle, check, __ATOMIC_RELEASE);
}

const char *retirementRecoveryBlocker() {
    using namespace Detail;
    const auto checkBindings = __atomic_load_n(&recoveryBindingsReady, __ATOMIC_ACQUIRE);
    if (!ready())
        return __atomic_load_n(&routeBlocker, __ATOMIC_ACQUIRE);
    if (!restartNotificationVerified)
        return "restart_notification";
    if (!RenoirSdmaHooks::exclusiveDispatchReady())
        return RenoirSdmaHooks::exclusiveDispatchBlocker();
    if (!checkBindings || !checkBindings())
        return "native_bindings";
    if (!__atomic_load_n(&replayTeardownRoutesReady, __ATOMIC_ACQUIRE))
        return "replay_teardown";
    if (!__atomic_load_n(&checkReplayIdle, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&replayRingHead, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&recoverRetirements, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&replayBuffersEntry, __ATOMIC_ACQUIRE))
        return "replay_completion";
    if (!findReplayMap || !replayTestEvent || !replayTestEventUnlocked || !replayTaskVtable)
        return "replay_task";
    if (!replayChannels[ReplayPm4].table)
        return "replay_pm4";
    if (!replayChannels[ReplaySdma].table)
        return "replay_sdma";
    if (!replayChannels[ReplayCompute].table || !__atomic_load_n(&computeReplayBound, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&computeMapListsBound, __ATOMIC_ACQUIRE))
        return "replay_compute";
    if (!__atomic_load_n(&verifyRecoveredGart, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&gartAddressRoutesReady, __ATOMIC_ACQUIRE))
        return "gart_resources";
    if (!__atomic_load_n(&readSdmaRegisters, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&checkSdmaIdle, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&sdmaPacketRoutesReady, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&sdmaResourcesReady, __ATOMIC_ACQUIRE))
        return "sdma_resources";
    if (!__atomic_load_n(&clientAdmissionReady, __ATOMIC_ACQUIRE))
        return "client_admission";
    if (!__atomic_load_n(&directAdmissionReady, __ATOMIC_ACQUIRE))
        return "direct_admission";
    return nullptr;
}

bool retirementRecoveryReady() {
    return retirementRecoveryBlocker() == nullptr;
}

void setComputeQueueInspection(InspectComputeQueue inspect) {
    __atomic_store_n(&Detail::inspectNativeComputeQueue, inspect, __ATOMIC_RELEASE);
}

void setReplayUserQueueCapture(CaptureReplayUserQueues capture) {
    __atomic_store_n(&Detail::captureReplayUserQueues, capture, __ATOMIC_RELEASE);
}

bool matchReplayUserQueue(const void *accelerator, const void *queue, const void *context,
                          const UserQueueResources &resources, UInt64 writePosition) {
    const auto *recovery = Detail::currentRecovery(accelerator);
    if (!recovery || !recovery->reset.ownsExclusiveEpoch())
        return false;
    const auto irq = IOSimpleLockLockDisableInterrupt(Detail::eventsLock);
    const bool retiring = recovery->lease.deferred;
    IOSimpleLockUnlockEnableInterrupt(Detail::eventsLock, irq);
    if (retiring)
        return false;
    for (const auto *held = recovery->lease.userQueues; held; held = held->next) {
        if (held->queue == queue)
            return held->context == context && held->writePosition == writePosition &&
                held->resources.ring == resources.ring && held->resources.writeback == resources.writeback &&
                held->resources.shared == resources.shared;
    }
    return false;
}

const char *userQueueMappingBlocker(const void *accelerator, const void *hardware, const void *context,
                                    const UserQueueResources &resources) {
    using namespace Detail;
    if (!accelerator || field<mach_vm_address_t>(accelerator, 0) !=
            __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE) ||
        field<const void *>(accelerator, 0x1a38) != hardware ||
        !context || field<mach_vm_address_t>(context, 0) != x5000ContextVtable ||
        field<const void *>(context, 0x10) != hardware)
        return "vm_context";
    const auto *vmm = field<const void *>(context, 0x18);
    auto *task = field<void *>(context, 0x28);
    if (!vmm || field<mach_vm_address_t>(vmm, 0) != x5000VmmVtable || field<const void *>(vmm, 0x10) != hardware ||
        !task || field<mach_vm_address_t>(task, 0) != replayTaskVtable ||
        field<const void *>(task, 0x10) != accelerator || field<const void *>(task, 0x260) != context)
        return "vm_owner";

    const auto &ring = resources.ring;
    const auto &writeback = resources.writeback;
    const auto &shared = resources.shared;
    RenoirVm::GpuVaRange owned{};
    ReplayMappingOwner mappingOwner{};
    if (!ring.object || findOwnedReplayMapping(accelerator, task, ring.range, owned) != ring.object)
        return "ring_mapping";
    if (!readReplayMappingOwner(accelerator, task, context, ring.object, owned, mappingOwner))
        return "ring_backing";
    if (!writeback.object || findOwnedReplayMapping(accelerator, task, writeback.range, owned) != writeback.object)
        return "writeback_mapping";
    if (!readReplayMappingOwner(accelerator, task, context, writeback.object, owned, mappingOwner))
        return "writeback_backing";
    if (shared.object || shared.range.start || shared.range.size) {
        if (!shared.object || findOwnedReplayMapping(accelerator, task, shared.range, owned) != shared.object)
            return "shared_mapping";
        if (!readReplayMappingOwner(accelerator, task, context, shared.object, owned, mappingOwner))
            return "shared_backing";
    }
    return nullptr;
}

void setReplayBuffersEntry(mach_vm_address_t entry) {
    __atomic_store_n(&Detail::replayBuffersEntry, entry, __ATOMIC_RELEASE);
}

void noteNativeReplayRejection(const void *accelerator, const char *reason) {
    using namespace Detail;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (trial.phase == TrialPhase::Running && trial.accelerator == accelerator)
        __atomic_store_n(&trialBlocker, reason, __ATOMIC_RELEASE);
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

void setTrialReplayEntry(mach_vm_address_t entry) {
    __atomic_store_n(&Detail::trialReplayEntry, reinterpret_cast<Detail::Operation>(entry), __ATOMIC_RELEASE);
}

// Requires eventsLock. Runtime arming separately checks active work.
const RetirementEvent *recoveryTrialCandidate() {
    using namespace Detail;
    const auto table = __atomic_load_n(&x5000AcceleratorVtable, __ATOMIC_ACQUIRE);
    const RetirementEvent *candidate = nullptr;
    for (const auto *event = events; event; event = event->next) {
        if (!event->machine || event->stopping || !table ||
            field<mach_vm_address_t>(static_cast<const void *>(event->accelerator), 0) != table)
            continue;
        if (candidate)
            return nullptr;
        candidate = event;
    }
    return candidate;
}

IOReturn armRecoveryTrial() {
    using namespace Detail;
    if (!retirementRecoveryReady() || !fifoTraceLock ||
        !__atomic_load_n(&trialReplayEntry, __ATOMIC_ACQUIRE))
        return kIOReturnNotReady;
    IOLockLock(fifoTraceLock);
    UInt64 deadline = 0;
    clock_interval_to_deadline(1, NSEC_PER_SEC, &deadline);
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto phase = trial.phase;
    IOReturn status = kIOReturnNotReady;
    if (phase == TrialPhase::Armed || phase == TrialPhase::Held || phase == TrialPhase::Running) {
        status = kIOReturnBusy;
    } else if (!replayLeases && RenoirVm::hardwareResetEpoch.available()) {
        const auto *candidate = recoveryTrialCandidate();
        if (candidate && candidate->canInspectSavedReplay()) {
            trial = {};
            fifoTraceLength = 0;
            fifoTrace[0] = '\0';
            fifoTraceTruncated = false;
            fifoTraceSampled[0] = fifoTraceSampled[1] = false;
            __builtin_memset(descriptorTrialChecks, 0, sizeof(descriptorTrialChecks));
            __atomic_store_n(&trialBlocker, static_cast<const char *>(nullptr), __ATOMIC_RELEASE);
            trial.accelerator = candidate->accelerator;
            trial.deadline = deadline;
            trial.phase = TrialPhase::Armed;
            status = kIOReturnSuccess;
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    IOLockUnlock(fifoTraceLock);
    return status;
}

UInt64 schedulerObservationLifetime() {
    return __atomic_load_n(&Detail::schedulerCompletionLifetime, __ATOMIC_ACQUIRE);
}

void invalidateSchedulerObservations() {
    __atomic_add_fetch(&Detail::schedulerCompletionLifetime, 1, __ATOMIC_ACQ_REL);
}

void observeSchedulerCompletions(const SchedulerCompletion *records, size_t count, UInt32 hardwareStamp,
                                 UInt64 generation, UInt64 lifetime, RenoirAdmission::BindingWitness source) {
    using namespace Detail;
    if (!__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE) || !generation)
        return;
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (source.valid() && RenoirVm::hardwareResetEpoch.available() == generation && schedulerObservationLifetime() == lifetime) {
        for (size_t i = 0; i < count; ++i) {
            const auto &record = records[i];
            if (record.channel >= arrsize(schedulerCompletions) || !record.logicalBacking)
                continue;
            auto &range = schedulerCompletions[record.channel];
            if (range.generation != generation || range.backing != record.logicalBacking || range.lifetime != lifetime ||
                !range.source.same(source)) {
                range = {record.logicalBacking, generation, record.logicalStamp, record.logicalStamp, hardwareStamp, lifetime, {}, source};
                range.history.record(record.logicalStamp);
                continue;
            }
            range.history.record(record.logicalStamp);
            const auto delta = static_cast<int32_t>(record.logicalStamp - range.last);
            if (delta <= 0)
                continue;
            if (delta != 1)
                range.first = record.logicalStamp;
            range.last = record.logicalStamp;
            range.hardwareStamp = hardwareStamp;
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
}

OSString *fifoTraceSnapshot() {
    using namespace Detail;
    if (!__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE) || !fifoTraceLock)
        return OSString::withCString("unavailable");
    IOLockLock(fifoTraceLock);
    auto *snapshot = OSString::withCString(fifoTrace);
    IOLockUnlock(fifoTraceLock);
    return snapshot;
}

RecoveryTrialReport recoveryTrialReport() {
    using namespace Detail;
    if (!eventsLock || !__atomic_load_n(&routesReady, __ATOMIC_ACQUIRE))
        return {};
    const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    if (trial.phase == TrialPhase::Armed && mach_absolute_time() >= trial.deadline) {
        __atomic_store_n(&trialBlocker, static_cast<const char *>("no_eligible_submission"), __ATOMIC_RELEASE);
        trial.phase = TrialPhase::Rejected;
    }
    if (trial.phase == TrialPhase::Running) {
        const auto *lease = replayLeaseForHardware(field<const void *>(trial.accelerator, 0x1a38));
        if (lease && (lease->failed || (lease->replayClosed && mach_absolute_time() >= lease->pollDeadline))) {
            __atomic_store_n(&trialBlocker, lease->failed ? "replay_hardware_evidence" : "replay_completion_timeout",
                             __ATOMIC_RELEASE);
            trial.phase = TrialPhase::Failed;
        }
    }
    const RecoveryTrialReport report{static_cast<unsigned>(trial.phase), trial.submitted, trial.retiredMappings,
                                     __atomic_load_n(&trialBlocker, __ATOMIC_ACQUIRE),
                                     recoveryTrialCandidate() != nullptr,
                                     __atomic_load_n(&eventAttachStatus, __ATOMIC_ACQUIRE),
                                     {descriptorTrialChecks[ReplayPm4], descriptorTrialChecks[ReplaySdma],
                                      descriptorTrialChecks[ReplayCompute]}};
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    return report;
}

void setSdmaPacketRoutesReady() {
    __atomic_store_n(&Detail::sdmaPacketRoutesReady, true, __ATOMIC_RELEASE);
}

void setGartReleaseTarget(mach_vm_address_t target) {
    __atomic_store_n(&Detail::gartReleaseTarget, target, __ATOMIC_RELEASE);
}

void setRecoveredGartVerifier(VerifyRecoveredGart verify) {
    __atomic_store_n(&Detail::verifyRecoveredGart, verify, __ATOMIC_RELEASE);
}

// Only the native accelerator workloop may finish an owned transfer, with
// native serialization and current-epoch completion evidence already held.
// Leave the transfer visible while calling the original, so a reentrant
// unwire cannot return the same DMA command twice.
bool finish(Pending &pending, const LockedWorkloop &workloop) {
    using namespace Detail;
    if (!pending.memory || pending.finishing || pending.finished || pending.accelerator != workloop.accelerator())
        return false;
    const auto current = snapshot(pending.memory);
    if (current.accelerator != pending.accelerator || current.dmaCommand != pending.dmaCommand)
        return false;
    for (int index = 0; index < field<int16_t>(pending.memory, 0x5a); ++index) {
        if (hasPtes(mapping(pending.memory, index)))
            return false;
    }
    pending.finishing = true;
    originalUnwire(pending.memory);
    pending.finishing = false;
    pending.finished = true;
    return true;
}

// The callbacks and their records remain alive until every routed call has
// left the owner. Register only after all participating routes are installed.
bool bind(const Owner &owner) {
    if (!ready() || !owner.begin || !owner.endPteRelease || !owner.beforeNativeRestart || !owner.settleReady)
        return false;
    const Owner *expected = nullptr;
    return __atomic_compare_exchange_n(&Detail::owner, &expected, &owner, false,
                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

bool ready() {
    return __atomic_load_n(&Detail::routesReady, __ATOMIC_ACQUIRE);
}

// Keep these route tables off the main IOAccelerator routing frame.
[[gnu::noinline]] static void installStandaloneLifetimeRoutes(KernelPatcher &patcher, size_t id,
        mach_vm_address_t base, size_t size, mach_vm_address_t taggedRelease) {
    using namespace RenoirSdmaHooks::Detail;
    constexpr size_t VtableStart = 2 * sizeof(mach_vm_address_t);
    constexpr char CommitNativePte[] = "__ZN16IOAccelMemoryMap10commit_pteEv";
    constexpr char FreeNativeMap[] = "__ZN16IOAccelMemoryMap4freeEv";
    constexpr char NativeMapTable[] = "__ZTV16IOAccelMemoryMap";
    constexpr UInt8 CommitNativePteEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x8b, 0x47, 0x10,
    };
    constexpr UInt8 FreeNativeMapEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0x7f, 0x18,
    };
    const auto nativeMapTable = sym(patcher, id, base, size, NativeMapTable);
    const auto freeMap = sym(patcher, id, base, size, FreeNativeMap);
    if (__atomic_load_n(&Detail::replayTeardownRoutesReady, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::unwireLifetimeRoutesReady, __ATOMIC_ACQUIRE) &&
        matches(sym(patcher, id, base, size, CommitNativePte), base, size, CommitNativePteEntry) &&
        matches(freeMap, base, size, FreeNativeMapEntry) &&
        inImage(nativeMapTable, base, size, VtableStart + 0x90 + sizeof(mach_vm_address_t)) &&
        Detail::field<mach_vm_address_t>(reinterpret_cast<void *>(nativeMapTable), VtableStart + 0x58) == taggedRelease &&
        Detail::field<mach_vm_address_t>(reinterpret_cast<void *>(nativeMapTable), VtableStart + 0x90) == freeMap) {
        KernelPatcher::RouteRequest mapRoutes[] = {
            {CommitNativePte, Detail::commitNativePte, Detail::originalCommitNativePte},
            {FreeNativeMap, Detail::freeNativeMap, Detail::originalFreeNativeMap},
        };
        if (patcher.routeMultipleShort(id, mapRoutes, arrsize(mapRoutes), base, size)) {
            Detail::baseMapVtable = nativeMapTable + VtableStart;
            Detail::nativeMapFreeAddress = freeMap;
            Detail::nativeTaggedReleaseAddress = taggedRelease;
            __atomic_store_n(&Detail::standalonePteRoutesReady, true, __ATOMIC_RELEASE);
        }
        patcher.clearError();
    }
    constexpr char DeviceClose[] = "__ZN22IOGraphicsAccelerator224deviceTerminatedUnlockedEv";
    constexpr char DisplayClose[] = "__ZN22IOGraphicsAccelerator223display_pipe_terminatedEv";
    constexpr UInt8 DeviceCloseEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb,
                                            0x48, 0x81, 0xc7, 0xc8, 0x0d, 0x00, 0x00};
    constexpr UInt8 DisplayCloseEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x83, 0xbf, 0xcc, 0x0d, 0x00, 0x00, 0x00};
    constexpr UInt8 DeviceProviderClose[] = {0x48, 0x8b, 0x78, 0x30, 0x48, 0x8b, 0x07, 0x31, 0xf6,
                                                0x31, 0xd2, 0x31, 0xc9, 0xff, 0x90, 0xd8, 0x01, 0x00, 0x00};
    constexpr UInt8 DisplayProviderClose[] = {0x48, 0x8b, 0xbf, 0xe0, 0x09, 0x00, 0x00, 0x48, 0x8b, 0x07,
                                                 0x48, 0x8b, 0x80, 0xd8, 0x01, 0x00, 0x00,
                                                 0x31, 0xf6, 0x31, 0xd2, 0x31, 0xc9, 0x5d, 0xff, 0xe0};
    const auto deviceClose = sym(patcher, id, base, size, DeviceClose);
    const auto displayClose = sym(patcher, id, base, size, DisplayClose);
    if (matches(deviceClose, base, size, DeviceCloseEntry) &&
        matches(deviceClose + 0x45, base, size, DeviceProviderClose) &&
        matches(displayClose, base, size, DisplayCloseEntry) &&
        matches(displayClose + 0x22, base, size, DisplayProviderClose)) {
        KernelPatcher::RouteRequest closeRoutes[] = {
            {DeviceClose, Detail::deviceClose, Detail::originalDeviceClose},
            {DisplayClose, Detail::displayClose, Detail::originalDisplayClose},
        };
        patcher.routeMultipleShort(id, closeRoutes, arrsize(closeRoutes), base, size);
        patcher.clearError();
    }
}

bool route(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
#ifdef RENOIR_SHARED_MAP
    SharedMap::install(patcher,id,base,size);
#endif
    using namespace RenoirSdmaHooks::Detail;
    constexpr char Unwire[] = "__ZN16IOAccelSysMemory6unwireEv";
    constexpr char ReleasePte[] = "__ZN16IOAccelMemoryMap11release_pteEv";
    constexpr char Restart[] = "__ZN20IOAccelEventMachine215restart_channelEv";
    constexpr char ErrorEvent[] = "__ZN20IOAccelEventMachine218hardwareErrorEventEv";
    constexpr char SignalError[] = "__ZN20IOAccelEventMachine219signalHardwareErrorE15eRestartRequesti";
    constexpr char Init[] = "__ZN20IOAccelEventMachine24initEP22IOGraphicsAccelerator2ji";
    constexpr char Stop[] = "__ZN20IOAccelEventMachine24stopEv";
    constexpr char LockBusy[] = "__ZN22IOGraphicsAccelerator29lock_busyEv";
    constexpr char SurfaceRead[] = "__ZN14IOAccelSurface12surface_readEP22IOAccelSurfaceReadDatay";
    constexpr char SdmaDeallocate[] = "__ZN11IOAccelTask10deallocateEPK16IOAccelMemoryMapy";
    constexpr char PrepareMapping[] = "__ZN16IOAccelMemoryMap7prepareEv";
    constexpr char WireBacking[] = "__ZN16IOAccelSysMemory4wireEv";
    constexpr UInt8 UnwireEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53,
                                     0x50, 0x48, 0x89, 0xfb, 0x4c, 0x8d, 0x3d};
    constexpr UInt8 DmaReturn[] = {0x48, 0x8b, 0xb3, 0x48, 0x01, 0x00, 0x00,
                                    0xe8, 0x7a, 0xdf, 0xfe, 0xff};
    constexpr UInt8 PteWalk[] = {0x8b, 0x4b, 0x10, 0x8d, 0x41, 0x01, 0x89, 0x43, 0x10, 0x0f,
                                  0xb7, 0x43, 0x5a, 0x66, 0x85, 0xc0, 0x7e, 0x2b, 0x45, 0x31,
                                  0xf6, 0x48, 0x8b, 0x4b, 0x50, 0x4a, 0x8b, 0x3c, 0xf1, 0xf6,
                                  0x47, 0x10, 0x04, 0x74, 0x09, 0xe8, 0x9d, 0xd0, 0xff, 0xff};
    constexpr UInt8 ReleaseEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb,
                                       0x48, 0x83, 0xbf, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x74};
    constexpr UInt8 RestartEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41,
                                       0x55, 0x41, 0x54, 0x53, 0x50, 0x48, 0x89, 0xfb};
    constexpr UInt8 RestartCall[] = {0x48, 0x89, 0xdf, 0xe8, 0x22, 0x08, 0x00, 0x00, 0x4c,
                                      0x8b, 0x7b, 0x10};
    constexpr UInt8 SignalRestart[] = {0x48, 0x8b, 0xbb, 0x80, 0, 0, 0, 0x48, 0x8b, 0x07,
                                       0x31, 0xf6, 0x31, 0xd2, 0x31, 0xc9, 0xff, 0x90, 0xd8, 1, 0, 0};
    constexpr UInt8 RestartLocks[] = {
        0x48, 0x8b, 0x7b, 0x50, 0xe8, 0xfc, 0xb8, 0x1e, 0xeb, 0x44, 0x3b, 0x73, 0x30,
        0x0f, 0x8d, 0xc9, 0x00, 0x00, 0x00, 0x4c, 0x8b, 0x7b, 0x10, 0x49, 0x8b, 0xbf,
        0x88, 0x00, 0x00, 0x00, 0xe8, 0xc2, 0xba, 0x1e, 0xeb, 0x85, 0xc0, 0x0f, 0x84,
        0xc7, 0x00, 0x00, 0x00, 0x4c, 0x89, 0xff, 0xe8, 0x60, 0xfa, 0x02, 0x00,
    };
    constexpr UInt8 WorkloopInit[] = {0xe8, 0xcd, 0xbe, 0x1e, 0xeb, 0x48, 0x89, 0x43, 0x58,
                                        0x48, 0x85, 0xc0, 0x0f, 0x84, 0x19, 0x01, 0x00, 0x00};
    constexpr UInt8 InitEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                    0x41, 0x54, 0x53, 0x50, 0x41, 0x89, 0xcc, 0x41, 0x89, 0xd6};
    constexpr UInt8 StopEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x28, 0x48,
                                    0x89, 0xfb, 0x48, 0x8b, 0x7f, 0x58};
    constexpr UInt8 LockBusyEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x81, 0xc7, 0x58, 0x01, 0x00,
                                        0x00, 0x5d, 0xe9, 0x7b, 0xbf, 0x1b, 0xeb};
    constexpr UInt8 LockEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x4c, 0x8d, 0xb7, 0x90, 0x00,
        0x00, 0x00, 0x4c, 0x89, 0xf7, 0xe8, 0xd5, 0x95, 0x1c, 0xeb, 0x48, 0x8b, 0xbb, 0x88, 0x00,
        0x00, 0x00, 0xe8, 0xa9, 0x94, 0x1c, 0xeb,
    };
    constexpr UInt8 UnlockEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48,
                                       0x8b, 0x07, 0x48, 0x8d, 0x35, 0xaf, 0x3e, 0x02, 0x00, 0x31,
                                       0xd2, 0xff, 0x90, 0x58, 0x08, 0x00, 0x00};
    constexpr UInt8 SurfaceLockCall[] = {0xe8, 0x25, 0x04, 0, 0, 0x48, 0x8b, 0x83};
    constexpr UInt8 SurfaceUnlockCall[] = {0xe8, 0x13, 0x04, 0, 0, 0xe9, 0x33, 0xfd};
    constexpr UInt8 SdmaDeallocateEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41,
                                              0x55, 0x41, 0x54, 0x53, 0x50, 0x49, 0x89, 0xd6, 0x49,
                                              0x89, 0xf4, 0x48, 0x89, 0xfb, 0x44, 0x8b, 0x6e, 0x78};
    constexpr UInt8 SdmaAllocator[] = {
        0x4a, 0x8b, 0xbc, 0xeb, 0x68, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x07, 0x4c, 0x89, 0xf6,
        0x4c, 0x89, 0xfa, 0xff, 0x90, 0x60, 0x01, 0x00, 0x00, 0x4e, 0x29, 0xbc, 0xeb, 0xe8,
        0x00, 0x00, 0x00,
    };
    constexpr UInt8 PrepareEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x8d,
                                       0x77, 0x0c, 0x8b, 0x47, 0x0c, 0x85, 0xc0, 0x75, 0x06, 0xf6,
                                       0x43, 0x10, 0x04, 0x74, 0x4d};
    constexpr UInt8 WireEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
                                    0x54, 0x53, 0x48, 0x83, 0xec, 0x18, 0x48, 0x89, 0xfb, 0x44, 0x8b,
                                    0x7f, 0x0c};
    constexpr size_t RestartCallOffset = 0x1ac;
    constexpr size_t RestartReturnOffset = RestartCallOffset + 8;
    const auto unwire = sym(patcher, id, base, size, Unwire);
    const auto release = sym(patcher, id, base, size, ReleasePte);
    const auto restart = sym(patcher, id, base, size, Restart);
    const auto errorEvent = sym(patcher, id, base, size, ErrorEvent);
    const auto signalError = sym(patcher, id, base, size, SignalError);
    const auto eventMachineInit = sym(patcher, id, base, size, Init);
    const auto eventMachineStop = sym(patcher, id, base, size, Stop);
    const auto busy = sym(patcher, id, base, size, LockBusy);
    // IOAccelerator contains multiple local copies with the same lock and
    // unlock symbols. Bind the matching pair called by surface_read.
    const auto surfaceRead = sym(patcher, id, base, size, SurfaceRead);
    const auto lockCall = surfaceRead + 0x3b0;
    const auto unlockCall = surfaceRead + 0x414;
    const auto lock = lockCall + 5 + 0x425;
    const auto unlock = unlockCall + 5 + 0x413;
    const auto sdmaDeallocate = sym(patcher, id, base, size, SdmaDeallocate);
    const auto prepare = sym(patcher, id, base, size, PrepareMapping);
    const auto wire = sym(patcher, id, base, size, WireBacking);
    const auto verify = [base, size](const char *name, mach_vm_address_t address, const auto &signature) {
        if (matches(address, base, size, signature))
            return true;
        __atomic_store_n(&Detail::routeBlocker, name, __ATOMIC_RELEASE);
        return false;
    };
    if (!verify("ioaccel_unwire_entry", unwire, UnwireEntry) ||
        !verify("ioaccel_dma_return", unwire + 0xde, DmaReturn) ||
        !verify("ioaccel_pte_walk", unwire + 0xf5, PteWalk) ||
        !verify("ioaccel_release_entry", release, ReleaseEntry) ||
        !verify("ioaccel_restart_entry", restart, RestartEntry) ||
        !verify("ioaccel_restart_locks", errorEvent + 0x101, RestartLocks) ||
        !verify("ioaccel_restart_call", errorEvent + RestartCallOffset, RestartCall) ||
        !verify("ioaccel_init_entry", eventMachineInit, InitEntry) ||
        !verify("ioaccel_workloop_init", eventMachineInit + 0xbe, WorkloopInit) ||
        !verify("ioaccel_stop_entry", eventMachineStop, StopEntry) ||
        !verify("ioaccel_busy_entry", busy, LockBusyEntry) ||
        !verify("ioaccel_surface_lock_call", lockCall, SurfaceLockCall) ||
        !verify("ioaccel_surface_unlock_call", unlockCall, SurfaceUnlockCall) ||
        !verify("ioaccel_lock_entry", lock, LockEntry) ||
        !verify("ioaccel_unlock_entry", unlock, UnlockEntry) ||
        !verify("ioaccel_deallocate_entry", sdmaDeallocate, SdmaDeallocateEntry) ||
        !verify("ioaccel_sdma_allocator", sdmaDeallocate + 0x3f, SdmaAllocator) ||
        !verify("ioaccel_prepare_entry", prepare, PrepareEntry) ||
        !verify("ioaccel_wire_entry", wire, WireEntry))
        return false;
    if (release != unwire + 0x118 + 5 - 0x2f63 || restart != errorEvent + RestartReturnOffset + 0x822) {
        __atomic_store_n(&Detail::routeBlocker, static_cast<const char *>("ioaccel_call_targets"), __ATOMIC_RELEASE);
        return false;
    }

    Detail::restartNotificationVerified = signalError && matches(signalError + 0x9e, base, size, SignalRestart);
    __atomic_store_n(&Detail::routeBlocker, static_cast<const char *>("ioaccelerator_lock"), __ATOMIC_RELEASE);
    Detail::eventsLock = IOSimpleLockAlloc();
    if (!Detail::eventsLock)
        return false;
    KernelPatcher::RouteRequest lockRoute{nullptr, Detail::acceleratorLock, Detail::lockAccelerator};
    KernelPatcher::RouteRequest unlockRoute{nullptr, Detail::acceleratorUnlock, Detail::unlockAccelerator};
    lockRoute.from = lock;
    unlockRoute.from = unlock;
    KernelPatcher::RouteRequest requests[] = {
        {Unwire, Detail::unwire, Detail::originalUnwire},
        {Restart, Detail::restart, Detail::originalRestart},
        {Init, Detail::initializeEventMachine, Detail::originalInit},
        {Stop, Detail::stopEventMachine, Detail::originalStop},
        {SdmaDeallocate, Detail::deallocateSdmaAddress, Detail::originalSdmaDeallocate},
        {PrepareMapping, Detail::prepareMapping, Detail::originalPrepareMapping},
        {WireBacking, Detail::wireBacking, Detail::originalWireBacking},
        lockRoute,
        unlockRoute,
    };
    // A long trampoline would relocate the first RIP-relative LEA incorrectly.
    __atomic_store_n(&Detail::routeBlocker, static_cast<const char *>("ioaccelerator_trampolines"), __ATOMIC_RELEASE);
    if (!patcher.routeMultipleShort(id, requests, arrsize(requests), base, size)) {
        IOSimpleLockFree(Detail::eventsLock);
        Detail::eventsLock = nullptr;
        return false;
    }
    Detail::releasePte = reinterpret_cast<Detail::Operation>(release);
    Detail::lockBusy = reinterpret_cast<Detail::Operation>(busy);
    Detail::recoveryRestartReturn = errorEvent + RestartReturnOffset;
    constexpr char CompleteSysMemory[] = "__ZN16IOAccelSysMemory8completeEv";
    constexpr char DecrementWireCount[] = "__ZN16IOAccelSysMemory20decrement_wire_countEv";
    constexpr char FreeSysMemory[] = "__ZN16IOAccelSysMemory4freeEv";
    constexpr char PrepareCount[] = "__ZNK13IOAccelMemory15getPrepareCountEv";
    constexpr char BackingEvents[] = "__ZN13IOAccelMemory12testAllEventEv";
    constexpr char SysMemoryTable[] = "__ZTV16IOAccelSysMemory";
    constexpr char TaggedRelease[] = "__ZNK8OSObject13taggedReleaseEPKvi";
    constexpr UInt8 TaggedReleaseCode[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8d, 0x05, 0x65, 0x91, 0x8e, 0x00, 0x31,
        0xc9, 0x48, 0x39, 0xc6, 0x0f, 0x95, 0xc1, 0xf7, 0xd9, 0x81, 0xc9, 0xff,
        0xff, 0xfe, 0xff, 0xeb, 0x0b, 0x0f, 0x1f, 0x00, 0xf0, 0x44, 0x0f, 0xb1,
        0x47, 0x08, 0x74, 0x26, 0x8b, 0x47, 0x08, 0x89, 0xc6, 0xf7, 0xd6, 0xf7,
        0xc6, 0xfe, 0xff, 0x00, 0x00, 0x74, 0x32, 0x8d, 0x34, 0x08, 0x44, 0x0f,
        0xb7, 0xce, 0x41, 0xb8, 0xff, 0xff, 0x00, 0x00, 0x41, 0x39, 0xd1, 0x7c,
        0xd7, 0x41, 0x89, 0xf0, 0xeb, 0xd2, 0xc1, 0xee, 0x10, 0x41, 0x39, 0xf1,
        0x72, 0x15, 0x41, 0x81, 0xf8, 0xff, 0xff, 0x00, 0x00, 0x75, 0x0a, 0x48,
        0x8b, 0x07, 0x5d, 0xff, 0xa0, 0x90, 0x00, 0x00, 0x00,
    };
    constexpr UInt8 CompleteEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x8d, 0x05,
    };
    constexpr UInt8 DecrementEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0xff, 0x4f, 0x14, 0x75, 0x0c, 0x48, 0x89, 0xfb,
    };
    constexpr UInt8 TailUnwire[] = {
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d,
        0xff, 0xa0, 0xb8, 0x01, 0x00, 0x00,
    };
    constexpr UInt8 FreeMemoryEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x48, 0x83, 0xbf,
    };
    constexpr UInt8 FreeMemoryUnwire[] = {
        0xf6, 0x43, 0x0c, 0x02, 0x74, 0x0c, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf,
        0xff, 0x90, 0xb8, 0x01, 0x00, 0x00,
    };
    constexpr UInt8 CountEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x8b, 0x5f, 0x10,
    };
    constexpr UInt8 BackingEventsEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x66, 0x83, 0x7f, 0x5a, 0x00,
    };
    const auto complete = sym(patcher, id, base, size, CompleteSysMemory);
    const auto decrement = sym(patcher, id, base, size, DecrementWireCount);
    const auto freeMemory = sym(patcher, id, base, size, FreeSysMemory);
    const auto prepareCount = sym(patcher, id, base, size, PrepareCount);
    const auto backingEvents = sym(patcher, id, base, size, BackingEvents);
    const auto table = sym(patcher, id, base, size, SysMemoryTable);
    const auto taggedRelease = patcher.solveSymbol(KernelPatcher::KernelID, TaggedRelease);
    if (!taggedRelease)
        patcher.clearError();
    constexpr size_t VtableStart = 2 * sizeof(mach_vm_address_t);
    constexpr size_t UnwireSlot = 2 * sizeof(mach_vm_address_t) + 0x1b8;
    if (taggedRelease && !memcmp(reinterpret_cast<const void *>(taggedRelease),
                                 TaggedReleaseCode, sizeof(TaggedReleaseCode)) &&
        matches(complete, base, size, CompleteEntry) &&
        matches(complete + 0x2f, base, size, TailUnwire) &&
        matches(decrement, base, size, DecrementEntry) &&
        matches(decrement + 0x1e, base, size, TailUnwire) &&
        matches(freeMemory, base, size, FreeMemoryEntry) &&
        matches(freeMemory + 0xb6, base, size, FreeMemoryUnwire) &&
        matches(prepareCount, base, size, CountEntry) &&
        matches(backingEvents, base, size, BackingEventsEntry) &&
        inImage(table, base, size, UnwireSlot + sizeof(mach_vm_address_t)) &&
        *reinterpret_cast<const mach_vm_address_t *>(table + VtableStart + 0x58) == taggedRelease &&
        *reinterpret_cast<const mach_vm_address_t *>(table + VtableStart + 0x90) == freeMemory &&
        *reinterpret_cast<const mach_vm_address_t *>(table + UnwireSlot) == unwire) {
        KernelPatcher::RouteRequest lifetimeRoutes[] = {
            {CompleteSysMemory, Detail::completeSysMemory, Detail::originalCompleteSysMemory},
            {DecrementWireCount, Detail::decrementWireCount, Detail::originalDecrementWireCount},
            {FreeSysMemory, Detail::freeSysMemory, Detail::originalFreeSysMemory},
        };
        Detail::surfaceRenoirCollectionReleaseTag = reinterpret_cast<const void *>(taggedRelease + 11 + 0x8e9165);
        Detail::surfaceRenoirTaggedReleaseContinue = taggedRelease + 0x10;
        KernelPatcher::RouteRequest releaseRoute{TaggedRelease, Detail::taggedRelease};
        if (patcher.routeMultipleShort(id, lifetimeRoutes, arrsize(lifetimeRoutes), base, size) &&
            patcher.routeMultipleLong(KernelPatcher::KernelID, &releaseRoute, 1)) {
            Detail::getNativePrepareCount = reinterpret_cast<decltype(Detail::getNativePrepareCount)>(prepareCount);
            Detail::testNativeBackingEvents = reinterpret_cast<Detail::PrepareMapping>(backingEvents);
            Detail::sysMemoryVtable = table + VtableStart;
            __atomic_store_n(&Detail::unwireLifetimeRoutesReady, true, __ATOMIC_RELEASE);
        }
        patcher.clearError();
    }
    constexpr char FreeAddress[] = "__ZN16IOAccelMemoryMap21freeGPUVirtualAddressEv";
    constexpr char VidUnwire[] = "__ZN16IOAccelVidMemory6unwireEv";
    constexpr char RemoteUnwire[] = "__ZN19IOAccelRemoteMemory6unwireEv";
    constexpr UInt8 FreeAddressEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0xf6, 0x47, 0x10, 0x08};
    constexpr UInt8 VidUnwireEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xfb};
    constexpr UInt8 RemoteUnwireEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x8b, 0x4f, 0x10};
    if (matches(sym(patcher, id, base, size, FreeAddress), base, size, FreeAddressEntry) &&
        matches(sym(patcher, id, base, size, VidUnwire), base, size, VidUnwireEntry) &&
        matches(sym(patcher, id, base, size, RemoteUnwire), base, size, RemoteUnwireEntry)) {
        KernelPatcher::RouteRequest replayRoutes[] = {
            {ReleasePte, Detail::releaseReplayPtes, Detail::releasePte},
            {FreeAddress, Detail::freeReplayAddress, Detail::originalFreeReplayAddress},
            {VidUnwire, Detail::unwireReplayVidMemory, Detail::originalReplayVidUnwire},
            {RemoteUnwire, Detail::unwireReplayRemoteMemory, Detail::originalReplayRemoteUnwire},
        };
        if (patcher.routeMultipleShort(id, replayRoutes, arrsize(replayRoutes), base, size))
            __atomic_store_n(&Detail::replayTeardownRoutesReady, true, __ATOMIC_RELEASE);
    }
    installStandaloneLifetimeRoutes(patcher, id, base, size, taggedRelease);
#ifdef RENOIR_SHARED_MAP
    if (Detail::originalPrepareMapping && Detail::originalCommitNativePte &&
        __atomic_load_n(&Detail::standalonePteRoutesReady,__ATOMIC_ACQUIRE)) SharedMap::complete();
#endif
    const auto replayNext = sym(patcher, id, base, size, "__ZN19IOAccelFIFOChannel28Iterator16getNextRingEntryEv");
    const auto lookupReplayMap = sym(patcher, id, base, size, "__ZN11IOAccelTask29searchMapForGPUVirtualAddressEyPP16IOAccelMemoryMap");
    const auto mapIterator = sym(patcher, id, base, size, "__ZN20IOAccelMemoryMapList8IteratorC1ERS_");
    const auto nextMap = sym(patcher, id, base, size, "__ZN20IOAccelMemoryMapList8Iterator14getNextMappingEv");
    const auto mapCount = sym(patcher, id, base, size, "__ZNK20IOAccelMemoryMapList8getCountEv");
    constexpr UInt8 MapListFirst[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 6, 0x48, 0x89, 7, 0x5d, 0xc3};
    constexpr UInt8 MapListNext[] = {
        0x48, 0x8b, 7, 0x48, 0x85, 0xc0, 0x74, 0xc, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x48, 0x30, 0x48, 0x89, 0xf,
    };
    constexpr UInt8 MapListCount[] = {0x55, 0x48, 0x89, 0xe5, 0x8b, 0x47, 0x10, 0x5d, 0xc3};
    constexpr UInt8 TaskMapLists[] = {
        0x48, 0x8d, 0xb7, 0, 2, 0, 0, 0x4c, 0x89, 0xe7, 0xe8, 0xb1, 0x31, 0xfe, 0xff,
        0x48, 0x8d, 0x7d, 0xa8, 0x48, 0x89, 0x1f, 0x48, 0x89, 0x5f, 8, 0x48, 0x89, 0x5f, 0x10,
        0x49, 0x81, 0xc7, 0xe8, 1, 0, 0,
    };
    constexpr char AddMap[] = "__ZN20IOAccelMemoryMapList10addMappingEP16IOAccelMemoryMap";
    constexpr char MoveMap[] = "__ZN20IOAccelMemoryMapList17moveMappingToHeadEP16IOAccelMemoryMap";
    constexpr char RemoveMap[] = "__ZN20IOAccelMemoryMapList13removeMappingEP16IOAccelMemoryMap";
    constexpr char CompleteMap[] = "__ZN16IOAccelMemoryMap8completeEv";
    constexpr UInt8 AddMapEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 7, 0x48, 0x8d, 0x4f, 8};
    constexpr UInt8 MoveMapEntry[] = {0x48, 0x8b, 7, 0x48, 0x39, 0xf0, 0x74, 0x36, 0x55, 0x48, 0x89, 0xe5};
    constexpr UInt8 RemoveMapEntry[] = {0x48, 0x83, 0x3f, 0, 0x74, 0x28, 0x48, 0x8b, 0x4e, 0x28};
    constexpr UInt8 CompleteMapEntry[] = {0x55, 0x48, 0x89, 0xe5, 0xff, 0x4f, 0xc, 0x5d, 0xc3};
    constexpr char ReleaseMap[] = "__ZNK16IOAccelMemoryMap7releaseEv";
    constexpr char AllocateMap[] = "__ZN16IOAccelMemoryMap22allocGPUVirtualAddressEv";
    constexpr char ReserveMap[] = "__ZN16IOAccelMemoryMap24reserveGPUVirtualAddressEyy";
    constexpr char CreateMap[] = "__ZN13IOAccelMemory34createMappingInTaskAtAddressLengthEP11IOAccelTaskjyy";
    constexpr UInt8 ReleaseMapEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0xf6, 0x47, 0x10, 1};
    constexpr UInt8 AllocateMapEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x8b, 0x47, 0x10};
    constexpr UInt8 ReserveMapEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xf3};
    constexpr UInt8 CreateMapEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53};
    if (__atomic_load_n(&Detail::recoverRetirements, __ATOMIC_ACQUIRE) &&
        matches(mapIterator, base, size, MapListFirst) && matches(nextMap, base, size, MapListNext) &&
        matches(mapCount, base, size, MapListCount) && matches(lookupReplayMap + 0x38, base, size, TaskMapLists) &&
        matches(sym(patcher, id, base, size, AddMap), base, size, AddMapEntry) &&
        matches(sym(patcher, id, base, size, MoveMap), base, size, MoveMapEntry) &&
        matches(sym(patcher, id, base, size, RemoveMap), base, size, RemoveMapEntry) &&
        matches(sym(patcher, id, base, size, CompleteMap), base, size, CompleteMapEntry) &&
        matches(sym(patcher, id, base, size, ReleaseMap), base, size, ReleaseMapEntry) &&
        matches(sym(patcher, id, base, size, AllocateMap), base, size, AllocateMapEntry) &&
        matches(sym(patcher, id, base, size, ReserveMap), base, size, ReserveMapEntry) &&
        matches(sym(patcher, id, base, size, CreateMap), base, size, CreateMapEntry)) {
        Detail::replayMapTopology = IOLockAlloc();
        KernelPatcher::RouteRequest mapRoutes[] = {
            {AddMap, Detail::changeMapList<Detail::originalAddMap>, Detail::originalAddMap},
            {MoveMap, Detail::changeMapList<Detail::originalMoveMap>, Detail::originalMoveMap},
            {RemoveMap, Detail::changeMapList<Detail::originalRemoveMap>, Detail::originalRemoveMap},
            {CompleteMap, Detail::completeReplayMap, Detail::originalCompleteMap},
            {ReleaseMap, Detail::releaseReplayMap, Detail::originalReleaseMap},
            {AllocateMap, Detail::allocateReplayMap, Detail::originalAllocateMap},
            {ReserveMap, Detail::reserveReplayMap, Detail::originalReserveMap},
            {CreateMap, Detail::createReplayMap, Detail::originalCreateMap},
        };
        if (Detail::replayMapTopology && patcher.routeMultipleShort(id, mapRoutes, arrsize(mapRoutes), base, size))
            __atomic_store_n(&Detail::computeMapListsBound, true, __ATOMIC_RELEASE);
    }
    const auto fenceMachine = sym(patcher, id, base, size, "__ZTV19IOAccelFenceMachine");
    const auto fenceAdd = sym(patcher, id, base, size,
        "__ZN19IOAccelFenceMachine13addEventFenceEP17IOAccelSubmitter2P17IOAccelEventFence");
    const auto fenceProcess = sym(patcher, id, base, size,
        "__ZN19IOAccelFenceMachine19process_eventfencesEP19EventFencesListHeadb");
    constexpr UInt8 FenceListInsert[] = {
        0x48, 0x8b, 0x7f, 0x28, 0xe8, 0x38, 0xf4, 0x1d, 0xeb, 0x4d, 0x85, 0xff,
        0x74, 0x5a, 0x49, 0x83, 0xbf, 0x28, 0x05, 0x00, 0x00, 0x00, 0x75, 0x24,
        0x49, 0x8d, 0x87, 0x38, 0x05, 0x00, 0x00, 0x49, 0xc7, 0x87, 0x38, 0x05,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x4b, 0x48, 0x49, 0x89,
        0x8f, 0x40, 0x05, 0x00, 0x00, 0x4c, 0x89, 0x39, 0x48, 0x89, 0x43, 0x48,
        0x49, 0x8d, 0x86, 0xa8, 0x00, 0x00, 0x00, 0x49, 0xc7, 0x86, 0xa8, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x49, 0x8b, 0x8f, 0x30, 0x05, 0x00,
        0x00, 0x49, 0x89, 0x8e, 0xb0, 0x00, 0x00, 0x00, 0x4c, 0x89, 0x31, 0x49,
        0x89, 0x87, 0x30, 0x05, 0x00, 0x00,
    };
    constexpr UInt8 FenceListPending[] = {
        0x4c, 0x8b, 0x26, 0x4d, 0x85, 0xe4, 0x0f, 0x84, 0x2a, 0x01, 0x00, 0x00,
        0x89, 0xd3, 0x49, 0x89, 0xff, 0x45, 0x31, 0xed, 0x4d, 0x8b, 0xb4, 0x24,
        0xa8, 0x00, 0x00, 0x00, 0x49, 0x83, 0x7c, 0x24, 0x18, 0x00, 0x75, 0x20,
        0x49, 0x8b, 0x7f, 0x18, 0x49, 0x8d, 0x74, 0x24, 0x28, 0x48, 0x8b, 0x07,
        0xff, 0x90, 0x80, 0x01, 0x00, 0x00, 0x84, 0xc0, 0x74, 0x0a, 0xe8, 0xa3,
        0xf4, 0x1d, 0xeb, 0x49, 0x89, 0x44, 0x24, 0x18, 0x49, 0x8b, 0x7f, 0x18,
        0x49, 0x8d, 0x74, 0x24, 0x68, 0x48, 0x8b, 0x07, 0xff, 0x90, 0x80, 0x01,
        0x00, 0x00, 0x84, 0xc0,
    };
    constexpr size_t FenceAddressPoint = 2 * sizeof(mach_vm_address_t);
    if (inImage(fenceMachine, base, size, FenceAddressPoint + sizeof(mach_vm_address_t)) &&
        matches(fenceAdd + 0x13, base, size, FenceListInsert) &&
        matches(fenceProcess + 0x12, base, size, FenceListPending))
        Detail::replayFenceMachineVtable = fenceMachine + FenceAddressPoint;
    const auto pruneReplayRing = sym(patcher, id, base, size, "__ZN19IOAccelFIFOChannel215pruneRingBufferEv");
    const auto testReplayEvent = sym(patcher, id, base, size, "__ZN24IOAccelEventMachineFast29testEventEP12IOAccelEvent");
    const auto testReplayEventUnlocked = sym(patcher, id, base, size,
        "__ZN24IOAccelEventMachineFast217testEventUnlockedEP12IOAccelEvent");
    constexpr UInt8 ReplayIteratorRead[] = {
        0x48, 0x8b, 0x0f, 0x48, 0x8b, 0x47, 0x08, 0x48, 0x3b, 0x81, 0x80, 0, 0, 0, 0x74, 0x27,
        0xc6, 0x47, 0x10, 0, 0x8b, 0x91, 0x8c, 0, 0, 0, 0x48, 0x01, 0xc2,
    };
    constexpr UInt8 ReplayMapSpan[] = {
        0x49, 0x8b, 0x07, 0x4c, 0x89, 0xff, 0xff, 0x90, 0x28, 0x01, 0, 0, 0x49, 0x89, 0xc4,
        0x49, 0x8b, 0x07, 0x4c, 0x89, 0xff, 0xff, 0x90, 0x68, 0x01, 0, 0, 0x4d, 0x89, 0xee,
        0x4d, 0x29, 0xe6, 0x72, 0x0c, 0x4c, 0x01, 0xe0, 0x4c, 0x39, 0xe8,
    };
    constexpr UInt8 ReplayEventOwner[] = {
        0x48, 0x8b, 0x43, 0x18, 0x48, 0x8b, 0xb8, 0x80, 0x03, 0, 0, 0x48, 0x83, 0xc6, 0x30,
        0x48, 0x8b, 0x07, 0xff, 0x90, 0x90, 0x01, 0, 0,
    };
    constexpr UInt8 ReplayEventDispatch[] = {0x48, 0x8b, 0x07, 0xff, 0x90, 0x80, 0x01, 0, 0};
    constexpr UInt8 ReplayEventEmptyWord[] = {0x4c, 0x8b, 0x0c, 0xd6, 0x41, 0x83, 0xf9, 0xff, 0x74, 0x47};
    constexpr UInt8 ReplayEventSlotCount[] = {
        0x48, 0x83, 0xfa, 0x07, 0x4c, 0x8d, 0x42, 0x01, 0x0f, 0x93, 0xc0, 0x4c, 0x89, 0xc2, 0x49, 0x83, 0xf8, 0x08,
        0x75, 0x9b,
    };
    const auto replayIterator = sym(patcher, id, base, size, "__ZN19IOAccelFIFOChannel28IteratorC1ERS_");
    constexpr UInt8 ReplayPruneStart[] = {0x48, 0x8b, 0xb7, 0x80, 0, 0, 0, 0x48, 0x89, 0x77, 0x78};
    constexpr UInt8 ReplayPruneWalk[] = {
        0x84, 0xc0, 0x74, 0x2b, 0x8b, 0xb3, 0x8c, 0, 0, 0, 0x48, 3, 0x73, 0x78, 0x48, 0x89, 0x73, 0x78,
        0x48, 0x39, 0xb3, 0xa0, 0, 0, 0, 0x75, 0xb, 0x48, 0x8b, 0xb3, 0x98, 0, 0, 0,
        0x48, 0x89, 0x73, 0x78, 0x48, 0x3b, 0xb3, 0x80, 0, 0, 0, 0x75, 0xb9,
    };
    constexpr UInt8 ReplayIteratorEnd[] = {0x80, 0x7f, 0x10, 1, 0x75, 6, 0x80, 0x7f, 0x11, 0, 0x74, 0xcd, 0x31, 0xc0};
    constexpr UInt8 ReplayIteratorPrune[] = {
        0x48, 0x89, 0x37, 0xc6, 0x47, 0x10, 1, 0x48, 0x8b, 6, 0x48, 0x89, 0xf7,
        0xff, 0x90, 0xb8, 1, 0, 0, 0x41, 0x88, 0x46, 0x11, 0x48, 0x8b, 0x43, 0x78,
    };
    const auto cleanReplayEvent = sym(patcher, id, base, size,
        "__ZN24IOAccelEventMachineFast210cleanEventEP12IOAccelEvent");
    constexpr UInt8 ReplayCleanEvent[] = {
        0x55, 0x48, 0x89, 0xe5, 0x31, 0xc0, 0xb9, 0xff, 0xff, 0xff, 0xff,
        0x48, 0x89, 0x0c, 0xc6, 0x48, 0xff, 0xc0, 0x48, 0x83, 0xf8, 0x08, 0x75, 0xf3, 0x5d, 0xc3,
    };
    constexpr UInt8 ReplayCleanDispatch[] = {0x4c, 0x89, 0xf7, 0x48, 0x89, 0xde, 0xff, 0x90, 0x48, 0x01, 0, 0};
    if (matches(cleanReplayEvent, base, size, ReplayCleanEvent) &&
        matches(testReplayEvent + 0x23, base, size, ReplayCleanDispatch))
        Detail::replayCleanEvent = cleanReplayEvent;
    const auto logReplaySubmission = sym(patcher, id, base, size,
        "__ZN24IOAccelEventMachineFast220logCommandSubmissionEi");
    constexpr UInt8 ReplayEventLoggedSubmission[] = {
        0x48, 0x8d, 0x04, 0x5b, 0x44, 0x8b, 0xb4, 0xc7, 0xfc, 0, 0, 0,
        0x44, 0x89, 0xb4, 0xc7, 0x04, 0x01, 0, 0,
    };
    constexpr UInt8 ReplayEventStampRead[] = {
        0x4f, 0x8d, 0x14, 0x49, 0x45, 0x89, 0xc3, 0x46, 0x2b, 0x5c, 0xd1, 0x08, 0x45, 0x85, 0xdb, 0x7e, 0x2c,
        0x4e, 0x8d, 0x14, 0xd1, 0x49, 0x83, 0xc2, 0x08, 0x4c, 0x8b, 0x5f, 0x28, 0x4f, 0x8b, 0x0c, 0xcb,
        0x45, 0x8b, 0x09, 0x45, 0x89, 0x0a, 0x45, 0x29, 0xc8, 0x45, 0x85, 0xc0,
    };
    if (matches(replayNext + 4, base, size, ReplayIteratorRead) &&
        matches(replayNext + 0x3b, base, size, ReplayIteratorEnd) &&
        matches(replayIterator + 0xd, base, size, ReplayIteratorPrune) &&
        matches(pruneReplayRing + 9, base, size, ReplayPruneStart) &&
        matches(pruneReplayRing + 0x2c, base, size, ReplayPruneWalk) &&
        matches(pruneReplayRing + 0x14, base, size, ReplayEventOwner) &&
        matches(testReplayEvent + 0x10, base, size, ReplayEventDispatch) &&
        matches(testReplayEventUnlocked + 0xf, base, size, ReplayEventEmptyWord) &&
        matches(testReplayEventUnlocked + 0x60, base, size, ReplayEventSlotCount) &&
        matches(testReplayEventUnlocked + 0x23, base, size, ReplayEventStampRead) &&
        matches(logReplaySubmission + 0xa, base, size, ReplayEventLoggedSubmission) &&
        matches(lookupReplayMap + 0x86, base, size, ReplayMapSpan)) {
        Detail::findReplayMap = reinterpret_cast<Detail::FindReplayMap>(lookupReplayMap);
        Detail::replayPruneRing = pruneReplayRing;
        Detail::replayTestEvent = testReplayEvent;
        Detail::replayTestEventUnlocked = testReplayEventUnlocked;
    }
    Detail::fifoTraceLock = IOLockAlloc();
    __atomic_store_n(&Detail::routesReady, true, __ATOMIC_RELEASE);
    const bool bound = bind(Detail::nativeOwner);
    if (bound && RenoirSdmaHooks::configure(Detail::sdmaCallbacks, Detail::eventsLock))
        RenoirSdmaHooks::routeIOAccelerator(patcher, id, base, size);
    return bound;
}

bool gateResourcesReady() {
#ifdef RENOIR_SHARED_MAP
    if (!SharedMap::ready()) return false;
#endif
    return ready() && __atomic_load_n(&Detail::directAdmissionReady,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::standalonePteRoutesReady,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::unwireLifetimeRoutesReady,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::sdmaResourcesReady,__ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::sdmaPacketRoutesReady,__ATOMIC_ACQUIRE);
}

bool clientWakeBindingsReady() {
    return __atomic_load_n(&Detail::clientAdmissionReady, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::gartAddressRoutesReady, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::x5000CommandQueueVtable, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&Detail::x5000AcceleratorVtable, __ATOMIC_ACQUIRE);
}

bool matchesClientQueue(void *queue) {
    const auto table = __atomic_load_n(&Detail::x5000CommandQueueVtable, __ATOMIC_ACQUIRE);
    return queue && table && Detail::field<mach_vm_address_t>(queue, 0) == table;
}

void *clientAccelerator(void *queue) {
    if (!clientWakeBindingsReady() || !matchesClientQueue(queue) || !Detail::isClientQueue(queue))
        return nullptr;
    auto *owner = Detail::field<void *>(queue, 0x5c0);
    return owner && Detail::field<mach_vm_address_t>(owner, 0) ==
        __atomic_load_n(&Detail::x5000AcceleratorVtable, __ATOMIC_ACQUIRE) ? owner : nullptr;
}

bool routeClientAdmission(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace RenoirSdmaHooks::Detail;
    using namespace Detail;
    constexpr char Submit[] = "__ZN19IOAccelCommandQueue22submit_command_buffersEPK29IOAccelCommandQueueSubmitArgs";
    constexpr char SubmitOne[] = "__ZN19IOAccelCommandQueue21submit_command_bufferEjjyy";
    constexpr char CanSubmit[] = "__ZN19IOAccelCommandQueue22canSubmitCommandBufferEv";
    constexpr char Pause[] = "__ZN19IOAccelCommandQueue24pauseSubmitCommandBufferEv";
    constexpr UInt8 CanSubmitEntry[] = {0x55, 0x48, 0x89, 0xe5, 0xb0, 0x01, 0x5d, 0xc3};
    constexpr UInt8 PauseEntry[] = {0x55, 0x48, 0x89, 0xe5, 0xbf, 0x01, 0, 0, 0, 0x5d, 0xe9, 0x51, 0x63, 0x1b, 0xeb};
    constexpr UInt8 AdmissionCheck[] = {
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x90, 0x78, 0x0a, 0, 0, 0x84, 0xc0, 0x0f, 0x85, 0x72, 0x01, 0, 0,
    };
    constexpr UInt8 RetryCheck[] = {
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x90, 0x78, 0x0a, 0, 0, 0x84, 0xc0, 0x0f, 0x84, 0x12, 0xff, 0xff, 0xff,
    };
    constexpr UInt8 UnlockAndPause[] = {
        0x4c, 0x8b, 0xb3, 0xc0, 0x05, 0, 0, 0x49, 0x8b, 0x06, 0x4c, 0x89, 0xf7, 0x4c, 0x89, 0xfe, 0x31, 0xd2,
        0xff, 0x90, 0x58, 0x08, 0, 0, 0x4c, 0x89, 0xf7, 0xe8, 0x10, 0xcd, 0xff, 0xff, 0x49, 0x8b, 0xbe, 0x88,
        0, 0, 0, 0xe8, 0x64, 0x8b, 0x1b, 0xeb, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x90, 0x80, 0x0a, 0, 0,
    };
    constexpr UInt8 ConsumeDescriptor[] = {
        0x4a, 0x8d, 0x04, 0x6d, 0, 0, 0, 0, 0x4c, 0x01, 0xe8, 0x41, 0x8b, 0x34, 0xc6, 0x41, 0x8b, 0x54, 0xc6, 0x04,
        0x49, 0x8b, 0x4c, 0xc6, 0x08, 0x4d, 0x8b, 0x44, 0xc6, 0x10, 0x48, 0x89, 0xdf, 0xe8, 0x06, 0x01, 0, 0,
    };
    constexpr UInt8 Reacquire[] = {
        0x4c, 0x8b, 0xb3, 0xc0, 0x05, 0, 0, 0x4d, 0x8d, 0xa6, 0x90, 0, 0, 0, 0x4c, 0x89, 0xe7, 0xe8, 0x5c, 0x8c,
        0x1b, 0xeb, 0x49, 0x8b, 0xbe, 0x88, 0, 0, 0, 0xe8, 0x30, 0x8b, 0x1b, 0xeb, 0x4c, 0x89, 0xe7, 0xe8, 0x42,
        0x8c, 0x1b, 0xeb, 0x4c, 0x89, 0xf7, 0xe8, 0xb4, 0xcc, 0xff, 0xff,
    };
    constexpr UInt8 SkipOnError[] = {
        0x44, 0x8b, 0x83, 0x10, 0x06, 0, 0, 0x45, 0x85, 0xc0, 0x0f, 0x85, 0xb6, 0x01, 0, 0,
    };
    const auto submit = sym(patcher, id, base, size, Submit);
    const auto submitOne = sym(patcher, id, base, size, SubmitOne);
    const auto canSubmit = sym(patcher, id, base, size, CanSubmit);
    const auto pause = sym(patcher, id, base, size, Pause);
    if (!ready() || !submit || !submitOne || !matches(canSubmit, base, size, CanSubmitEntry) ||
        !matches(pause, base, size, PauseEntry) || !matches(submit + 0x168, base, size, AdmissionCheck) ||
        !matches(submit + 0x1ba, base, size, UnlockAndPause) || !matches(submit + 0x1f2, base, size, Reacquire) ||
        !matches(submit + 0x294, base, size, RetryCheck) || !matches(submit + 0x2ee, base, size, ConsumeDescriptor) ||
        !matches(submitOne + 0x2b, base, size, SkipOnError) || submitOne != submit + 0x41a)
        return false;

    KernelPatcher::RouteRequest requests[] = {
        {CanSubmit, canSubmitClient, originalCanSubmit},
        {Pause, pauseClientSubmit, originalPauseSubmit},
    };
    if (!patcher.routeMultipleShort(id, requests, arrsize(requests), base, size))
        return false;
    canSubmitTarget = canSubmit;
    pauseSubmitTarget = pause;
    canSubmitReturn = submit + 0x174;
    retryCanSubmitReturn = submit + 0x2a0;
    pauseSubmitReturn = submit + 0x1ba + sizeof(UnlockAndPause);
    __atomic_store_n(&clientAdmissionReady, true, __ATOMIC_RELEASE);
    return true;
}

bool routeGartAddress(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace RenoirSdmaHooks::Detail;
    constexpr char Deallocate[] = "__ZN27AMDRadeonX5000_AMDAccelTask10deallocateEPK16IOAccelMemoryMapy";
    constexpr char Assign[] = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap23assignGPUVirtualAddressEy";
    constexpr char AcceleratorVtable[] = "__ZTV37AMDRadeonX5000_AMDGraphicsAccelerator";
    constexpr char Vega10Vtable[] = "__ZTV43AMDRadeonX5000_AMDVega10GraphicsAccelerator";
    constexpr char CommandQueueVtable[] = "__ZTV35AMDRadeonX5000_AMDAccelCommandQueue";
    constexpr char AmdMapTable[] = "__ZTV32AMDRadeonX5000_AMDAccelMemoryMap";
    constexpr char AmdMapFree[] = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap4freeEv";
    constexpr char AcceleratorStop[] = "__ZN37AMDRadeonX5000_AMDGraphicsAccelerator4stopEP9IOService";
    constexpr UInt8 AcceleratorStopEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
        0x53, 0x48, 0x83, 0xec, 0x38, 0x49, 0x89, 0xf5, 0x48, 0x89, 0xfb,
    };
    constexpr UInt8 StopEventOwner[] = {
        0x48, 0x83, 0xbb, 0x80, 0x03, 0x00, 0x00, 0x00, 0x74, 0x20,
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x90, 0x70, 0x08, 0x00, 0x00,
    };
    constexpr UInt8 AmdMapFreeBody[] = {
        0x55, 0x48, 0x89, 0xe5, 0x31, 0xc0, 0x48, 0x89, 0x87, 0x18, 0x01, 0x00, 0x00,
        0x48, 0x89, 0x87, 0x20, 0x01, 0x00, 0x00, 0x48, 0x89, 0x87, 0x28, 0x01, 0x00, 0x00,
        0x48, 0x8b, 0x05, 0xa2, 0x9d, 0x1e, 0x00, 0x5d, 0xff, 0xa0, 0xa0, 0x00, 0x00, 0x00,
    };
    constexpr UInt8 DeallocateEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xd3,
                                          0x80, 0xbf, 0x68, 0x02, 0x00, 0x00, 0x01, 0x75, 0x14};
    constexpr UInt8 GartAllocator[] = {
        0x4c, 0x8b, 0xb7, 0x58, 0x02, 0x00, 0x00, 0x48, 0x8b, 0x06, 0x48, 0x89, 0xf7, 0xff, 0x90,
        0x68, 0x01, 0x00, 0x00, 0x49, 0x8b, 0x0e, 0x48, 0x8b, 0x89, 0x28, 0x01, 0x00, 0x00,
        0x4c, 0x89, 0xf7, 0x48, 0x89, 0xde, 0x48, 0x89, 0xc2,
    };
    constexpr UInt8 AssignEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x8b, 0x5f, 0x10, 0xf6, 0xc3,
                                     0x01, 0x75, 0x26, 0x48, 0x89, 0xf8, 0x48, 0x89, 0xb7, 0x98, 0x00,
                                     0x00, 0x00};
    const auto deallocate = sym(patcher, id, base, size, Deallocate);
    const auto assign = sym(patcher, id, base, size, Assign);
    const auto table = sym(patcher, id, base, size, AcceleratorVtable);
    const auto vega10 = sym(patcher, id, base, size, Vega10Vtable);
    const auto queueTable = sym(patcher, id, base, size, CommandQueueVtable);
    constexpr size_t AddressPoint = 2 * sizeof(mach_vm_address_t);
    constexpr size_t DidLock = 0x850 / sizeof(mach_vm_address_t);
    constexpr size_t WillUnlock = 0x858 / sizeof(mach_vm_address_t);
    if (!matches(deallocate, base, size, DeallocateEntry) ||
        !matches(deallocate + 0x27, base, size, GartAllocator) || !matches(assign, base, size, AssignEntry) ||
        !inImage(table, base, size, AddressPoint + 0x860) ||
        !inImage(vega10, base, size, AddressPoint + 0x860))
        return false;
    const auto *baseMethods = reinterpret_cast<const mach_vm_address_t *>(table + AddressPoint);
    const auto *vegaMethods = reinterpret_cast<const mach_vm_address_t *>(vega10 + AddressPoint);
    if (!baseMethods[DidLock] || !baseMethods[WillUnlock] ||
        vegaMethods[DidLock] != baseMethods[DidLock] || vegaMethods[WillUnlock] != baseMethods[WillUnlock])
        return false;

    KernelPatcher::RouteRequest requests[] = {
        {Deallocate, Detail::deallocateGartAddress, Detail::originalDeallocate},
        {Assign, Detail::assignAddress, Detail::originalAssignAddress},
    };
    if (!patcher.routeMultipleShort(id, requests, arrsize(requests), base, size))
        return false;
    const auto stop = sym(patcher, id, base, size, AcceleratorStop);
    if (__atomic_load_n(&Detail::routesReady, __ATOMIC_ACQUIRE) &&
        matches(stop, base, size, AcceleratorStopEntry) && matches(stop + 0xc5, base, size, StopEventOwner)) {
        KernelPatcher::RouteRequest stopRoute{AcceleratorStop, Detail::acceleratorStop, Detail::originalAcceleratorStop};
        patcher.routeMultipleShort(id, &stopRoute, 1, base, size);
        patcher.clearError();
    }
    const auto amdMap = sym(patcher, id, base, size, AmdMapTable);
    const auto amdFree = sym(patcher, id, base, size, AmdMapFree);
    if (__atomic_load_n(&Detail::standalonePteRoutesReady, __ATOMIC_ACQUIRE) &&
        matches(amdFree, base, size, AmdMapFreeBody) &&
        inImage(amdMap, base, size, AddressPoint + 0x90 + sizeof(mach_vm_address_t))) {
        const auto *methods = reinterpret_cast<const mach_vm_address_t *>(amdMap + AddressPoint);
        const auto *super = *reinterpret_cast<const mach_vm_address_t *const *>(amdFree + 0x22 + 0x1e9da2);
        if (super && super[0xa0 / sizeof(*super)] == Detail::nativeMapFreeAddress &&
            methods[0x58 / sizeof(*methods)] == Detail::nativeTaggedReleaseAddress &&
            methods[0x90 / sizeof(*methods)] == amdFree) {
            KernelPatcher::RouteRequest mapFreeRoute{AmdMapFree, Detail::freeAmdMap, Detail::originalFreeAmdMap};
            if (patcher.routeMultipleShort(id, &mapFreeRoute, 1, base, size))
                __atomic_store_n(&Detail::amdMapVtable, amdMap + AddressPoint, __ATOMIC_RELEASE);
        }
        patcher.clearError();
    }
    __atomic_store_n(&Detail::x5000AcceleratorVtable, vega10 + AddressPoint, __ATOMIC_RELEASE);
    if (inImage(queueTable, base, size, 0xa80 + 3 * sizeof(mach_vm_address_t)))
        __atomic_store_n(&Detail::x5000CommandQueueVtable, queueTable + 2 * sizeof(mach_vm_address_t), __ATOMIC_RELEASE);
    __atomic_store_n(&Detail::gartAddressRoutesReady, true, __ATOMIC_RELEASE);
    return true;
}

bool routeDirectAdmission(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace Detail;
    using namespace RenoirSdmaHooks::Detail;
    constexpr char BeginBatch[] = "__ZN35AMDRadeonX5000_AMDAtomicBlitManager20startBatchSubmissionEy";
    constexpr char EndBatch[] = "__ZN35AMDRadeonX5000_AMDAtomicBlitManager18endBatchSubmissionEy";
    constexpr UInt8 BeginBatchBody[] = {
        0x55, 0x48, 0x89, 0xe5, 0xc6, 0x47, 0x28, 0x01, 0x48, 0x89, 0x77, 0x20, 0x5d, 0xc3,
    };
    constexpr UInt8 EndBatchEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x80, 0x7f, 0x29, 0x01, 0x75, 0x15,
    };
    constexpr UInt8 EndBatchPublish[] = {
        0x48, 0x8b, 0x7b, 0x18, 0x48, 0x8b, 0x73, 0x20, 0x48, 0x8b, 0x07, 0xff, 0x90, 0x60, 0x01, 0x00, 0x00,
        0xc6, 0x43, 0x29, 0x00, 0xc6, 0x43, 0x28, 0x00,
    };
    constexpr char GetBuffer[] =
        "__ZN35AMDRadeonX5000_AMDAtomicBlitManager16GetCommandBufferERNS_17CommandBufferInfoE11_UBM_ENGINEPK11ABM_OPTIONS";
    constexpr UInt8 BufferEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x38,
        0x4c, 0x8b, 0x69, 0x50,
    };
    constexpr UInt8 ClaimPoolBuffer[] = {0xff, 0x90, 0x20, 0x01, 0x00, 0x00, 0x48, 0x85, 0xc0};
    constexpr UInt8 BlitEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec,
    };
    constexpr UInt8 ClaimBlitBuffer[] = {0xff, 0x90, 0x88, 0x01, 0x00, 0x00, 0x84, 0xc0};
    const auto beginBatch = sym(patcher, id, base, size, BeginBatch);
    const auto endBatch = sym(patcher, id, base, size, EndBatch);
    const auto getBuffer = sym(patcher, id, base, size, GetBuffer);
    const auto table = sym(patcher, id, base, size, "__ZTV35AMDRadeonX5000_AMDAtomicBlitManager");
    constexpr size_t ClaimSlot = 2 * sizeof(mach_vm_address_t) + 0x188;
    if (!matches(beginBatch, base, size, BeginBatchBody) ||
        !matches(endBatch, base, size, EndBatchEntry) ||
        !matches(endBatch + sizeof(EndBatchEntry), base, size, EndBatchPublish) ||
        !matches(getBuffer, base, size, BufferEntry) ||
        !matches(getBuffer + 0xd5, base, size, ClaimPoolBuffer) ||
        !matches(getBuffer + 0x117, base, size, ClaimPoolBuffer) ||
        !inImage(table, base, size, ClaimSlot + sizeof(mach_vm_address_t)) ||
        *reinterpret_cast<const mach_vm_address_t *>(table + ClaimSlot) != getBuffer)
        return false;

    KernelPatcher::RouteRequest routes[] = {
        {GetBuffer, getBlitBuffer, originalGetBlitBuffer},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager7doClearEP14_UBM_CLEARINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Clear>, originalBlit[static_cast<size_t>(BlitOperation::Clear)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager11doAAResolveEP18_UBM_AARESOLVEINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Resolve>, originalBlit[static_cast<size_t>(BlitOperation::Resolve)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager24doWaitForVLineAndStretchEP16_UBM_STRETCHINFOPK11ABM_OPTIONSPK30AMDRadeonX5000_AMDAccelSurfaceRK26_AMDSurfaceSwapSyncOptions",
         blitVLine, originalVLineBlit},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager9doStretchEP16_UBM_STRETCHINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Stretch>, originalBlit[static_cast<size_t>(BlitOperation::Stretch)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager8doExpandEP15_UBM_EXPANDINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Expand>, originalBlit[static_cast<size_t>(BlitOperation::Expand)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager10doCompressEP17_UBM_COMPRESSINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Compress>, originalBlit[static_cast<size_t>(BlitOperation::Compress)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager8doMemsetEP15_UBM_MEMSETINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Memset>, originalBlit[static_cast<size_t>(BlitOperation::Memset)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager8doMemcpyEP15_UBM_MEMCPYINFOP11ABM_OPTIONS",
         blit<BlitOperation::Memcpy>, originalBlit[static_cast<size_t>(BlitOperation::Memcpy)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager13doSurfaceCopyEP20_UBM_SURFACECOPYINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Copy>, originalBlit[static_cast<size_t>(BlitOperation::Copy)]},
        {"__ZN35AMDRadeonX5000_AMDAtomicBlitManager18doMetadataRetilingEP25_UBM_METADATARETILINGINFOPK11ABM_OPTIONS",
         blit<BlitOperation::Retile>, originalBlit[static_cast<size_t>(BlitOperation::Retile)]},
    };
    constexpr size_t claimOffsets[] = {0xd0, 0xbe, 0xc9, 0xd2, 0xc2, 0xbe, 0x86, 0x86, 0xc3, 0xa6};
    static_assert(arrsize(routes) == 1 + arrsize(claimOffsets));
    for (size_t index = 0; index < arrsize(claimOffsets); ++index) {
        const auto address = sym(patcher, id, base, size, routes[index + 1].symbol);
        if (!matches(address, base, size, BlitEntry) ||
            !matches(address + claimOffsets[index], base, size, ClaimBlitBuffer))
            return false;
    }
    constexpr char TptInit[] =
        "__ZN28AMDRadeonX5000_AMDTPTManager4initEP37AMDRadeonX5000_AMDGraphicsAccelerator";
    constexpr char EngineInit[] =
        "__ZN26AMDRadeonX5000_AMDHWEngine4initEP30AMDRadeonX5000_IAMDHWInterface20_eAMD_HW_ENGINE_TYPE";
    constexpr UInt8 TptOwners[] = {
        0x48, 0x89, 0x77, 0x30, 0x48, 0x8b, 0xbe, 0x38, 0x1a, 0x00, 0x00, 0x48, 0x89, 0x7b, 0x18,
    };
    constexpr UInt8 EngineOwner[] = {
        0x4c, 0x89, 0x73, 0x18, 0x49, 0x8b, 0x06, 0x4c, 0x89, 0xf7, 0xff, 0x90, 0xc8, 0x02, 0x00, 0x00,
    };
    constexpr UInt8 DrmPoolClaim[] = {
        0x49, 0x8b, 0x7d, 0x10, 0x48, 0x8b, 0x07, 0xbe, 0x00, 0x00, 0x02, 0x00, 0xff, 0x90, 0x20, 0x01, 0x00, 0x00,
    };
    constexpr UInt8 EnginePoolClaim[] = {
        0x49, 0x8b, 0x04, 0x24, 0x4c, 0x89, 0xe7, 0xbe, 0x00, 0x00, 0x02, 0x00, 0xff, 0x90, 0x20, 0x01, 0x00, 0x00,
    };
    constexpr UInt8 TexturePublish[] = {0xff, 0x90, 0x20, 0x01, 0x00, 0x00, 0x85, 0xc0};
    KernelPatcher::RouteRequest otherProducers[] = {
        {"__ZN31AMDRadeonX5000_AMDAccelResource21pageTextureWithMemcpyEbP16IOAccelMemoryMapS1_P15IOAccelChannel2",
         pageTexture<TextureCopy::Memcpy>, originalPageTexture[static_cast<size_t>(TextureCopy::Memcpy)]},
        {"__ZN31AMDRadeonX5000_AMDAccelResource30pageTextureWithMemcpyNoVendBufEbP16IOAccelMemoryMapS1_P15IOAccelChannel2",
         pageTexture<TextureCopy::MemcpyNoVendBuf>, originalPageTexture[static_cast<size_t>(TextureCopy::MemcpyNoVendBuf)]},
        {"__ZN31AMDRadeonX5000_AMDAccelResource26pageTextureWithSurfaceCopyEbP16IOAccelMemoryMapS1_P15IOAccelChannel2",
         pageTexture<TextureCopy::SurfaceCopy>, originalPageTexture[static_cast<size_t>(TextureCopy::SurfaceCopy)]},
        {"__ZN31AMDRadeonX5000_AMDAccelResource22pageTextureWithStretchEbP16IOAccelMemoryMapS1_P15IOAccelChannel2",
         pageTexture<TextureCopy::Stretch>, originalPageTexture[static_cast<size_t>(TextureCopy::Stretch)]},
        {"__ZN31AMDRadeonX5000_AMDAccelResource31pageTextureWithStretchNoVendBufEbP16IOAccelMemoryMapS1_P15IOAccelChannel2",
         pageTexture<TextureCopy::StretchNoVendBuf>, originalPageTexture[static_cast<size_t>(TextureCopy::StretchNoVendBuf)]},
        {"__ZN31AMDRadeonX5000_AMDAccelResource23pageTextureDepthStencilEbP16IOAccelMemoryMapS1_P15IOAccelChannel2",
         pageTexture<TextureCopy::DepthStencil>, originalPageTexture[static_cast<size_t>(TextureCopy::DepthStencil)]},
        {"__ZN28AMDRadeonX5000_AMDTPTManager14doDRMDMAMemcpyEP16sDTCParametersInP17sDTCParametersOutP13_AMDTPTMemoryS5_P11_DRMDMA_AES",
         drmCopy, originalDrmCopy},
        {"__ZN29AMDRadeonX5000_AMDDMAHWEngine8doMemcpyEyyjP11_DRMDMA_AES",
         engineCopy, originalEngineCopy},
    };
    constexpr size_t texturePublishOffsets[] = {0x38a, 0x34c, 0x44a, 0x3cc, 0x350, 0x3ad};
    static_assert(arrsize(otherProducers) == arrsize(texturePublishOffsets) + 2);
    constexpr UInt8 ProducerEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
                                        0x41, 0x55, 0x41, 0x54, 0x53};
    for (size_t index = 0; index < arrsize(texturePublishOffsets); ++index) {
        const auto address = sym(patcher, id, base, size, otherProducers[index].symbol);
        if (!matches(address, base, size, ProducerEntry) ||
            !matches(address + texturePublishOffsets[index], base, size, TexturePublish))
            return false;
    }

    const auto tptInit = sym(patcher, id, base, size, TptInit);
    const auto engineInit = sym(patcher, id, base, size, EngineInit);
    const auto drm = sym(patcher, id, base, size, otherProducers[arrsize(texturePublishOffsets)].symbol);
    const auto dma = sym(patcher, id, base, size, otherProducers[arrsize(texturePublishOffsets) + 1].symbol);
    if (!matches(tptInit + 0x14, base, size, TptOwners) ||
        !matches(engineInit + 0xb5, base, size, EngineOwner) ||
        !matches(drm, base, size, ProducerEntry) || !matches(drm + 0x12e, base, size, DrmPoolClaim) ||
        !matches(dma, base, size, ProducerEntry) || !matches(dma + 0xc6, base, size, EnginePoolClaim))
        return false;

    KernelPatcher::RouteRequest batchRoutes[] = {
        {BeginBatch, beginBlitBatch, originalBeginBlitBatch},
        {EndBatch, endBlitBatch, originalEndBlitBatch},
    };
    if (!patcher.routeMultipleShort(id, batchRoutes, base, size))
        return false;
    if (!patcher.routeMultiple(id, routes, base, size) ||
        !patcher.routeMultiple(id, otherProducers, base, size))
        return false;
    __atomic_store_n(&directAdmissionReady, true, __ATOMIC_RELEASE);
    return true;
}

bool routeSdmaResources(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace RenoirSdmaHooks::Detail;
    constexpr char PrepareInvalidate[] =
        "__ZN25AMDRadeonX5000_AMDGFX9VMM26prepareVMInvalidateRequestEP25AMD_VM_INVALIDATE_REQUESTPK22AMD_VM_INVALIDATE_INFOb";
    constexpr UInt8 InvalidateHubTable[] = {
        0x8b, 0x02, 0x44, 0x8b, 0x62, 0x04, 0x48, 0x69, 0xc0, 0x58, 0x03, 0x00, 0x00,
        0x4c, 0x8d, 0x2c, 0x07, 0x49, 0x81, 0xc5, 0x58, 0x0b, 0x00, 0x00,
    };
    constexpr UInt8 InvalidateRangeRegisters[] = {
        0x49, 0x8d, 0x4d, 0x78, 0x49, 0x83, 0xc5, 0x64, 0x80, 0x7d, 0xd4, 0x00, 0x4c, 0x0f, 0x45, 0xe9,
        0x41, 0x8b, 0x8d, 0xf0, 0x01, 0x00, 0x00, 0x89, 0x4b, 0x30,
        0x41, 0x8b, 0x8d, 0xf4, 0x01, 0x00, 0x00, 0x89, 0x4b, 0x38,
    };
    constexpr UInt8 InvalidateResponseRegisters[] = {
        0x41, 0x8b, 0x8d, 0xf8, 0x01, 0x00, 0x00, 0x89, 0x4b, 0x40, 0x89, 0x43, 0x44,
        0x41, 0x8b, 0x85, 0xfc, 0x01, 0x00, 0x00, 0x89, 0x43, 0x48,
    };
    constexpr char Unmap[] = "__ZN29AMDRadeonX5000_AMDHWVMContext7unmapVAEyy";
    constexpr char FreeBlock[] = "__ZN23AMDRadeonX5000_AMDHWVMM11freeVMBlockEP16GLKMemoryElement";
    constexpr char ContextFreeBlock[] = "__ZN29AMDRadeonX5000_AMDHWVMContext11freeVmBlockEP16GLKMemoryElement";
    constexpr char ReleaseContext[] = "__ZN23AMDRadeonX5000_AMDHWVMM16releaseVMContextEP30AMDRadeonX5000_IAMDHWVMContext";
    constexpr char ReleaseVmid[] = "__ZN23AMDRadeonX5000_AMDHWVMM11releaseVMIDEP30AMDRadeonX5000_IAMDHWVMContext";
    constexpr char WaitVmid[] = "__ZN23AMDRadeonX5000_AMDHWVMM11waitForVMIDE16eAMD_VM_HUB_TYPEP30AMDRadeonX5000_IAMDHWVMContext";
    constexpr char AssignVmid[] = "__ZN23AMDRadeonX5000_AMDHWVMM10assignVMIDEP30AMDRadeonX5000_IAMDHWVMContextRjP30AMDRadeonX5000_AMDAccelChannelPP12IOAccelEventPb";
    constexpr char VmmInit[] = "__ZN23AMDRadeonX5000_AMDHWVMM4initEP30AMDRadeonX5000_IAMDHWInterfacej";
    constexpr char VmmVtable[] = "__ZTV25AMDRadeonX5000_AMDGFX9VMM";
    constexpr UInt8 UnmapAperture[] = {
        0x48, 0x39, 0xb7, 0x80, 0x00, 0x00, 0x00, 0x0f, 0x87, 0xd0, 0x00, 0x00, 0x00,
    };
    constexpr UInt8 UnmapWalk[] = {
        0x48, 0x8d, 0xb3, 0x98, 0x00, 0x00, 0x00, 0x4d, 0x89, 0xf9, 0x4c, 0x2b, 0x8b, 0x80, 0x00, 0x00, 0x00,
    };
    constexpr UInt8 BlockEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50,
                                     0x48, 0x83, 0x7f, 0x78, 0x00, 0x74, 0x32};
    constexpr UInt8 ContextReleaseEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x85, 0xf6,
                                              0x74, 0x65, 0x48, 0x89, 0xf3, 0x49, 0x89, 0xfe};
    constexpr UInt8 VmidReleaseEntry[] = {0x8b, 0x97, 0x9c, 0x0a, 0x00, 0x00, 0x85, 0xd2, 0x74, 0x4d,
                                           0x55, 0x48, 0x89, 0xe5};
    constexpr UInt8 CloseReleasesVmid[] = {0x49, 0x8b, 0x06, 0x4c, 0x89, 0xf7, 0x48, 0x89, 0xde,
                                            0xff, 0x90, 0x88, 0x01, 0x00, 0x00};
    constexpr UInt8 BlockCall[] = {
        0x49, 0x8b, 0x7e, 0x18, 0x48, 0x8b, 0x07, 0x48, 0x89, 0xde, 0xff, 0x90, 0x58, 0x01,
        0x00, 0x00, 0x31, 0xc0, 0x48, 0x89, 0x03, 0x48, 0x89, 0x43, 0x08,
    };
    constexpr UInt8 BoundsInit[] = {
        0x48, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x48, 0x89, 0x83, 0x90, 0x0a, 0x00, 0x00,
    };
    constexpr UInt8 WaitEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x89, 0xf0, 0x44,
        0x8b, 0xb4, 0x82, 0x18, 0x01, 0x00, 0x00, 0x45, 0x85, 0xf6, 0x75, 0x6b,
    };
    constexpr UInt8 WaitSelector[] = {
        0x8b, 0x8b, 0x90, 0x0a, 0x00, 0x00, 0x8b, 0xb3, 0x94, 0x0a, 0x00, 0x00, 0x45, 0x31, 0xf6, 0x39,
        0xf1, 0x77, 0x58, 0x4c, 0x8d, 0x8b, 0x90, 0x00, 0x00, 0x00, 0x31, 0xff, 0x4c, 0x8d, 0x04, 0x80,
        0x49, 0xc1, 0xe0, 0x08, 0x4d, 0x01, 0xc8, 0x45, 0x31, 0xf6, 0x41, 0x89, 0xc9, 0x4f, 0x8d, 0x0c,
        0x89, 0x49, 0xc1, 0xe1, 0x04, 0x4f, 0x8b, 0x14, 0x01, 0x4d, 0x85, 0xd2, 0x74, 0x2a, 0x4c, 0x3b,
        0x93, 0x38, 0x0b, 0x00, 0x00, 0x74, 0x19, 0x4d, 0x01, 0xc1, 0x44, 0x8b, 0x93, 0x98, 0x0a, 0x00,
        0x00, 0x45, 0x2b, 0x51, 0x48, 0x44, 0x39, 0xd7, 0x44, 0x0f, 0x46, 0xf1, 0x41, 0x0f, 0x46, 0xfa,
        0xff, 0xc1, 0x39, 0xf1, 0x76, 0xc4, 0xeb, 0x03, 0x41, 0x89, 0xce,
    };
    constexpr UInt8 WaitVictim[] = {
        0x4c, 0x8d, 0x3c, 0x01, 0x49, 0x81, 0xc7, 0x90, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x7b, 0x20, 0x49,
        0x83, 0xc7, 0x08, 0x48, 0x8b, 0x07, 0x4c, 0x89, 0xfe, 0xff, 0x90, 0x90, 0x01, 0x00, 0x00, 0x84,
        0xc0, 0x75, 0x10, 0x48, 0x8b, 0x7b, 0x20, 0x48, 0x8b, 0x07, 0x4c, 0x89, 0xfe, 0xff, 0x90, 0x88,
        0x01, 0x00, 0x00,
    };
    constexpr UInt8 AssignEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xec, 0x48,
    };
    constexpr UInt8 AssignSelector[] = {
        0x47, 0x8b, 0xb4, 0xa6, 0x18, 0x01, 0x00, 0x00, 0x44, 0x89, 0x33, 0x45, 0x85, 0xf6, 0x75, 0x72,
        0x49, 0x8b, 0x0f, 0x4c, 0x89, 0xff, 0x89, 0x45, 0xcc, 0x89, 0xc6, 0x48, 0x8b, 0x55, 0xd0, 0xff,
        0x91, 0x70, 0x01, 0x00, 0x00,
    };
    constexpr UInt8 AssignReplace[] = {
        0x49, 0x81, 0xc0, 0x90, 0x00, 0x00, 0x00, 0x4a, 0x8b, 0x3c, 0x07, 0x48, 0x85, 0xff, 0x74, 0x10,
        0x42, 0xc7, 0x84, 0xa7, 0x18, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8b, 0x13, 0x89, 0xd0,
        0x48, 0x01, 0xf1, 0x48, 0x8d, 0x14, 0x92, 0x48, 0xc1, 0xe2, 0x04, 0x48, 0x8b, 0x75, 0xd0, 0x48,
        0x89, 0x34, 0x0a, 0x42, 0x89, 0x84, 0xa6, 0x18, 0x01, 0x00, 0x00,
    };
    const auto prepareInvalidate = sym(patcher, id, base, size, PrepareInvalidate);
    const auto unmap = sym(patcher, id, base, size, Unmap);
    const auto contextTable = sym(patcher, id, base, size, "__ZTV29AMDRadeonX5000_AMDHWVMContext");
    const auto freeBlock = sym(patcher, id, base, size, FreeBlock);
    const auto contextFreeBlock = sym(patcher, id, base, size, ContextFreeBlock);
    const auto releaseContext = sym(patcher, id, base, size, ReleaseContext);
    const auto releaseVmid = sym(patcher, id, base, size, ReleaseVmid);
    const auto waitVmid = sym(patcher, id, base, size, WaitVmid);
    const auto assignVmid = sym(patcher, id, base, size, AssignVmid);
    const auto init = sym(patcher, id, base, size, VmmInit);
    const auto vtable = sym(patcher, id, base, size, VmmVtable);
    constexpr size_t AddressPoint = 2 * sizeof(mach_vm_address_t);
    constexpr size_t UnmapSlot = AddressPoint + 0x128;
    if (!matches(prepareInvalidate + 0x1a, base, size, InvalidateHubTable) ||
        !matches(prepareInvalidate + 0xc3, base, size, InvalidateRangeRegisters) ||
        !matches(prepareInvalidate + 0x141, base, size, InvalidateResponseRegisters) ||
        !matches(unmap, base, size, UnmapAperture) || !matches(unmap + 0x41, base, size, UnmapWalk) ||
        !inImage(contextTable, base, size, UnmapSlot + sizeof(mach_vm_address_t)) ||
        *reinterpret_cast<const mach_vm_address_t *>(contextTable + UnmapSlot) != unmap ||
        !matches(freeBlock, base, size, BlockEntry) ||
        !matches(contextFreeBlock + 0x32, base, size, BlockCall) ||
        !matches(releaseContext, base, size, ContextReleaseEntry) ||
        !matches(releaseContext + 0x55, base, size, CloseReleasesVmid) ||
        !matches(releaseVmid, base, size, VmidReleaseEntry) ||
        !matches(init + 0xc5, base, size, BoundsInit) || !matches(waitVmid, base, size, WaitEntry) ||
        !matches(waitVmid + 0x1c, base, size, WaitSelector) || !matches(waitVmid + 0xb7, base, size, WaitVictim) ||
        !matches(assignVmid, base, size, AssignEntry) || !matches(assignVmid + 0x40, base, size, AssignSelector) ||
        !matches(assignVmid + 0x84, base, size, AssignReplace) ||
        !inImage(vtable, base, size, AddressPoint + 0x178 + sizeof(mach_vm_address_t)) ||
        *reinterpret_cast<const mach_vm_address_t *>(vtable + AddressPoint + 0x170) != waitVmid ||
        *reinterpret_cast<const mach_vm_address_t *>(vtable + AddressPoint + 0x178) != assignVmid)
        return false;

    KernelPatcher::RouteRequest requests[] = {
        {FreeBlock, Detail::freeVmBlock, Detail::originalFreeVmBlock},
        {ReleaseContext, Detail::releaseVmContext, Detail::originalReleaseContext},
        {ReleaseVmid, Detail::releaseVmid, Detail::originalReleaseVmid},
        {WaitVmid, Detail::waitForVmid, Detail::originalWaitForVmid},
        {AssignVmid, Detail::assignVmid, Detail::originalAssignVmid},
    };
    if (!patcher.routeMultipleShort(id, requests, arrsize(requests), base, size))
        return false;
    Detail::contextBlockFreeReturn = contextFreeBlock + 0x42;
    Detail::x5000VmmVtable = vtable + AddressPoint;
    Detail::x5000ContextVtable = contextTable + AddressPoint;
    const auto blockFence = sym(patcher, id, base, size, "__ZTV33AMDRadeonX5000_AMDAccelBlockFence");
    const auto blockFenceInit = sym(patcher, id, base, size,
        "__ZN33AMDRadeonX5000_AMDAccelBlockFence4initEP22IOGraphicsAccelerator2P17IOAccelSubmitter2P22IOAccelBlockFencePort2yy");
    const auto fenceReplay = sym(patcher, id, base, size,
        "__ZN30AMDRadeonX5000_AMDAccelChannel13replayBuffersEP11IOAccelTask");
    constexpr UInt8 FenceHardwareOwner[] = {
        0x48, 0x8b, 0x86, 0x38, 0x1a, 0x00, 0x00, 0x48, 0x89, 0x87, 0xe8, 0x00,
        0x00, 0x00, 0x48, 0xc7, 0x87, 0x00, 0x01, 0x00, 0x00, 0xff, 0xff, 0xff,
        0xff, 0x48, 0x8b, 0x86, 0xe0, 0x1f, 0x00, 0x00, 0x48, 0x89, 0x87, 0xe0,
        0x00, 0x00, 0x00,
    };
    constexpr UInt8 ReplayFenceArgument[] = {
        0x49, 0x8b, 0x84, 0x24, 0x38, 0x01, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74,
        0x26, 0x48, 0x89, 0x85, 0xf8, 0xfe, 0xff, 0xff, 0x0f, 0xb6, 0x83, 0xc5,
        0x05, 0x00, 0x00, 0xc1, 0xe0, 0x09, 0x8b, 0x8d, 0xb8, 0xfe, 0xff, 0xff,
        0xba, 0xff, 0xfd, 0xff, 0xff, 0x21, 0xd1, 0x09, 0xc1, 0x89, 0x8d, 0xb8,
        0xfe, 0xff, 0xff,
    };
    if (inImage(blockFence, base, size, AddressPoint + sizeof(mach_vm_address_t)) &&
        matches(blockFenceInit + 4, base, size, FenceHardwareOwner) &&
        matches(fenceReplay + 0x1db, base, size, ReplayFenceArgument))
        Detail::replayBlockFenceVtable = blockFence + AddressPoint;
    const auto taskTable = sym(patcher, id, base, size, "__ZTV27AMDRadeonX5000_AMDAccelTask");
    if (inImage(taskTable, base, size, AddressPoint + sizeof(mach_vm_address_t))) {
        Detail::replayTaskVtable = taskTable + AddressPoint;
        static constexpr UInt8 BufferReplay[] = {0x55, 0x48, 0x89, 0xe5, 0x31, 0xc0, 0x5d, 0xc3};
        static constexpr UInt8 UserQueueReplay[] = {0x55, 0x48, 0x89, 0xe5, 0xb0, 0x01, 0x5d, 0xc3};
        static constexpr struct {
            const char *table;
            const char *commit;
        } channels[Detail::ReplayChannelCount] = {
            {"__ZTV32AMDRadeonX5000_AMDGFX9PM4Channel",
             "__ZN32AMDRadeonX5000_AMDGFX9PM4Channel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO"},
            {"__ZTV33AMDRadeonX5000_AMDGFX9SDMAChannel",
             "__ZN33AMDRadeonX5000_AMDGFX9SDMAChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO"},
            {"__ZTV39AMDRadeonX5000_AMDGFX9PM4ComputeChannel",
             "__ZN39AMDRadeonX5000_AMDGFX9PM4ComputeChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO"},
        };
        for (size_t i = 0; i < arrsize(channels); ++i) {
            const auto channelTable = sym(patcher, id, base, size, channels[i].table);
            const auto commit = sym(patcher, id, base, size, channels[i].commit);
            if (!inImage(channelTable, base, size, AddressPoint + 0x2f8 + sizeof(mach_vm_address_t)))
                continue;
            const auto *table = reinterpret_cast<const mach_vm_address_t *>(channelTable + AddressPoint);
            const auto predicate = table[0x148 / sizeof(*table)];
            const auto &signature = i == Detail::ReplayCompute ? UserQueueReplay : BufferReplay;
            if (commit && table[0x2f8 / sizeof(*table)] == commit && matches(predicate, base, size, signature))
                Detail::replayChannels[i] = {table, predicate, commit};
        }
    }
    if (__atomic_load_n(&Detail::recoverRetirements, __ATOMIC_ACQUIRE) && Detail::replayChannels[Detail::ReplayCompute].table) {
        constexpr char QueueStamp[] = "__ZN27AMDRadeonX5000_AMDUserQueue20checkStampCompletionEv";
        constexpr char QueueAttached[] = "__ZNK27AMDRadeonX5000_AMDUserQueue10isAttachedEv";
        const auto stamp = sym(patcher, id, base, size, QueueStamp);
        const auto attached = sym(patcher, id, base, size, QueueAttached);
        constexpr char ReclaimSlot[] = "__ZN34AMDRadeonX5000_AMDUserQueueManager22completeToAddUserQueueEPPNS_12_QUEUE_ENTRYE";
        constexpr char ReclaimProcess[] = "__ZN34AMDRadeonX5000_AMDUserQueueManager20completeToAddProcessEPPNS_12_QUEUE_ENTRYE";
        const auto evict = sym(patcher, id, base, size, ReclaimSlot);
        const auto reclaimProcess = sym(patcher, id, base, size, ReclaimProcess);
        const auto reclaimIdle = sym(patcher, id, base, size,
            "__ZN34AMDRadeonX5000_AMDUserQueueManager22removeAllIdleUserQueueEv");
        const auto lookup = sym(patcher, id, base, size,
            "__ZN27AMDRadeonX5000_AMDAccelTask12getUserQueueEP30AMDRadeonX5000_AMDAccelChannel");
        const auto prepare = sym(patcher, id, base, size, "__ZN27AMDRadeonX5000_AMDUserQueue12prepareQueueEv");
        const auto addQueue = sym(patcher, id, base, size,
            "__ZN34AMDRadeonX5000_AMDUserQueueManager12addUserQueueEP27AMDRadeonX5000_AMDUserQueue");
        const auto allocateSlot = sym(patcher, id, base, size,
            "__ZN34AMDRadeonX5000_AMDUserQueueManager21initializeUQResourcesEPNS_12_QUEUE_ENTRYE");
        const auto attachQueue = sym(patcher, id, base, size,
            "__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager12addUserQueueEP27AMDRadeonX5000_AMDUserQueue");
        const auto replay = sym(patcher, id, base, size, "__ZN30AMDRadeonX5000_AMDAccelChannel13replayBuffersEP11IOAccelTask");
        const auto commit = Detail::replayChannels[Detail::ReplayCompute].commit;
        const auto ibTemplate = sym(patcher, id, base, size,
            "__ZN39AMDRadeonX5000_AMDGFX9PM4ComputeChannel36initializeIndirectCommandBufferFrameE20_eAMD_PM4_FRAME_TYPE");
        const auto stampTemplate = sym(patcher, id, base, size,
            "__ZN39AMDRadeonX5000_AMDGFX9PM4ComputeChannel24initializeTimestampFrameEv");
        const auto commitBlock = sym(patcher, id, base, size, "__ZN29AMDRadeonX5000_AMDCommandRing11commitBlockEj");
        const auto doorbell = sym(patcher, id, base, size, "__ZN27AMDRadeonX5000_AMDUserQueue14updateDoorbellEy");
        const auto queueTable = sym(patcher, id, base, size, "__ZTV27AMDRadeonX5000_AMDUserQueue");
        constexpr UInt8 StampCheck[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0xc0, 0, 0, 0, 0x8b, 0xb7, 0xc8, 0, 0, 0,
        };
        constexpr UInt8 AttachedCheck[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0xbf, 0x40, 1};
        constexpr UInt8 EvictChecks[] = {
            0xe8, 0xdc, 0x65, 0xfd, 0xff, 0x49, 0x8b, 0x3e, 0x84, 0xc0, 0x75, 0x56, 0xe8, 0xaa, 0x65, 0xfd, 0xff,
        };
        constexpr UInt8 ProcessChecks[] = {0xe8, 0xfa, 0x68, 0xfd, 0xff, 0x84, 0xc0, 0x74, 0x37};
        constexpr UInt8 IdleChecks[] = {0xe8, 0x2e, 0x65, 0xfd, 0xff, 0x84, 0xc0, 0x74, 0xd};
        constexpr UInt8 TaskQueueCache[] = {0x4c, 0x63, 0x66, 0x20, 0x4a, 0x8b, 0x84, 0xe7, 0x80, 6, 0, 0};
        constexpr UInt8 PreparedQueue[] = {0xb3, 1, 0x80, 0xbf, 0x18, 1, 0, 0, 0, 0xf, 0x85, 7, 1, 0, 0};
        constexpr UInt8 NativePrepareAdd[] = {0x49, 0x8b, 0xbe, 0x20, 1, 0, 0, 0x48, 0x8b, 7,
                                             0x4c, 0x89, 0xf6, 0xff, 0x90, 0x30, 1, 0, 0, 0x84, 0xc0};
        constexpr UInt8 NativeProcessFallback[] = {0xe8, 0x26, 2, 0, 0, 0x48, 0x8b, 0xbb, 0x80, 4, 0, 0};
        constexpr UInt8 NativeSlotFallback[] = {0xe8, 0xbf, 0xfe, 0xff, 0xff, 0x84, 0xc0, 0x74, 0x65};
        constexpr UInt8 NativePublishTimer[] = {
            0xc6, 0x83, 0xef, 4, 0, 0, 1, 0x48, 0x8b, 0xbb, 0x10, 5, 0, 0, 0x48, 0x8b, 7, 0xbe, 1, 0, 0, 0,
            0xff, 0x90, 0xd0, 1, 0, 0,
        };
        constexpr UInt8 ReplayQueue[] = {
            0xe8, 0x83, 0xd5, 2, 0, 0x49, 0x89, 0xc7, 0x48, 0x89, 0xc7, 0xe8, 0xae, 0x7c, 2, 0,
            0x4c, 0x89, 0xbd, 0xc0, 0xfe, 0xff, 0xff,
        };
        constexpr UInt8 FrameSize[] = {0x8b, 0xb7, 0xd8, 0, 0, 0, 0x4c, 0x89, 0xff, 0xe8, 0x57, 0x9f, 0xfc, 0xff};
        constexpr UInt8 IbReleaseMem[] = {
            0x48, 0xb8, 0, 0x49, 6, 0xc0, 0x14, 0x85, 3, 0, 0x49, 0x89, 0x86, 0xd4, 0, 0, 0,
        };
        constexpr UInt8 StampReleaseMem[] = {
            0x48, 0xb9, 0, 0x49, 6, 0xc0, 0x14, 0x85, 3, 0, 0x48, 0x89, 0x88, 0x38, 2, 0, 0,
        };
        constexpr UInt8 StampAddress[] = {0x49, 0x8b, 0x76, 8, 0x48, 0x8b, 0xb6, 0xf0, 0, 0, 0};
        constexpr UInt8 CommitAndPublish[] = {
            0x4c, 0x89, 0xff, 0xe8, 0xf9, 0x9c, 0xfc, 0xff, 0x49, 0x8b, 0x7e, 8, 0x49, 0x8b, 0x77, 0x58,
            0x48, 0x8b, 7, 0xff, 0x90, 0x20, 1, 0, 0,
        };
        constexpr UInt8 CommitBlock[] = {
            0x55, 0x48, 0x89, 0xe5, 0x89, 0xf1, 3, 0x77, 0x54, 0x31, 0xc0, 0x3b, 0x77, 0x30, 0xf, 0x42, 0xc6,
            0x89, 0x47, 0x54, 0x48, 1, 0x4f, 0x58,
        };
        constexpr UInt8 DoorbellStore[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 8, 1, 0, 0, 0x48, 0x89, 0x30, 0x48, 0x8b, 0x87, 0xd0, 0, 0, 0,
            0x48, 0x89, 0x30,
        };
        KernelPatcher::RouteRequest holdQueue[] = {
            {QueueStamp, Detail::checkQueueStamp, Detail::originalCheckQueueStamp},
            {QueueAttached, Detail::queueAttached, Detail::originalQueueAttached},
            {ReclaimSlot, Detail::reclaimForCompute<Detail::originalReclaimQueue>, Detail::originalReclaimQueue},
            {ReclaimProcess, Detail::reclaimForCompute<Detail::originalReclaimProcess>, Detail::originalReclaimProcess},
        };
        if (stamp && attached && evict && reclaimProcess && reclaimIdle && lookup && prepare && replay &&
            inImage(queueTable, base, size, AddressPoint + 0x120 + sizeof(mach_vm_address_t)) &&
            *reinterpret_cast<const mach_vm_address_t *>(queueTable + AddressPoint + 0x120) == doorbell &&
            matches(stamp, base, size, StampCheck) && matches(attached, base, size, AttachedCheck) &&
            matches(evict + 0x3f, base, size, EvictChecks) &&
            matches(reclaimProcess + 0x89, base, size, ProcessChecks) &&
            matches(reclaimIdle + 0x23, base, size, IdleChecks) &&
            matches(lookup + 0xb, base, size, TaskQueueCache) &&
            matches(prepare + 0xb, base, size, PreparedQueue) &&
            matches(prepare + 0x9f, base, size, NativePrepareAdd) &&
            matches(addQueue + 0xcd, base, size, NativeProcessFallback) &&
            matches(allocateSlot + 0x26, base, size, NativeSlotFallback) &&
            matches(attachQueue + 0x2a, base, size, NativePublishTimer) &&
            matches(replay + 0x1c4, base, size, ReplayQueue) &&
            matches(ibTemplate + 0x12a, base, size, IbReleaseMem) &&
            matches(stampTemplate + 0x24, base, size, StampReleaseMem) &&
            matches(commit + 0x23, base, size, FrameSize) &&
            matches(commit + 0x262, base, size, StampAddress) &&
            matches(commit + 0x299, base, size, CommitAndPublish) &&
            matches(commitBlock, base, size, CommitBlock) && matches(doorbell, base, size, DoorbellStore)) {
            Detail::queueEvictionAttachedReturn = evict + 0x50;
            if (patcher.routeMultipleShort(id, holdQueue, arrsize(holdQueue), base, size)) {
                Detail::getComputeQueue = reinterpret_cast<Detail::GetComputeQueue>(lookup);
                Detail::prepareComputeQueue = reinterpret_cast<Detail::PrepareMapping>(prepare);
                __atomic_store_n(&Detail::computeReplayBound, true, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&Detail::sdmaResourcesReady, true, __ATOMIC_RELEASE);
    RenoirSdmaHooks::routeX5000(patcher, id, base, size,
                               __atomic_load_n(&Detail::recoverRetirements, __ATOMIC_ACQUIRE) != nullptr);
    return true;
}

} // namespace RenoirDmaUnwire
