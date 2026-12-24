#include <Headers/kern_api.hpp>
#include <IOKit/IOService.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>

#include "GfxWakeSync.hpp"
#include "QueueOwnership.hpp"
#include "HiqLifetime.hpp"
#include "DispatchOwnership.hpp"
#include "ComputeObservation.hpp"
#include "RenoirDpm.hpp"
#include "RenoirDmaUnwire.hpp"
unsigned RenoirAdmission::state;
#include "RenoirMode2.hpp"
#include "RenoirMode2EngineStop.hpp"
#include "RenoirResetEpoch.hpp"
#include "RenoirRestoreOwnership.hpp"
#include "RenoirVideoFence.hpp"
#include "RenoirCpImage.hpp"
#include "RenoirGc93.hpp"
#ifdef SURFACE_MAP_LIFETIME_TRACE
#include "GpuMappingTrace.hpp"
#endif

extern "C" const char version[];

class SurfaceRenoirGfxTraceBootstrap final : public IOService {
    OSDeclareDefaultStructors(SurfaceRenoirGfxTraceBootstrap)
};
OSDefineMetaClassAndStructors(SurfaceRenoirGfxTraceBootstrap, IOService)

namespace {
using Timer = void (*)(void *);
using SendMessage = UInt16 (*)(void *, UInt32);
using SendParameter = UInt16 (*)(void *, UInt32, UInt32);
using GfxOffControl = UInt32 (*)(void *, UInt32, UInt32 *);
using LockPowerPlay = UInt32 (*)(void *, UInt32 *);
using UnlockPowerPlay = UInt32 (*)(void *, UInt32);
using PowerPlayControl = IOReturn (*)(void *, const UInt32 *, UInt32 *);
using PowerPlayTimestamp = UInt32 (*)(void *, UInt64 *);
using PowerPlayElapsed = UInt32 (*)(void *, const UInt64 *, const UInt64 *, UInt64 *);
using SchedulerAdvance = void (*)(void *, void *);
using SchedulerTimestamp = void (*)(void *, UInt64, const volatile UInt32 *, UInt32 *);
using UserQueueBinding = void (*)(void *, void *);
using SubmitBuffer = UInt32 (*)(void *, void *);
using SubmitRing = void (*)(void *);
using ResetChannel = void (*)(void *);
using FreeAccelChannel = void (*)(void *);
using ResetHardware = bool (*)(void *, UInt32, UInt32 *);
using ResetAndReplay = void (*)(void *);
using ReadRingHead = UInt32 (*)(void *);
using ProgramVm = void (*)(void *, const void *);
using InvalidateVm = void (*)(void *, const void *, const void *, UInt32);
using PrepareVm = void (*)(void *, UInt32 *, const void *, bool);
using ReadVmRegister = UInt32 (*)(void *, UInt32);
using WriteVmRegister = void (*)(void *, UInt32, UInt32);
using WriteVmPacket = UInt32 (*)(void *, UInt32 *, const void *, const UInt32 *);
using EndVmUpdate = void (*)(void *);
using InitTtlHardware = bool (*)(void *);
using GetTtlContext = const void *(*)(const void *);
using NativeGfxInhibit = void (*)(void *);
using CommitMap = bool (*)(void *);
using FlushGart = void (*)(void *, UInt64, UInt64);
using MapContext = bool (*)(void *, UInt64, void *, UInt64, UInt64, UInt32);
using UserDoorbell = void (*)(void *, UInt64);
using UserQueueMemory = bool (*)(void *, void *, void *, void *);
PowerPlayTimestamp powerPlayTimestamp;
PowerPlayElapsed powerPlayElapsed;
SchedulerAdvance originalSchedulerAdvance;
SchedulerTimestamp originalSchedulerTimestamp;
bool schedulerTimestampRouted;
#ifdef SURFACE_MAP_LIFETIME_TRACE
IOSimpleLock *mappingTraceLock;
RenoirMappingTrace::Recorder mappingTrace;
using MappingTraceAssignVmid = bool (*)(void *, void *, UInt32 *, void *, void **, bool *);
using MappingTraceReleaseVmid = void (*)(void *, void *);
MappingTraceAssignVmid originalMappingTraceAssignVmid;
MappingTraceReleaseVmid originalMappingTraceReleaseVmid;
SchedulerTimestamp originalMappingTraceTimestamp;
bool mappingTraceVmidRouted;
bool mappingTraceTimestampRouted;
#endif
bool queueOwnershipRequested, queueOwnershipRouted;
// No evidence yet for a mapped write during physical residency. Never
// infer direct wake from route installation, an idle queue or an SMU ACK.
#ifdef RENOIR_BOOT_RESTORE
constexpr bool bootRestoreOnly = true;
#else
constexpr bool bootRestoreOnly = false;
#endif
#ifdef RENOIR_GATE_TRIAL
constexpr bool gateTrial = !bootRestoreOnly;
#else
constexpr bool gateTrial = false;
#endif
constexpr bool directWakeQualified = false;
constexpr bool gfxOffResidencyQualified = false;
constexpr bool cgpgRestoreQualified = false;
RenoirAdmission::QueueOwnership queueOwners;
RenoirAdmission::DispatchOwnership dispatchOwners;
UserQueueBinding originalAttachSchedulerQueue, originalDetachSchedulerQueue;
IOSimpleLock *schedulerWritebackLock;
RenoirAdmission::WritebackBindings writebackBindings;
UInt64 schedulerLateHardwareRecords;
FreeAccelChannel originalFreeAccelChannel;
SubmitBuffer originalSubmitBuffer;
SubmitRing originalHardwareRing, originalRealtimeRing;
ResetChannel originalResetChannel;
ResetHardware originalResetHardware;
ResetAndReplay originalResetAndReplay;
ReadRingHead originalRealtimeHead;
ProgramVm originalProgramVm;
InvalidateVm originalInvalidateVm;
PrepareVm originalPrepareVm;
ReadVmRegister originalReadVmRegister;
WriteVmRegister originalWriteVmRegister;
WriteVmPacket originalWriteVmPacket;
EndVmUpdate originalEndVmUpdate;
InitTtlHardware originalInitTtlHardware;
NativeGfxInhibit nativeDisableGfxOff, nativeEnableGfxOff;
CommitMap originalCommitMap, originalReleaseMap;
FlushGart originalFlushGart;
MapContext originalMapContext;
mach_vm_address_t nativeGfx9HardwareVtable;
using RenoirMode2::Detail::nativeVega10HardwareVtable;
mach_vm_address_t nativeGfx9GartVtable;
bool nativeTtlServicesReady;
GetTtlContext getTtlDevice, getTtlIpi, getIpiSmu;
mach_vm_address_t appleSmuResetDispatcher, hwLibsBase;
size_t hwLibsSize;
mach_vm_address_t nootedRedBase;
size_t nootedRedSize;
bool nativeMode2ArgumentVerified;
bool nativeMode2RoutesInstalled;
UInt64 nativeMode2Attempts;
unsigned nativeMode2Result;
unsigned nativeMode2OwnerCheck;
RenoirMode2::OwnershipCheck nativeMode2Ownership;
UInt32 ttlResetObservation;
mach_vm_address_t gartVmReturn, maskedVmReturn;
UInt64 gartVmCalls, maskedVmCalls, otherVmCalls, vmDmaPackets, vmUpdateEnds;
mach_vm_address_t prepareVmReturn, vmWriteReturn, vmOrderReadReturn, vmAckReadReturn, sdmaPacketReturn;
using WriteSdmaVmProgram = UInt32 (*)(void *, UInt32 *, const void *);
WriteSdmaVmProgram originalWriteSdmaVmProgram;
mach_vm_address_t gfx9GartBatchReturn, mapGartFlushReturn, releaseGartFlushReturn;
mach_vm_address_t replayResetReturn;
mach_vm_address_t replayEnqueueReturn, replayDirectReturn;
using SchedulerEnqueue = bool (*)(void *, UInt64, void *, const void *);
SchedulerEnqueue originalSchedulerEnqueue;
void (*originalSchedulerRetry)(void *);
void *schedulerWakeDeferred;
mach_vm_address_t replayChannelResetEntry;
mach_vm_address_t replayHardwareResetEntry;
void (*resumeReplayScheduler)(void *);
mach_vm_address_t replayChannelCountEntry, replayVega10ChannelCountEntry;
constexpr unsigned VmAckRoutes = (1u << 26) | (1u << 27) | (1u << 28);
constexpr unsigned GartAckRoute = 1u << 29;
constexpr unsigned ProgramVmRoute = 1u << 22;
enum class VmAckState : unsigned { Unobserved, Prepared, Issued, Ordered, Acknowledged, Invalid };
struct NativeVmAck {
    thread_t thread;
    const void *vmm;
    const void *info;
    const void *registers;
    NativeVmAck *next = nullptr;
    UInt32 hub = 0;
    UInt32 requestRegister = 0;
    UInt32 requestValue = 0;
    UInt32 ackRegister = 0;
    UInt32 ackMask = 0;
    UInt32 expected = 0;
    VmAckState state = VmAckState::Unobserved;
};
struct NativeGartAck {
    thread_t thread;
    const void *vmm;
    NativeGartAck *next = nullptr;
    UInt32 attempted = 0;
    UInt32 acknowledged = 0;
    bool duplicate = false;
};
enum class GartCompletion : unsigned { NoFlush, Unconfirmed, Confirmed, Count };
enum class GartOperation : unsigned { Commit, Release, Count };
struct NativeGartOperation {
    thread_t thread;
    const void *gart;
    UInt64 address;
    GartOperation operation;
    NativeGartOperation *next = nullptr;
    UInt64 size = 0;
    UInt32 batches = 0;
    bool flushing = false;
    GartCompletion completion = GartCompletion::NoFlush;
};
struct NativeWakeAcquire {
    thread_t thread;
    void *smu;
    void *powerPlayOwner;
    NativeWakeAcquire *next = nullptr;
    const void *state = nullptr;
    UInt32 before = 0;
    UInt32 lockState = 0;
    bool locked = false;
    RenoirWake::State priorState = RenoirWake::State::Unavailable;
    bool requestedWake = false;
    bool referenceTaken = false;
    bool powerUpAccepted = false;
    RenoirWake::Result readiness = RenoirWake::Result::Unchecked;
};
enum class InhibitRelease : unsigned {
    NoReference,
    Held,
    Released,
    ReleasedWithError,
    Unconfirmed,
    Count,
};
struct NativeWakeRelease {
    thread_t thread;
    void *smu;
    void *powerPlayOwner;
    NativeWakeRelease *next = nullptr;
    const void *state = nullptr;
    UInt32 before = 0;
    UInt32 lockState = 0;
    bool locked = false;
    bool decremented = false;
    InhibitRelease result = InhibitRelease::Held;
};
IOSimpleLock *vmAckLock;
struct ReplayChannelOwners {
    static constexpr size_t MaxRings = (0x510 - 0x410) / sizeof(void *);
    void *const *live = nullptr;
    void *saved[MaxRings]{};
    UInt32 count = 0;
    UInt32 mask = 0;
    UInt32 request = 0;

    bool unchanged() const {
        for (UInt32 index = 0; index < count; ++index) {
            if (live[index] != saved[index])
                return false;
        }
        return true;
    }
};
struct NativeReplay {
    thread_t thread;
    const void *accelerator;
    const void *hardware;
    const RenoirVm::ScopedReset *recovery = nullptr;
    NativeReplay *next = nullptr;
    const ReplayChannelOwners *owners = nullptr;
    bool rejectedBeforeReset = false;
};
NativeReplay *nativeReplayHead;
NativeVmAck *vmAckHead;
NativeGartAck *gartAckHead;
NativeGartOperation *gartOperationHead;
NativeWakeAcquire *wakeAcquireHead;
NativeWakeAcquire *mappingAcquireHead;
NativeWakeRelease *mappingReleaseHead;
unsigned mappingAcquireActive;
unsigned mappingReleaseActive;
unsigned mappingReleaseReady;
UInt64 vmAcknowledged[2], vmAckUnconfirmed[2];
UInt64 gartConfirmed, gartUnconfirmed;
UInt64 gartResults[static_cast<unsigned>(GartOperation::Count)][static_cast<unsigned>(GartCompletion::Count)];
UInt64 mappingWakeAccepted, mappingWakeFailed;
UInt64 mappingReleaseResults[static_cast<unsigned>(InhibitRelease::Count)];
unsigned vmResetRoutes;
constexpr unsigned ChannelResetRoute = 1;
constexpr unsigned HardwareResetRoute = 2;
constexpr unsigned ReplayResetRoute = 4;

UInt64 translationEpoch() {
    return RenoirVm::hardwareResetEpoch.available();
}
UserDoorbell originalUserDoorbell;
UserQueueMemory originalUserQueueMemory;
using QueryLinkCaps = UInt32 (*)(void *, void *);
using InitPowerGating = UInt32 (*)(void *);
using InitGfxPowerGating = void (*)(void *, UInt32);
InitGfxPowerGating originalInitGfxPowerGating;
UInt64 gfxPowerGatingCalls;
UInt32 gfxPowerGatingFlags;
using ReadRegister = UInt32 (*)(void *, UInt32);
using WriteRegister = void (*)(void *, UInt32, UInt32);
using InitJumpTable = void (*)(void *);
using GetGatingFlags = UInt32 (*)(void *);
GetGatingFlags originalGetGatingFlags;
mach_vm_address_t reserveFlagsReturn;
UInt32 reserveFlags, reserveFlagsReads, reserveApplied;
using ReserveRlc = UInt32 (*)(void *, void *, void *);
ReserveRlc originalReserveRlc;
UInt64 reserveEntered, reserveReturned, reserveCpSpan;
UInt32 reserveResult;
using ReservedBlockBase = UInt64 (*)(void *, UInt32);
ReservedBlockBase reservedBlockBase;
void *reservedLayoutOwner;
using Restore = RenoirRlc::RestoreOwnership;
Restore restoreOwner;
bool verifiedRestore() {
    return restoreOwner.current(__atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE), Restore::Verified);
}
UInt64 cpLayoutBegin, cpLayoutEnd;
using GoldenSettings = const void *(*)(void *);
struct McRange {
    UInt32 type;
    UInt32 alignment;
    UInt64 base;
    UInt64 length;
};
using QueryMcRange = UInt32 (*)(void *, McRange *, UInt32);
GoldenSettings goldenSettings;
const void *nativeRenoirUcodeInfo;
QueryMcRange queryMcRange;
UInt32 nativeDescriptors, descriptorDwords, mcChecks, mcResult, mcType;
using WriteFbDword = void (*)(void *, UInt32, UInt32, UInt32);
using ReadFbDword = UInt32 (*)(void *, UInt32, UInt32);
WriteFbDword writeFbDword;
ReadFbDword readFbDword;
unsigned copyChecks, copyDwords, copyMismatches, copyStarted;
constexpr UInt32 restoreReference[] = {
#include "RenoirRestoreReference.inc"
};
static_assert(sizeof(restoreReference) == 2048);
constexpr UInt32 CpTableBlock = 6;
UInt32 mappingChecks, restoreRegisterValue;
using ReadGcRegister = UInt32 (*)(void *, UInt32);
ReadGcRegister readGcRegister;
unsigned firstImage = UINT32_MAX, startupWrites, firstVerified;
UInt64 firstEpoch;
UInt32 gcSnapshot[6];
unsigned postInitDifferences = UINT32_MAX;
unsigned publishChecks, publishStarted, publishVerified, publishAfterInit;
mach_vm_address_t cgpgStartupReturn, allowReturn, disallowReturn;
unsigned enableGate;
void *startupSmuOwner;
void *cgpgSmuOwner;
void *disabledCgpgSmuOwner;
#include "GfxPolicy.inc"
UInt64 firstAllowTick, firstHiq, firstUq, firstTail;
unsigned firstOwners, hiqPinStage, firstAdmission, firstAutoPg=UINT32_MAX, hiqRouted;
UInt64 hiqBefore;
bool (*originalHiqFrame)(void *,bool);
static inline bool noteFirst(UInt64 &stamp) {
    if (!gateTrial || __atomic_load_n(&stamp,__ATOMIC_ACQUIRE)) return false;
    UInt64 empty=0;
    return __atomic_compare_exchange_n(&stamp,&empty,mach_absolute_time(),false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
UInt32 firstAllowChecks;
unsigned wakeCheckStarted;
unsigned wakeCheckResult;
UInt64 wakeCheckBudget;
mach_vm_address_t submitAdvanceReturn, retryAdvanceReturn;
mach_vm_address_t powerUpReturn;
mach_vm_address_t nativeControlReturn;
mach_vm_address_t wakeAcquireLockReturn, wakeAcquireUnlockReturn;
mach_vm_address_t wakeReleaseLockReturn, wakeReleaseUnlockReturn, wakeReleaseErrorUnlockReturn;
LockPowerPlay originalLockPowerPlay;
GfxOffControl originalGfxOffControl;
UnlockPowerPlay originalUnlockPowerPlay;
PowerPlayControl originalPowerPlayControl;
thread_t armedWakeCaller;
enum WakeRequestPhase : unsigned { WakeIdle, WakeArmed, WakeRunning, WakeReturned };
unsigned wakeRequestPhase;
UInt32 wakeRequestStatus, wakeRequestOutput;
UInt64 eligibleWakeCallbacks;
constexpr unsigned NativeWakeRoute = 1u << 20;
constexpr unsigned PowerPlayWakeRoute = 1u << 21;
constexpr unsigned WakeAcquireRoute = 1u << 30;
enum QueueTestPhase : unsigned {
    Idle, Armed, Checking, Held, InterruptAdvanced, Rejected, SubmitAdvanced,
    InterruptWithoutAdvance, SubmitWithoutAdvance,
};
constexpr size_t SchedulerDispatchCursor = 0x6c;
unsigned queueTest;
void *heldScheduler;
void *heldChannel;
IOReturn queueRetryStatus;
unsigned recoveryCheckStarted;
unsigned recoveryState;
UInt64 softwareDispatches, hardwareBuffers, hardwareRingPublishes;
enum RingAccess : unsigned { NoRegister, Mapped, Register, PciDoorbell, RingAccessCount };
UInt64 realtimeHeadReads[RingAccessCount], realtimeTailWrites[RingAccessCount];
UInt64 userDoorbellWrites, userQueueMemoryInits, videoSubmissions;
UInt32 liveRlcControl=UINT32_MAX,liveRlcSafe=UINT32_MAX,liveRlcPg=UINT32_MAX;
// Each bit is consumed only by a real native acquire with a confirmed
// reference. Producer callbacks may run after commit and never block it.
unsigned wakeSources, wakeChecked, wakePassed, wakeRejected, observedStates[5], restoredFromOff;
constexpr unsigned BootSource=1, RingSource=2, RealtimeSource=4, UserSource=8, VideoSource=16;
void noteWakeSource(unsigned bit) {
    if ((bootRestoreOnly || gateTrial) && !(__atomic_load_n(&wakeSources, __ATOMIC_RELAXED) & bit))
        __atomic_fetch_or(&wakeSources, bit, __ATOMIC_RELEASE);
}
bool wakeObservationPending() {
    if (!__atomic_load_n(&wakeCheckStarted, __ATOMIC_ACQUIRE)) return true;
    return (bootRestoreOnly || gateTrial) && (__atomic_load_n(&wakeSources, __ATOMIC_ACQUIRE) &
        ~__atomic_load_n(&wakeChecked, __ATOMIC_ACQUIRE));
}
UInt32 mecDoorbellWrites[2], mecDoorbellReadback[2];
unsigned mecDoorbellSampled, gc93Checks;
bool gc93PinsVerified;
bool gc93Pinned() { return __atomic_load_n(&gc93PinsVerified, __ATOMIC_ACQUIRE); }
UInt64 reservedCsbMc;
UInt32 reservedCsbBytes;
UInt32 rlcReadback, rlcAtEnable;
UInt64 rlcReadTick, rlcWriteTick;
bool gpuTrialOptIn(const char *key);
UInt32 readField(const void *object, size_t offset);

ReadRegister originalReadRegister, readSmuRegister;
WriteRegister originalWriteRegister;
InitJumpTable originalInitJumpTable;
mach_vm_address_t statusReadReturn;
UInt64 nativeSamples[4], firstNativeState[4], lastNativeState[4];
UInt64 smuIssued[3], smuReplied[3];
UInt64 gcEntered, gcReturned, cgpgIssued, cgpgReplied;
UInt64 jumpEntered, jumpReturned;
UInt64 jumpRegisterWrites, lastJumpRegisterWrite, rlcControlWrites;
UInt32 jumpAddressClass, rlcPowerFlags;
constexpr UInt32 SmuGfxStatus = 0x168c8;
constexpr UInt32 MecDoorbellLower = 0x305c;
constexpr UInt32 MecDoorbellUpper = 0x305d;
constexpr UInt32 JumpTableRegister = 0xec1e;
constexpr UInt32 RlcPowerGatingRegister = 0xec43;
constexpr UInt32 RlcSrmControlRegister = 0xec80;
constexpr size_t PowerPlayClockMode = 0x180;
constexpr size_t PowerPlayRegisterWaitBudget = 0x214;
constexpr size_t RenoirInhibitCount = 0x3e4;

using EnableSaveRestore = void (*)(void *, UInt32);
Timer originalTimer;
SendMessage originalSend;
SendParameter originalSendParameter;
QueryLinkCaps originalQueryLinkCaps;
InitPowerGating originalInitPowerGating;
EnableSaveRestore originalEnableSaveRestore9_0, originalEnableSaveRestore9_2_1;

struct MessageCounts {
    UInt64 accepted;
    UInt64 rejected;
};
MessageCounts messages[3];
UInt64 timerCalls, accessChanges, pendingAtEntry, pendingAfterCall, lastAccess;
UInt64 cgpgEnabled, cgpgDisabled, cgpgRejected, lastCgpgReply;
UInt64 adapterQueries, lastAdapterQuery, powerGatingInits, lastPowerGatingInit;
UInt64 saveRestoreEnabled[2], saveRestoreDisabled[2];
unsigned installed, seen;
int accessStatus = -1;
int eligibility = -1;
int registration = -1;

constexpr size_t LastAccess = 0x20840;
constexpr size_t PendingInhibit = 0x20860;
constexpr UInt32 PowerUpGfx = 6;
constexpr UInt32 AllowGfxOff = 7;
constexpr UInt32 DisallowGfxOff = 8;
constexpr UInt32 SetGfxCGPG = 0x2f;

const char *acceleratorPaths[] = {"/System/Library/Extensions/AMDRadeonX5000.kext/Contents/MacOS/AMDRadeonX5000"};
const char *powerPaths[] = {
    "/System/Library/Extensions/AMDRadeonX5000HWLibs.kext/Contents/MacOS/AMDRadeonX5000HWLibs"
};
const char *nootedRedPaths[] = {"/System/Library/Extensions/NootedRed.kext/Contents/MacOS/NootedRed"};
const char *ioAcceleratorPaths[] = {
    "/System/Library/Extensions/IOAcceleratorFamily2.kext/Contents/MacOS/IOAcceleratorFamily2"
};
const char *vcnOwnerPaths[] = {"/System/Library/Extensions/AMDRadeonX6000.kext/Contents/MacOS/AMDRadeonX6000"};
KernelPatcher::KextInfo targets[] = {
    {"com.apple.kext.AMDRadeonX5000", acceleratorPaths, arrsize(acceleratorPaths), {}, {}},
    {"com.apple.kext.AMDRadeonX5000HWLibs", powerPaths, arrsize(powerPaths), {}, {}},
    {"org.ChefKiss.NootedRed", nootedRedPaths, arrsize(nootedRedPaths), {true}, {}},
    {"com.apple.iokit.IOAcceleratorFamily2", ioAcceleratorPaths, arrsize(ioAcceleratorPaths), {}, {}},
    {"com.apple.kext.AMDRadeonX6000", vcnOwnerPaths, arrsize(vcnOwnerPaths), {}, {}},
};

void timer(void *self) {
    const auto bytes = static_cast<const UInt8 *>(self);
    const auto timestamp = __atomic_load_n(reinterpret_cast<const UInt64 *>(bytes + LastAccess), __ATOMIC_RELAXED);
    const auto previous = __atomic_exchange_n(&lastAccess, timestamp, __ATOMIC_RELAXED);
    if (previous && timestamp != previous)
        __atomic_fetch_add(&accessChanges, 1, __ATOMIC_RELAXED);
    if (__atomic_load_n(bytes + PendingInhibit, __ATOMIC_RELAXED) == 1)
        __atomic_fetch_add(&pendingAtEntry, 1, __ATOMIC_RELAXED);
    originalTimer(self);
    if (__atomic_load_n(bytes + PendingInhibit, __ATOMIC_RELAXED) == 1)
        __atomic_fetch_add(&pendingAfterCall, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&timerCalls, 1, __ATOMIC_RELAXED);
}

void observeHandshake(void *cail) {
    if (!readGcRegister || cail != __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&smuIssued[1], __ATOMIC_RELAXED) || !gpuTrialOptIn("SurfaceRenoirEntryTrial"))
        return;
    __atomic_store_n(&rlcReadback, readGcRegister(cail, RlcPowerGatingRegister), __ATOMIC_RELAXED);
    __atomic_store_n(&rlcReadTick, mach_absolute_time(), __ATOMIC_RELEASE);
}

// Existing SMUIO reads only, including startup, work and recovery callers.
// Not scoped to Allow. No additional status transaction, wait or wake.
UInt64 passiveStates[5];
RenoirWake::State sampleWakeState(void *smu) {
    if (!smu || !readSmuRegister)
        return RenoirWake::State::Unavailable;
    const auto state=RenoirWake::decode(readSmuRegister(smu, SmuGfxStatus));
    if (gateTrial) __atomic_fetch_add(&passiveStates[unsigned(state)],UInt64{1},__ATOMIC_RELAXED);
    return state;
}

RenoirWake::Result readRetirementControl() {
    constexpr auto required = ProgramVmRoute | VmAckRoutes | GartAckRoute | (1u << 31);
    auto *smu = __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE);
    if (!vmAckLock || (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & required) != required)
        return RenoirWake::Result::Unchecked;
    const bool ready = sampleDisabledOwner(smu, [smu] {
        return sampleWakeState(smu) == RenoirWake::State::Awake;
    });
    return ready ? RenoirWake::Result::Ready : RenoirWake::Result::Unchecked;
}

void *callbackOwner(void *smu) {
    return *static_cast<void **>(smu);
}

RenoirWake::Result checkNativeWake(void *smu) {
    const auto first = sampleWakeState(smu);
    if (first == RenoirWake::State::Awake)
        return RenoirWake::Result::Ready;
    if (first == RenoirWake::State::Unavailable)
        return RenoirWake::Result::RegisterUnavailable;
    auto *owner = callbackOwner(smu);
    const bool hasClock = owner && powerPlayTimestamp && powerPlayElapsed;
    const auto budget = hasClock ? readField(owner, PowerPlayRegisterWaitBudget) : 0;
    __atomic_store_n(&wakeCheckBudget, budget, __ATOMIC_RELAXED);
    if (!hasClock || readField(owner, PowerPlayClockMode))
        return RenoirWake::Result::DeadlineUnavailable;

    UInt64 began = 0;
    if (!budget || powerPlayTimestamp(owner, &began) != 1 || !began)
        return RenoirWake::Result::DeadlineUnavailable;

    const auto deadlineExpired = [owner, began, budget](bool &expired) {
        UInt64 now = 0, elapsed = 0;
        if (powerPlayTimestamp(owner, &now) != 1 || now < began ||
            powerPlayElapsed(owner, &began, &now, &elapsed) != 1)
            return false;
        expired = elapsed >= budget;
        return true;
    };
    return RenoirWake::waitUntilAwake(first, [smu] { return sampleWakeState(smu); }, deadlineExpired);
}

bool schedulerWakeReady(void *scheduler);
RenoirCompute::Observer computeEvidence;
mach_vm_address_t computeTable;
UInt32 originalCgpgArgument, originalCgpgSeen;
struct DispatchBinding {
    const void *channel;
    const volatile UInt32 *writeback;
    UInt64 serial;
};
struct AdvanceFrame {
    void *context;
    thread_t thread;
    UInt32 prior;
    DispatchBinding binding;
    AdvanceFrame *next;
    UInt64 life=0;
};
AdvanceFrame *advanceFrames;
mach_vm_address_t queueAttachReturn;
unsigned queueHandoffs, videoCallbacks, videoDispatches, unstableDispatches;
void beginAdvance(AdvanceFrame &frame);
void recordDispatch(AdvanceFrame &frame, UInt64 epoch);

void schedulerAdvance(void *scheduler, void *channel) {
    const RenoirAdmission::Producer producer;
    if (!producer.ready() || !schedulerWakeReady(scheduler)) {
        // Native holds the scheduler lock here. Leave its queue owned by the
        // scheduler and preserve the pending bit for its workloop retry.
        *(static_cast<UInt8 *>(channel) + 0x71) = 1;
        __atomic_store_n(&schedulerWakeDeferred, scheduler, __ATOMIC_RELEASE);
        return;
    }
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    unsigned expected = QueueTestPhase::Armed;
    if (caller && caller == submitAdvanceReturn &&
        __atomic_compare_exchange_n(&queueTest, &expected, QueueTestPhase::Checking, false,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        // The native work-loop callback takes this scheduler lock before
        // reading the pending flag and touching the existing queue.
        auto *owner = *reinterpret_cast<OSObject **>(static_cast<UInt8 *>(scheduler) + 0x30);
        auto *retry = OSDynamicCast(IOInterruptEventSource, owner);
        auto &pending = *(static_cast<UInt8 *>(channel) + 0x71);
        if (retry && retry->isEnabled() && retry->getWorkLoop()) {
            pending = 1;
            heldScheduler = scheduler;
            heldChannel = channel;
            __atomic_store_n(&queueTest, QueueTestPhase::Held, __ATOMIC_RELEASE);
            retry->interruptOccurred(nullptr, nullptr, 0);
            return;
        }
        __atomic_store_n(&queueRetryStatus, kIOReturnNotReady, __ATOMIC_RELAXED);
        __atomic_store_n(&queueTest, QueueTestPhase::Rejected, __ATOMIC_RELEASE);
    }

    const bool interrupt = caller == retryAdvanceReturn;
    const bool observe = (interrupt || caller == submitAdvanceReturn) &&
        __atomic_load_n(&queueTest, __ATOMIC_ACQUIRE) == QueueTestPhase::Held &&
        scheduler == heldScheduler && channel == heldChannel;
    const bool track = queueOwnershipRequested &&
        __atomic_load_n(&queueOwnershipRouted, __ATOMIC_ACQUIRE);
    const auto epoch = track ? RenoirVm::hardwareResetEpoch.available() : 0;

    const auto cursor = observe || track ? readField(channel, SchedulerDispatchCursor) : 0;
    AdvanceFrame frame{channel,current_thread(),cursor,{},nullptr};
    if (track) beginAdvance(frame);
    __atomic_fetch_add(&softwareDispatches, 1, __ATOMIC_RELAXED);
    originalSchedulerAdvance(scheduler, channel);
    if (track)
        recordDispatch(frame,epoch);
    if (observe) {
        // Both callers hold the native scheduler lock. Pause or preemption
        // can return with pending work and an unchanged dispatch cursor.
        const bool advanced = readField(channel, SchedulerDispatchCursor) != cursor;
        const auto result = interrupt
            ? (advanced ? QueueTestPhase::InterruptAdvanced : QueueTestPhase::InterruptWithoutAdvance)
            : (advanced ? QueueTestPhase::SubmitAdvanced : QueueTestPhase::SubmitWithoutAdvance);
        __atomic_store_n(&queueTest, result, __ATOMIC_RELEASE);
    }
}

UInt32 submitHardwareBuffer(void *channel, void *commands) {
    __atomic_fetch_add(&hardwareBuffers, 1, __ATOMIC_RELAXED);
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto replay = RenoirDmaUnwire::beginReplayHardwareSubmit(channel, commands, caller == replayDirectReturn);
    if (replay == RenoirDmaUnwire::ReplayHardwareSubmit::Rejected)
        return readField(commands, 0x18) - 1;
    const auto stamp = originalSubmitBuffer(channel, commands);
    if (replay == RenoirDmaUnwire::ReplayHardwareSubmit::Owned)
        RenoirDmaUnwire::endReplayHardwareSubmit(channel, commands, stamp);
    return stamp;
}

void submitHardwareRing(void *ring) {
    __atomic_fetch_add(&hardwareRingPublishes, 1, __ATOMIC_RELAXED);
    originalHardwareRing(ring);
    noteWakeSource(RingSource);
}

bool isNativeGfx9Hardware(const void *hardware) {
    const auto vtable = __atomic_load_n(&nativeGfx9HardwareVtable, __ATOMIC_ACQUIRE);
    const auto vega10 = __atomic_load_n(&nativeVega10HardwareVtable, __ATOMIC_ACQUIRE);
    const auto live = hardware ? *static_cast<const mach_vm_address_t *>(hardware) : 0;
    return live && (live == vtable || live == vega10);
}

template <typename T>
T schedulerField(const void *object, size_t offset) {
    return *reinterpret_cast<const T *>(static_cast<const UInt8 *>(object) + offset);
}

// The caller holds the scheduler lock. Never hold the writeback lock
// across the native dispatch, which may itself change a queue binding.
unsigned computeIndex(const void *channel) {
    const auto table=__atomic_load_n(&computeTable,__ATOMIC_ACQUIRE);
    if (!channel || !table || schedulerField<mach_vm_address_t>(channel,0)!=table) return 32;
    const auto i=schedulerField<UInt32>(channel,0xc);
    return i<32 && schedulerField<UInt64>(channel,0xe0)==i ? i : 32;
}
// Only access the scheduler-owned ledger under the native scheduler lock.
// Never follow the logical backing pointer or read another device location.
RenoirCompute::Identity computeEntry(const UInt8 *ledger,UInt32 target) {
    const auto *entry=ledger+((target-1u)&63u)*0x48;
    return {schedulerField<UInt32>(entry,0),schedulerField<UInt32>(entry,8),
            schedulerField<uintptr_t>(entry,0x10)};
}
void beginAdvance(AdvanceFrame &frame) {
    frame.life=RenoirDmaUnwire::schedulerObservationLifetime();
    const auto irq = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    const auto *channel = schedulerField<const UInt8 *>(frame.context,8);
    const auto serial = writebackBindings.sample(channel);
    frame.binding={channel,serial?schedulerField<const volatile UInt32 *>(channel,0xc0):nullptr,serial};
    frame.next=advanceFrames;
    advanceFrames=&frame;
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
}

void recordDispatch(AdvanceFrame &frame, UInt64 epoch) {
    const auto context=frame.context;
    const auto cursor=readField(context,SchedulerDispatchCursor);
    const auto prior=frame.prior;
    const auto irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    auto **link=&advanceFrames;
    while (*link && *link!=&frame) link=&(*link)->next;
    if (*link) *link=frame.next;
    if (cursor==prior) {
        IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
        return;
    }
    const auto before=frame.binding;
    const auto *channel=schedulerField<const UInt8 *>(context,8);
    const bool stable = before.serial && channel == before.channel &&
        before.serial == writebackBindings.sample(channel) &&
        before.writeback == schedulerField<const volatile UInt32 *>(channel, 0xc0) &&
        epoch == RenoirVm::hardwareResetEpoch.available();
    if (!stable) __atomic_fetch_add(&unstableDispatches,1u,__ATOMIC_RELAXED);
    if (stable && epoch && before.writeback && frame.life==RenoirDmaUnwire::schedulerObservationLifetime()) {
        const auto i=computeIndex(channel);
        const auto *ledger=schedulerField<const UInt8 *>(context,0x60);
        if (i<32 && ledger && cursor-prior<=64)
            computeEvidence.submit(i,before.serial,epoch,frame.life,reinterpret_cast<uintptr_t>(ledger),
                prior,cursor,computeEntry(ledger,cursor));
    }
    dispatchOwners.submitted(context, channel, before.writeback, stable ? epoch : 0, before.serial, prior, cursor);
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, irq);
}

void freeAccelChannel(void *channel) {
    // A free need not be accompanied by another detach. Break identity
    // before native code can release and recycle either address.
    const auto guard = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    writebackBindings.destroy(channel);
    if (queueOwnershipRequested) {
        dispatchOwners.changingBinding(channel);
        queueOwners.destroying(channel);
    }
    RenoirDmaUnwire::invalidateSchedulerObservations();
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, guard);
    originalFreeAccelChannel(channel);
}

template <UserQueueBinding &Original>
void changeSchedulerQueue(void *channel, void *queue) {
    auto irq = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    // advance may enter userQueueSwitch while its ledger is still empty.
    // Rebind only this same-thread, pre-publication scope. Never transfer
    // an outstanding dispatch or use the seeded consumer as completion.
    AdvanceFrame *switching=nullptr;
    if (channel && queue && queueAttachReturn && reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0))==queueAttachReturn &&
        Original==originalAttachSchedulerQueue) {
        for(auto *f=advanceFrames;f;f=f->next) {
            if(f->thread!=current_thread()) continue;
            if(f->binding.channel==channel && f->binding.serial &&
               f->binding.serial==writebackBindings.sample(channel) &&
               f->binding.writeback==schedulerField<const volatile UInt32 *>(channel,0xc0) &&
               schedulerField<void *>(f->context,8)==channel &&
               readField(f->context,0x68)==f->prior && readField(f->context,0x6c)==f->prior)
                switching=f;
            break;
        }
    }
    writebackBindings.begin(channel);
    if (queueOwnershipRequested) {
        dispatchOwners.changingBinding(channel);
        queueOwners.begin(channel);
    }
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, irq);
    Original(channel, queue);
    irq = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    if (queueOwnershipRequested)
        queueOwners.finish(channel, [channel] { return schedulerField<void *>(channel, 0x140); });
    writebackBindings.finish(channel);
    if (switching) {
        const auto serial=writebackBindings.sample(channel);
        if(serial && serial>switching->binding.serial && schedulerField<void *>(channel,0x140)==queue &&
           schedulerField<void *>(switching->context,8)==channel &&
           readField(switching->context,0x68)==switching->prior && readField(switching->context,0x6c)==switching->prior) {
            const auto word=schedulerField<const volatile UInt32 *>(channel,0xc0);
            if(word && word==schedulerField<const volatile UInt32 *>(queue,0xe8) &&
               word!=reinterpret_cast<const volatile UInt32 *>(static_cast<UInt8 *>(channel)+0x84)) {
                switching->binding={channel,word,serial};
                const auto i=computeIndex(channel);
                if (i<32 && !(reinterpret_cast<uintptr_t>(word)&3))
                    computeEvidence.attach(i,serial,RenoirVm::hardwareResetEpoch.available(),
                        RenoirDmaUnwire::schedulerObservationLifetime(),readField(channel,0x84));
                __atomic_fetch_add(&queueHandoffs,1u,__ATOMIC_RELAXED);
            }
        }
    }
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, irq);
}

// The caller holds the native scheduler lock, which protects the dispatch
// ledger. The observation lock keeps attach/detach from changing the mapping
// while we read the physical writeback. Neither lock spans native execution.
bool sampleSchedulerWriteback(const UInt8 *channel, UInt64 index, const volatile UInt32 *writeback,
                              const UInt32 *consumer, UInt64 &binding, UInt32 &physical, UInt64 *token=nullptr) {
    const auto irq = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    const auto serial = writebackBindings.sample(channel);
    const bool stable = serial && (!binding || binding == serial) &&
        schedulerField<UInt64>(channel, 0xe0) == index &&
        consumer == reinterpret_cast<const UInt32 *>(channel + 0x84) && writeback != consumer &&
        writeback == schedulerField<const volatile UInt32 *>(channel, 0xc0);
    if (stable) {
        binding = serial;
        physical = __atomic_load_n(writeback, __ATOMIC_ACQUIRE);
        if (token && index<32) *token=computeEvidence.slots[index].armed;
    }
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, irq);
    return stable;
}

unsigned schedulerConcurrentDrains;
UInt32 schedulerFenceCoverage(UInt32 physical, UInt32 first, UInt32 submitted, UInt32 consumer) {
    const auto count = physical - first;
    // Queue attach can seed a new mapping with the prior cached consumer.
    // A physical sample must advance beyond it and fit the captured ledger.
    return physical != UINT32_MAX && count <= submitted &&
        static_cast<int32_t>(physical - consumer) > 0 ? count : 0;
}

SchedulerTimestamp originalVideoSchedulerTimestamp;
template<bool Video>
void timestampObserved(void *scheduler, UInt64 index, const volatile UInt32 *writeback, UInt32 *consumer) {
    const auto native=Video?originalVideoSchedulerTimestamp:originalSchedulerTimestamp;
    if (Video && (!__atomic_load_n(&queueOwnershipRouted,__ATOMIC_ACQUIRE) || !schedulerWritebackLock)) {
        native(scheduler,index,writeback,consumer);
        return;
    }
    if(Video) __atomic_fetch_add(&videoCallbacks,1u,__ATOMIC_RELAXED);
    constexpr UInt32 MaxPhysicalChannels = 32;
    constexpr UInt32 LedgerCapacity = 64;
    const auto generation = RenoirVm::hardwareResetEpoch.available();
    const auto lifetime = RenoirDmaUnwire::schedulerObservationLifetime();
    const auto *contexts = schedulerField<const UInt8 *>(scheduler, 0x58);
    auto *lock = schedulerField<IOSimpleLock *>(scheduler, 0x40);
    if (!generation || !contexts || !lock || index >= MaxPhysicalChannels || !writeback || !consumer) {
        native(scheduler, index, writeback, consumer);
        return;
    }

    RenoirDmaUnwire::SchedulerCompletion records[LedgerCapacity];
    const auto *context = contexts + index * 0x98;
    UInt64 binding = 0, computeToken = 0;
    UInt32 physical = 0, first = 0, submitted = 0, priorConsumer = 0;
    bool capturedRange = false;
    auto irq = IOSimpleLockLockDisableInterrupt(lock);
    const auto *channel = schedulerField<const UInt8 *>(context, 8);
    const auto *ledger = schedulerField<const UInt8 *>(context, 0x60);
    if (channel && ledger && (Video ? (schedulerField<const volatile UInt32 *>(channel,0xb0)==writeback &&
        !(reinterpret_cast<uintptr_t>(writeback)&3)) : isNativeGfx9Hardware(schedulerField<const void *>(channel, 0x20))) &&
        sampleSchedulerWriteback(channel, index, writeback, consumer, binding, physical, &computeToken)) {
        priorConsumer = __atomic_load_n(consumer, __ATOMIC_ACQUIRE);
        first = schedulerField<UInt32>(context, 0x68);
        const auto count = schedulerField<UInt32>(context, 0x6c) - first;
        if (count <= LedgerCapacity) {
            capturedRange = true;
            submitted = count;
            for (UInt32 offset = 0; offset < submitted; ++offset) {
                const auto *entry = ledger + ((first + offset) & (LedgerCapacity - 1)) * 0x48;
                records[offset] = {schedulerField<UInt32>(entry, 0), schedulerField<UInt32>(entry, 8),
                                   schedulerField<const volatile UInt32 *>(entry, 0x10)};
            }
        }
    }
    IOSimpleLockUnlockEnableInterrupt(lock, irq);
    auto covered = schedulerFenceCoverage(physical, first, submitted, priorConsumer);
    native(scheduler, index, writeback, consumer);
    if (!capturedRange || RenoirVm::hardwareResetEpoch.available() != generation)
        return;

    // Native may consume more dispatch records than the first sample saw.
    // Extend coverage only with a fresh raw fence read on the same mapping.
    // The native consumer cursor bounds the inspected ledger records.
    irq = IOSimpleLockLockDisableInterrupt(lock);
    RenoirAdmission::BindingWitness source{};
    UInt32 later = 0;
    if (schedulerField<const UInt8 *>(scheduler, 0x58) == contexts &&
        schedulerField<const UInt8 *>(context, 8) == channel && schedulerField<const UInt8 *>(context, 0x60) == ledger &&
        sampleSchedulerWriteback(channel, index, writeback, consumer, binding, later)) {
        const auto consumed = schedulerField<UInt32>(context, 0x68) - first;
        const auto witnessed = schedulerFenceCoverage(later, first, submitted, priorConsumer);
        const auto guard = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
        const bool stable = binding && binding == writebackBindings.sample(channel) &&
            generation == RenoirVm::hardwareResetEpoch.available() &&
            lifetime == RenoirDmaUnwire::schedulerObservationLifetime();
        if (stable && !Video && submitted && computeIndex(channel)==index) {
            const auto &entry=records[submitted-1];
            computeEvidence.sample(static_cast<unsigned>(index),computeToken,binding,generation,lifetime,
                reinterpret_cast<uintptr_t>(ledger),first,submitted,priorConsumer,physical,later,
                __atomic_load_n(consumer,__ATOMIC_ACQUIRE),schedulerField<UInt32>(context,0x68),
                schedulerField<UInt32>(context,0x6c),
                {entry.channel,entry.logicalStamp,reinterpret_cast<uintptr_t>(entry.logicalBacking)},
                computeEntry(ledger,first+submitted));
        }
        if (stable && !Video) source = writebackBindings.witness(channel, binding);
        if (stable && Video && submitted && consumed==submitted && (witnessed==submitted || covered==submitted))
            __atomic_fetch_add(&videoDispatches,1u,__ATOMIC_RELAXED);
        if (queueOwnershipRequested && stable && writeback==schedulerField<const volatile UInt32 *>(channel,0xb0) &&
            dispatchOwners.drainedDuringCallback(context,channel,writeback,generation,binding,first,submitted,
                priorConsumer,physical,later,__atomic_load_n(consumer,__ATOMIC_ACQUIRE),
                schedulerField<UInt32>(context,0x68),schedulerField<UInt32>(context,0x6c)))
            __atomic_fetch_add(&schedulerConcurrentDrains,1u,__ATOMIC_RELAXED);
        const bool retained = queueOwnershipRequested && stable &&
            dispatchOwners.observe(context, channel, writeback, generation, binding, ledger, lifetime,
                                   first, submitted, witnessed > covered ? witnessed : covered, consumed, records);
        // A late raw fence can be ahead of native retirement. Publish only
        // the consumed prefix, never the remainder of the physical range.
        covered = RenoirAdmission::confirmedCoverage(stable, covered, consumed);
        const auto late = RenoirAdmission::confirmedCoverage(stable, witnessed, consumed);
        if (retained) {
            // Exact target was physically witnessed in a prior callback.
            physical = first + submitted;
            covered = consumed;
        } else if (late > covered) {
            __atomic_fetch_add(&schedulerLateHardwareRecords, late - covered, __ATOMIC_RELAXED);
            physical = later;
            covered = late;
        }
        IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, guard);
    } else {
        covered = 0;
    }
    IOSimpleLockUnlockEnableInterrupt(lock, irq);
    if (covered && !Video)
        RenoirDmaUnwire::observeSchedulerCompletions(records, covered, physical, generation, lifetime, source);
}

template <typename Record>
Record *activeVmInvocation(Record *&head);

void resetChannel(void *channel) {
    const auto *hardware = *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(channel) + 0x20);
    if (!isNativeGfx9Hardware(hardware)) {
        originalResetChannel(channel);
        return;
    }
    // The original routine can write the submitted stamp into mapped
    // writeback memory before resetting scheduler bookkeeping.
    const RenoirVm::ScopedReset reset;
    originalResetChannel(channel);
}

const char *captureReplayChannelOwners(const void *hardware, const void *initiator, ReplayChannelOwners &owners) {
    const auto *bytes = static_cast<const UInt8 *>(hardware);
    const auto *table = *static_cast<const mach_vm_address_t *const *>(hardware);
    const auto countEntry = reinterpret_cast<mach_vm_address_t>(table) ==
        __atomic_load_n(&nativeVega10HardwareVtable, __ATOMIC_ACQUIRE)
        ? replayVega10ChannelCountEntry : replayChannelCountEntry;
    if (!replayHardwareResetEntry || table[0x3a8 / sizeof(*table)] != replayHardwareResetEntry ||
        !replayChannelResetEntry || !originalResetChannel || !countEntry || table[0x340 / sizeof(*table)] != countEntry)
        return "native_reset_dispatch_binding";

    owners.count = *reinterpret_cast<const UInt32 *>(bytes + 0x510);
    owners.live = reinterpret_cast<void *const *>(bytes + 0x410);
    if (!owners.count || owners.count > ReplayChannelOwners::MaxRings)
        return "native_reset_channel_count";
    bool ownsInitiator = false;
    for (UInt32 index = 0; index < owners.count; ++index) {
        const auto *channel = static_cast<const UInt8 *>(owners.live[index]);
        if (!channel)
            continue;
        const auto *channelTable = *reinterpret_cast<const mach_vm_address_t *const *>(channel);
        if (!channelTable || channelTable[0x1c0 / sizeof(*channelTable)] != replayChannelResetEntry ||
            *reinterpret_cast<const void *const *>(channel + 0x20) != hardware)
            return "native_reset_channel_owner";
        owners.saved[index] = owners.live[index];
        owners.mask |= UInt32{1} << index;
        ownsInitiator |= channel == initiator;
    }
    if (!ownsInitiator)
        return "native_reset_initiator";
    const auto *initiatorTable = *static_cast<const mach_vm_address_t *const *>(initiator);
    using GetIndex = UInt32 (*)(const void *);
    const auto getIndex = reinterpret_cast<GetIndex>(initiatorTable[0x120 / sizeof(*initiatorTable)]);
    const auto index = getIndex ? getIndex(initiator) : ReplayChannelOwners::MaxRings;
    if (index >= owners.count || owners.saved[index] != initiator)
        return "native_reset_initiator_index";
    owners.request = UInt32{1} << index;
    return nullptr;
}

bool resetHardware(void *hardware, UInt32 rings, UInt32 *resetRings) {
    if (!isNativeGfx9Hardware(hardware))
        return originalResetHardware(hardware, rings, resetRings);
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if ((__atomic_load_n(&vmResetRoutes, __ATOMIC_ACQUIRE) & ReplayResetRoute) && caller == replayResetReturn) {
        auto *replay = vmAckLock ? activeVmInvocation(nativeReplayHead) : nullptr;
        if (!replay || replay->hardware != hardware || !replay->accelerator)
            return false;
        if (replay->recovery) {
            const auto *owners = replay->owners;
            if (!resetRings || !owners || rings != owners->request || !owners->unchanged()) {
                replay->rejectedBeforeReset = true;
                RenoirDmaUnwire::noteNativeReplayRejection(replay->accelerator, "native_reset_roster_changed");
                return false;
            }
            const auto complete = [](void *argument) {
                const auto &owners = *static_cast<const ReplayChannelOwners *>(argument);
                if (!owners.unchanged())
                    return false;
                for (UInt32 index = 0; index < owners.count; ++index) {
                    if (owners.saved[index])
                        originalResetChannel(owners.saved[index]);
                }
                return true;
            };
            const auto result = RenoirDmaUnwire::recoverAtNativeReset(replay->accelerator, *replay->recovery,
                {const_cast<ReplayChannelOwners *>(owners), complete});
            if (result == RenoirDmaUnwire::NativeResetResult::Rejected) {
                replay->rejectedBeforeReset = true;
                RenoirDmaUnwire::noteNativeReplayRejection(replay->accelerator, "native_reset_handoff_rejected");
            }
            if (result != RenoirDmaUnwire::NativeResetResult::Reconciled)
                return false;
            *resetRings = owners->mask;
            return RenoirDmaUnwire::publishNativeReplay(replay->accelerator, *replay->recovery);
        }
        if (RenoirDmaUnwire::hasPendingRetirements(replay->accelerator)) {
            // The one failure branch precedes scheduler resume, FIFO replay
            // and both replayBuffers submission paths.
            return false;
        }
    }
    // Atomically exclude CP image publication and CGPG enable before
    // touching the engines. Preserve the native reset failure branch.
    const RenoirVm::ScopedReset reset{RenoirVm::ScopedReset::Entry::Engine};
    if (!reset.generation) return false;
    return originalResetHardware(hardware, rings, resetRings);
}

#include "StartupObservation.hpp"
namespace GateTrial { extern mach_vm_address_t submitReturn; }
RenoirStartup::Observer startupEvidence;
mach_vm_address_t firstRingCookie, adapterLinkReturn;
unsigned startupHeadClaim;
static void startupPoint(RenoirStartup::Event &e,UInt64 tick) {
    e.begin=tick;
    e.epoch=RenoirVm::hardwareResetEpoch.available();
    e.advances=__atomic_load_n(&softwareDispatches,__ATOMIC_RELAXED);
    e.buffers=__atomic_load_n(&hardwareBuffers,__ATOMIC_RELAXED);
    e.hiq=__atomic_load_n(&firstHiq,__ATOMIC_ACQUIRE);
    e.allow=__atomic_load_n(&firstAllowTick,__ATOMIC_ACQUIRE);
}
static void startupDone(unsigned slot,RenoirStartup::Event &e,RenoirStartup::Extra extra={}) {
    e.end=mach_absolute_time();
    e.endEpoch=RenoirVm::hardwareResetEpoch.available();
    startupEvidence.publish(slot,e,extra);
}
namespace GateTrial { unsigned doorbell(bool,void *,mach_vm_address_t,unsigned); extern UInt64 rtHeads; }
RenoirAdmission::HiqLifetime hiqLifetime;
mach_vm_address_t unmapReturn;
UInt64 lastUnmap;
UInt32 unmapStamp;
bool (*originalHiqSetup)(void *,UInt16,UInt32);
UInt32 setupStamp;
unsigned setupEntered, setupDone;
bool submitHiqSetup(void *channel,UInt16 queues,UInt32 mask) {
    const RenoirAdmission::Producer producer;
    if (!producer.ready()) return false;
    if (!channel || !schedulerWritebackLock || __atomic_load_n(&setupEntered,__ATOMIC_ACQUIRE))
        return originalHiqSetup(channel,queues,mask);
    const auto epoch=RenoirVm::hardwareResetEpoch.available();
    auto irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    const bool initial=epoch==1 && hiqLifetime.pristine() &&
        !__atomic_exchange_n(&setupEntered,1u,__ATOMIC_ACQ_REL);
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
    if (!initial) return originalHiqSetup(channel,queues,mask);
    const auto word=schedulerField<const volatile UInt32 *>(channel,0xc0);
    const auto prior=readField(channel,0x80);
    const bool idle=prior==readField(channel,0x84);
    const bool ok=originalHiqSetup(channel,queues,mask);
    if (ok && idle && word && !(reinterpret_cast<uintptr_t>(word)&3) &&
        word!=reinterpret_cast<const volatile UInt32 *>(static_cast<UInt8 *>(channel)+0x84)) {
        const RenoirVm::RlcAccess access{epoch};
        if (access.held && word==schedulerField<const volatile UInt32 *>(channel,0xc0) &&
            schedulerField<UInt64>(channel,0xe0)==~UInt64{0}) {
            const auto issued=readField(channel,0x80), consumed=readField(channel,0x84);
            const UInt32 hardware=__atomic_load_n(word,__ATOMIC_ACQUIRE);
            irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
            if (word==schedulerField<const volatile UInt32 *>(channel,0xc0) &&
                hiqLifetime.completeInitialSetup(channel,RenoirVm::hardwareResetEpoch.available(),
                                                prior,issued,consumed,hardware)) {
                __atomic_store_n(&setupStamp,hardware,__ATOMIC_RELEASE);
                __atomic_store_n(&setupDone,1u,__ATOMIC_RELEASE);
            }
            IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
        }
    }
    return ok;
}
bool submitHiqFrame(void *channel,bool wait) {
    noteFirst(firstHiq);
    if (!channel || !schedulerWritebackLock) return originalHiqFrame(channel,wait);
    const auto epoch=RenoirVm::hardwareResetEpoch.available();
    auto irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    const auto ticket=hiqLifetime.begin(channel,epoch);
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
    const UInt32 prior=readField(channel,0x80);
    __atomic_store_n(&hiqBefore,(UInt64(prior)<<32)|readField(channel,0x84),__ATOMIC_RELEASE);
    // submitUnmapQueuesPacket tail-jumps to submitFrame(wait=true).
    // Only stopScheduling's exact return address identifies this command.
    const auto caller=reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const bool drain=wait && epoch && caller && caller==unmapReturn;
    const auto word=drain ? schedulerField<const volatile UInt32 *>(channel,0xc0) : nullptr;
    const bool ok=originalHiqFrame(channel,wait);
    // Synchronous native lifetime only. Neither the writeback nor the
    // channel is dereferenced later by the PowerPlay thread.
    UInt32 issued=0, consumed=0, hardware=0;
    bool valid=false;
    if (ok && word && !(reinterpret_cast<uintptr_t>(word)&3) &&
        word!=reinterpret_cast<const volatile UInt32 *>(static_cast<UInt8 *>(channel)+0x84)) {
        const RenoirVm::RlcAccess access{epoch};
        if (access.held && word==schedulerField<const volatile UInt32 *>(channel,0xc0) &&
            schedulerField<UInt64>(channel,0xe0)==~UInt64{0}) {
            issued=readField(channel,0x80);
            consumed=readField(channel,0x84);
            hardware=__atomic_load_n(word,__ATOMIC_ACQUIRE);
            valid=word==schedulerField<const volatile UInt32 *>(channel,0xc0);
        }
    }
    irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    if (hiqLifetime.finish(ticket,RenoirVm::hardwareResetEpoch.available(),
                           valid,prior,issued,consumed,hardware)) {
        __atomic_store_n(&unmapStamp,hardware,__ATOMIC_RELEASE);
        __atomic_store_n(&lastUnmap,ticket,__ATOMIC_RELEASE);
    }
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
    return ok;
}
void submitRealtimeRing(void *ring) {
    const bool first=noteFirst(firstTail);
    const auto flags = static_cast<const UInt8 *>(ring)[0xa4];
    const auto access = (flags & 2) ? ((flags & 4) ? Mapped : PciDoorbell)
        : (readField(ring, 0x94) ? Register : NoRegister);
    __atomic_fetch_add(&realtimeTailWrites[access], 1, __ATOMIC_RELAXED);
    const auto token=gateTrial && access==PciDoorbell ?
        GateTrial::doorbell(true,ring,reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0)),0) : 0;
    RenoirStartup::Event event;
    RenoirStartup::Extra extra;
    if (first) {
        event={};
        extra={};
        startupPoint(event,__atomic_load_n(&firstTail,__ATOMIC_ACQUIRE));
        event.access=access;
        const auto site=__atomic_load_n(&GateTrial::submitReturn,__ATOMIC_ACQUIRE);
        event.pinned=site!=0;
        event.submit=site && site==reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
        if (site) {
            const auto *bytes=static_cast<const UInt8 *>(ring);
            event.shift=bytes[0xa0]&63;
            extra.tailInput=__atomic_load_n(reinterpret_cast<const UInt64 *>(bytes+0x58),__ATOMIC_RELAXED);
        }
        if (event.submit) {
            const auto *bytes=static_cast<const UInt8 *>(ring);
            event.producer=__atomic_load_n(reinterpret_cast<const UInt32 *>(bytes+0x54),__ATOMIC_RELAXED);
            event.previous=__atomic_load_n(reinterpret_cast<const UInt32 *>(bytes+0xd8),__ATOMIC_RELAXED);
        }
    }
    originalRealtimeRing(ring);
    if (first) {
        startupDone(0,event,extra);
        if (event.pinned && event.epoch && event.epoch==event.endEpoch)
            __atomic_store_n(&firstRingCookie,reinterpret_cast<mach_vm_address_t>(ring),__ATOMIC_RELEASE);
    }
    if (gateTrial && access==PciDoorbell) GateTrial::doorbell(false,nullptr,0,token);
    noteWakeSource(RealtimeSource);
}

UInt32 readRealtimeHead(void *ring) {
    const auto flags = static_cast<const UInt8 *>(ring)[0xa4];
    const auto access = (flags & 1) ? Mapped : (readField(ring, 0x8c) ? Register : NoRegister);
    __atomic_fetch_add(&realtimeHeadReads[access], 1, __ATOMIC_RELAXED);
    bool observe=false;
    RenoirStartup::Event head;
    if (gateTrial && access!=NoRegister &&
        __atomic_load_n(&firstRingCookie,__ATOMIC_ACQUIRE)==reinterpret_cast<mach_vm_address_t>(ring) &&
        !__atomic_load_n(&startupHeadClaim,__ATOMIC_RELAXED) &&
        !__atomic_exchange_n(&startupHeadClaim,1u,__ATOMIC_RELAXED)) {
        observe=true;
        head={};
        startupPoint(head,mach_absolute_time());
    }
    const auto result=originalRealtimeHead(ring);
    if (observe) {
        RenoirStartup::Extra observed{};
        observed.head=result; observed.headAccess=access;
        startupDone(3,head,observed);
    }
    if (gateTrial && access!=NoRegister)
        __atomic_fetch_add(&GateTrial::rtHeads,UInt64{1},__ATOMIC_RELAXED);
    return result;
}

// Only the current thread can remove its synchronous invocation. The list
// lock protects publication and traversal, never the driver's register I/O.
template <typename Record>
Record *activeVmInvocation(Record *&head) {
    const auto thread = current_thread();
    const auto interruptState = IOSimpleLockLockDisableInterrupt(vmAckLock);
    auto *entry = head;
    while (entry && entry->thread != thread)
        entry = entry->next;
    IOSimpleLockUnlockEnableInterrupt(vmAckLock, interruptState);
    return entry;
}

template <typename Record>
class ScopedVmInvocation {
public:
    ScopedVmInvocation(Record *&head, Record &entry) : head(head), entry(entry) {
        const auto interruptState = IOSimpleLockLockDisableInterrupt(vmAckLock);
        entry.next = head;
        head = &entry;
        IOSimpleLockUnlockEnableInterrupt(vmAckLock, interruptState);
    }

    ~ScopedVmInvocation() {
        const auto interruptState = IOSimpleLockLockDisableInterrupt(vmAckLock);
        auto **link = &head;
        while (*link != &entry)
            link = &(*link)->next;
        *link = entry.next;
        IOSimpleLockUnlockEnableInterrupt(vmAckLock, interruptState);
    }

    ScopedVmInvocation(const ScopedVmInvocation &) = delete;
    ScopedVmInvocation &operator=(const ScopedVmInvocation &) = delete;

private:
    Record *&head;
    Record &entry;
};

#include "SchedulerWake.inc"
#include "VideoWake.inc"
#include "VideoFence.inc"
#include "MappedQueue.inc"

IOReturn (*originalClientSubmit)(void *, const void *);
mach_vm_address_t clientSubmitReturn;
bool clientWakeRouted;

IOReturn submitClientBuffers(void *queue, const void *args) {
    if (!RenoirDmaUnwire::matchesClientQueue(queue))
        return originalClientSubmit(queue, args);
    const RenoirAdmission::Producer submission;
    if (!submission.ready()) return kIOReturnNotReady;
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    auto *accelerator = RenoirDmaUnwire::clientAccelerator(queue);
    if (!accelerator || caller != clientSubmitReturn)
        return gfxWakeRequired() ? kIOReturnNotReady : originalClientSubmit(queue, args);
    return withClientWake(accelerator, [=]() -> IOReturn {
        if (RenoirDmaUnwire::clientAccelerator(queue) != accelerator)
            return kIOReturnNotReady;
        return originalClientSubmit(queue, args);
    });
}

bool enqueueScheduler(void *scheduler, UInt64 queue, void *commands, const void *barrier) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto *scope = caller == replayEnqueueReturn && vmAckLock ? activeVmInvocation(nativeReplayHead) : nullptr;
    const auto *hardware = scope && scope->recovery ? scope->hardware : nullptr;
    return withSchedulerWake(scheduler, [=] {
        if (hardware)
            RenoirDmaUnwire::beginReplayEnqueue(hardware, queue, commands);
        const bool accepted = originalSchedulerEnqueue(scheduler, queue, commands, barrier);
        if (hardware)
            RenoirDmaUnwire::endReplayEnqueue(hardware, accepted);
        void *deferred = scheduler;
        if (originalSchedulerRetry && __atomic_load_n(&schedulerWakeDeferred, __ATOMIC_ACQUIRE) == scheduler) {
            auto *owner = schedulerField<OSObject *>(scheduler, 0x30);
            auto *retry = OSDynamicCast(IOInterruptEventSource, owner);
            if (retry && retry->isEnabled() && retry->getWorkLoop() &&
                __atomic_compare_exchange_n(&schedulerWakeDeferred, &deferred, nullptr, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
                retry->interruptOccurred(nullptr, nullptr, 0);
        }
        return accepted;
    });
}

void resetAndReplay(void *channel) {
    const auto *bytes = static_cast<const UInt8 *>(channel);
    const auto *hardware = *reinterpret_cast<void *const *>(bytes + 0x5c8);
    if (!isNativeGfx9Hardware(hardware)) {
        originalResetAndReplay(channel);
        return;
    }
    const auto *accelerator = *reinterpret_cast<void *const *>(bytes + 0x18);
    const auto *recovery = RenoirDmaUnwire::nativeReplayRecovery(accelerator);
    if (recovery && vmAckLock) {
        const RenoirDmaUnwire::ScopedWakeHold wake{const_cast<void *>(hardware)};
        if (!wake.ready()) {
            RenoirDmaUnwire::noteNativeReplayRejection(accelerator, "native_gfx_wake");
            return;
        }
        ReplayChannelOwners owners;
        const auto *initiator = *reinterpret_cast<const void *const *>(bytes + 0xe8);
        if (const auto *reason = captureReplayChannelOwners(hardware, initiator, owners)) {
            RenoirDmaUnwire::noteNativeReplayRejection(accelerator, reason);
            return;
        }
        const auto *table = *static_cast<const mach_vm_address_t *const *>(hardware);
        using GetScheduler = void *(*)(const void *);
        auto getScheduler = reinterpret_cast<GetScheduler>(table[0x3b8 / sizeof(*table)]);
        auto *scheduler = getScheduler && resumeReplayScheduler ? getScheduler(hardware) : nullptr;
        if (!scheduler || __atomic_load_n(static_cast<const UInt8 *>(scheduler) + 0x70, __ATOMIC_ACQUIRE)) {
            RenoirDmaUnwire::noteNativeReplayRejection(accelerator, "native_scheduler_unavailable");
            return;
        }
        NativeReplay replay{current_thread(), accelerator, hardware, recovery};
        replay.owners = &owners;
        const ScopedVmInvocation invocation{nativeReplayHead, replay};
        originalResetAndReplay(channel);
        // Native skips resume on a false reset result. This path owns the
        // pause on a previously running scheduler and rejected before reset.
        if (replay.rejectedBeforeReset && recovery->ownsExclusiveEpoch() &&
            !RenoirVm::hardwareResetEpoch.sealed())
            resumeReplayScheduler(scheduler);
        return;
    }
    if (RenoirVm::hardwareResetEpoch.blocksRecoveryPublication() || RenoirDmaUnwire::hasPendingRetirements(accelerator)) {
        // Preserve the current epoch and native scheduler state. Apple
        // pauses the scheduler before testing its hardware reset result.
        RenoirDmaUnwire::requestSettlement(accelerator);
        return;
    }
    const RenoirVm::ScopedReset reset;
    if (!vmAckLock) {
        originalResetAndReplay(channel);
        return;
    }

    NativeReplay replay{current_thread(), accelerator, hardware};
    const ScopedVmInvocation invocation{nativeReplayHead, replay};
    originalResetAndReplay(channel);
}

bool acquireGfxWake(void *hardware, RenoirDmaUnwire::NativeWakeReference &reference) {
    const auto installState = __atomic_load_n(&installed, __ATOMIC_ACQUIRE);
    if (!confirmedWakeOwner(__atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE)) ||
        !hardware || !nativeDisableGfxOff || !nativeEnableGfxOff ||
        !__atomic_load_n(&mappingReleaseReady, __ATOMIC_ACQUIRE) ||
        !(installState & WakeAcquireRoute) || !vmAckLock || ml_at_interrupt_context() ||
        inPowerTransition() || activeVmInvocation(mappingAcquireHead) || activeVmInvocation(mappingReleaseHead) ||
        activeVmInvocation(wakeAcquireHead) || !isNativeGfx9Hardware(hardware))
        return false;

    NativeWakeAcquire acquire{current_thread(), nullptr, nullptr};
    __atomic_fetch_add(&mappingAcquireActive, 1, __ATOMIC_ACQ_REL);
    {
        ScopedVmInvocation invocation{mappingAcquireHead, acquire};
        nativeDisableGfxOff(hardware);
    }
    __atomic_fetch_sub(&mappingAcquireActive, 1, __ATOMIC_ACQ_REL);
    if (acquire.referenceTaken)
        reference = {hardware, acquire.smu, acquire.powerPlayOwner};
    const bool ready = acquire.referenceTaken && acquire.readiness == RenoirWake::Result::Ready;
    __atomic_fetch_add(ready ? &mappingWakeAccepted : &mappingWakeFailed, 1, __ATOMIC_RELAXED);
    return ready;
}

bool heldGfxAwake(const RenoirDmaUnwire::NativeWakeReference &reference) {
    return reference.hardware && reference.smu &&
        confirmedWakeOwner(reference.smu) &&
        reference.powerPlayOwner == callbackOwner(reference.smu) &&
        sampleWakeState(reference.smu) == RenoirWake::State::Awake;
}

InhibitRelease releaseGfxWake(const RenoirDmaUnwire::NativeWakeReference &reference) {
    if (!reference.hardware)
        return InhibitRelease::NoReference;
    if (reference.smu != __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE) ||
        reference.powerPlayOwner != callbackOwner(reference.smu))
        return InhibitRelease::Unconfirmed;
    NativeWakeRelease release{current_thread(), reference.smu, reference.powerPlayOwner};
    __atomic_fetch_add(&mappingReleaseActive, 1, __ATOMIC_ACQ_REL);
    {
        ScopedVmInvocation invocation{mappingReleaseHead, release};
        nativeEnableGfxOff(reference.hardware);
    }
    __atomic_fetch_sub(&mappingReleaseActive, 1, __ATOMIC_ACQ_REL);
    return release.result;
}

void recordMappingRelease(InhibitRelease release) {
    __atomic_fetch_add(&mappingReleaseResults[static_cast<unsigned>(release)], 1, __ATOMIC_RELAXED);
}

void releaseScopedGfxWake(const RenoirDmaUnwire::NativeWakeReference &reference) {
    recordMappingRelease(releaseGfxWake(reference));
}

#ifdef SURFACE_MAP_LIFETIME_TRACE
void mappingTraceVmids(const void *context, UInt32 &vmid0, UInt32 &vmid1) {
    vmid0 = vmid1 = RenoirMappingTrace::UnknownVmid;
    if (!context)
        return;
    const auto *bytes = static_cast<const UInt8 *>(context);
    __builtin_memcpy(&vmid0, bytes + 0x118, sizeof(vmid0));
    __builtin_memcpy(&vmid1, bytes + 0x11c, sizeof(vmid1));
}

uint64_t mappingTraceSize(const void *mapping) {
    if (!mapping)
        return 0;
    using GetSize = uint64_t (*)(const void *);
    const auto flags = *reinterpret_cast<const UInt32 *>(static_cast<const UInt8 *>(mapping) + 0x10);
    const size_t sizeSlot = flags & 0x4000 ? 0x190 : 0x168;
    const auto *table = *static_cast<const uintptr_t *const *>(mapping);
    return reinterpret_cast<GetSize>(table[sizeSlot / sizeof(uintptr_t)])(mapping);
}

void mappingTraceMapEnd(uint64_t id, bool result, const void *context) {
    if (!mappingTraceLock)
        return;
    UInt32 vmid0, vmid1;
    mappingTraceVmids(context, vmid0, vmid1);
    const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
    mappingTrace.mapEnd(mach_absolute_time(), id, result, vmid0, vmid1);
    IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
}

uint64_t mappingTraceReleaseBegin(const void *mapping, const void *task, UInt64 address, UInt64 size) {
    if (!mappingTraceLock)
        return 0;
    const auto *context = task ? *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(task) + 0x260) : nullptr;
    UInt32 vmid0, vmid1;
    mappingTraceVmids(context, vmid0, vmid1);
    const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
    const auto id = mappingTrace.releaseBegin(mach_absolute_time(), context, mapping, address, size, vmid0, vmid1);
    IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
    return id;
}

void mappingTraceReleaseEnd(uint64_t id, bool result, UInt32 pteCompletion, const void *task) {
    if (!mappingTraceLock)
        return;
    const auto *context = task ? *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(task) + 0x260) : nullptr;
    UInt32 vmid0, vmid1;
    mappingTraceVmids(context, vmid0, vmid1);
    const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
    mappingTrace.releaseEnd(mach_absolute_time(), id, result, pteCompletion, vmid0, vmid1);
    IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
}

void mappingTracePte(const void *mapping, const void *task, UInt64 address, UInt64 size,
                     GartOperation operation, GartCompletion completion, UInt32 batches, bool result) {
    if (!mappingTraceLock)
        return;
    const auto *context = task ? *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(task) + 0x260) : nullptr;
    UInt32 vmid0, vmid1;
    mappingTraceVmids(context, vmid0, vmid1);
    const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
    mappingTrace.pteUpdate(mach_absolute_time(), context, mapping, address, size,
                           static_cast<UInt32>(operation), static_cast<UInt32>(completion), batches,
                           result, vmid0, vmid1);
    IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
}

void mappingTraceCommit(const void *mapping, bool result) {
    if (!mappingTraceLock)
        return;
    const auto *bytes = static_cast<const UInt8 *>(mapping);
    const auto *task = *reinterpret_cast<const void *const *>(bytes + 0x90);
    const auto *context = task ? *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(task) + 0x260) : nullptr;
    const auto address = *reinterpret_cast<const UInt64 *>(bytes + 0x98);
    const auto size = mappingTraceSize(mapping);
    UInt32 vmid0, vmid1;
    mappingTraceVmids(context, vmid0, vmid1);
    const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
    mappingTrace.commit(mach_absolute_time(), context, mapping, address, size, result, vmid0, vmid1);
    IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
}

bool mappingTraceAssignVmid(void *vmm, void *context, UInt32 *vmid, void *channel,
                            void **event, bool *update) {
    const bool result = originalMappingTraceAssignVmid(vmm, context, vmid, channel, event, update);
    if (mappingTraceLock) {
        UInt32 vmid0, vmid1;
        mappingTraceVmids(context, vmid0, vmid1);
        const auto assigned = result && vmid ? *vmid : RenoirMappingTrace::UnknownVmid;
        const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
        mappingTrace.vmidAssign(mach_absolute_time(), context, channel, assigned,
                                vmid0, vmid1, result);
        IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
    }
    return result;
}

void mappingTraceReleaseVmid(void *vmm, void *context) {
    UInt32 vmid0, vmid1;
    mappingTraceVmids(context, vmid0, vmid1);
    originalMappingTraceReleaseVmid(vmm, context);
    if (mappingTraceLock) {
        const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
        mappingTrace.vmidRelease(mach_absolute_time(), context, vmid0, vmid1);
        IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
    }
}

void mappingTraceTimestamp(void *scheduler, UInt64 index, const volatile UInt32 *writeback, UInt32 *consumer) {
    const auto *contexts = schedulerField<const UInt8 *>(scheduler, 0x58);
    const auto *context = contexts && index < 32 ? contexts + index * 0x98 : nullptr;
    const auto *channel = context ? schedulerField<const void *>(context, 8) : nullptr;
    const auto submitted = context ? schedulerField<UInt32>(context, 0x6c) : 0;
    const UInt32 consumerBefore = consumer ? __atomic_load_n(consumer, __ATOMIC_ACQUIRE) : UINT32_MAX;
    originalMappingTraceTimestamp(scheduler, index, writeback, consumer);
    const UInt32 consumerAfter = consumer ? __atomic_load_n(consumer, __ATOMIC_ACQUIRE) : UINT32_MAX;
    const UInt32 completedAfter = writeback ? __atomic_load_n(writeback, __ATOMIC_ACQUIRE) : UINT32_MAX;
    if (mappingTraceLock) {
        const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
        mappingTrace.fence(mach_absolute_time(), channel, static_cast<UInt32>(index), submitted,
                           completedAfter, consumerBefore, consumerAfter);
        IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
    }
}
#endif

constexpr RenoirDmaUnwire::WakeControl nativeWakeControl{
    gfxWakeRequired, acquireGfxWake, heldGfxAwake, releaseScopedGfxWake, readRetirementControl, directParentWake,
};

bool runGartMapping(void *mapping, const void *gart, UInt64 address, GartOperation operation, CommitMap run,
                    GartCompletion *completionOut = nullptr) {
    NativeGartOperation request{current_thread(), gart, address, operation};
    const ScopedVmInvocation invocation{gartOperationHead, request};
    const auto generation = translationEpoch();
    const auto *accelerator = operation == GartOperation::Release ?
        *reinterpret_cast<const void *const *>(static_cast<const UInt8 *>(mapping) + 0x88) : nullptr;
    const auto retirement = accelerator ? RenoirDmaUnwire::beginGartRelease(accelerator, mapping, generation) :
                                          RenoirVm::Ticket{};
    const bool result = run(mapping);
    if (request.completion == GartCompletion::Confirmed && (!generation || translationEpoch() != generation))
        request.completion = GartCompletion::Unconfirmed;
    if (completionOut)
        *completionOut = request.completion;
    if (retirement.request)
        RenoirDmaUnwire::endGartRelease(accelerator, mapping, retirement, {request.address, request.size},
                                       result && request.completion == GartCompletion::Confirmed);
    __atomic_fetch_add(&gartResults[static_cast<unsigned>(operation)][static_cast<unsigned>(request.completion)],
                       1, __ATOMIC_RELAXED);
#ifdef SURFACE_MAP_LIFETIME_TRACE
    const auto *task = *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(mapping) + 0x90);
    mappingTracePte(mapping, task, request.address, request.size, operation, request.completion,
                    request.batches, result);
#endif
    return result;
}

bool commitMap(void *mapping) {
    const bool result = [&]() -> bool {
    const RenoirAdmission::Producer producer;
    if (!producer.ready())
        return false;
    if (RenoirDmaUnwire::blocksMapping(mapping))
        return false;
    if (!mapGartFlushReturn || !vmAckLock)
        return originalCommitMap(mapping);
    const auto *bytes = static_cast<const UInt8 *>(mapping);
    const auto *task = *reinterpret_cast<const UInt8 *const *>(bytes + 0x90);
    // Context admissions take their inhibit at mapVA.
    if (task[0x268] == 1)
        return originalCommitMap(mapping);
    const auto *gart = *reinterpret_cast<const UInt8 *const *>(bytes + 0x118);
    const auto address = *reinterpret_cast<const UInt64 *>(bytes + 0x98);
    if (!gfxWakeRequired())
        return runGartMapping(mapping, gart, address, GartOperation::Commit, originalCommitMap);
    auto *hardware = gart ? *reinterpret_cast<void *const *>(gart + 0x10) : nullptr;
    return withMappingWake(hardware, [=] {
        return schedulerField<const void *>(mapping, 0x118) == gart &&
            schedulerField<const void *>(mapping, 0x90) == task &&
            schedulerField<UInt64>(mapping, 0x98) == address &&
            schedulerField<void *>(gart, 0x10) == hardware &&
            !RenoirDmaUnwire::blocksMapping(mapping);
    }, [=] { return runGartMapping(mapping, gart, address, GartOperation::Commit, originalCommitMap); });
    }();
#ifdef SURFACE_MAP_LIFETIME_TRACE
    mappingTraceCommit(mapping, result);
#endif
    return result;
}

bool mapContext(void *context, UInt64 address, void *backing, UInt64 offset, UInt64 size, UInt32 flags) {
#ifdef SURFACE_MAP_LIFETIME_TRACE
    uint64_t traceId = 0;
    if (mappingTraceLock) {
        UInt32 vmid0, vmid1;
        mappingTraceVmids(context, vmid0, vmid1);
        const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
        traceId = mappingTrace.mapBegin(mach_absolute_time(), context, backing, address, offset, size,
                                        flags, vmid0, vmid1);
        IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
    }
#endif
    const bool result = [&]() -> bool {
    const RenoirAdmission::Producer producer;
    if (!producer.ready())
        return false;
    if (RenoirDmaUnwire::blocksContextMap(context, backing, address, size))
        return false;
    if (!gfxWakeRequired())
        return originalMapContext(context, address, backing, offset, size, flags);
    const auto *vmm = *reinterpret_cast<const UInt8 *const *>(static_cast<const UInt8 *>(context) + 0x18);
    auto *hardware = vmm ? *reinterpret_cast<void *const *>(vmm + 0x10) : nullptr;
    return withMappingWake(hardware, [=] {
        return schedulerField<const void *>(context, 0x18) == vmm &&
            schedulerField<void *>(vmm, 0x10) == hardware &&
            !RenoirDmaUnwire::blocksContextMap(context, backing, address, size);
    }, [=] { return originalMapContext(context, address, backing, offset, size, flags); });
    }();
#ifdef SURFACE_MAP_LIFETIME_TRACE
    if (traceId)
        mappingTraceMapEnd(traceId, result, context);
#endif
    return result;
}

bool releaseMap(void *mapping) {
#ifdef SURFACE_MAP_LIFETIME_TRACE
    const auto *mapBytes = static_cast<const UInt8 *>(mapping);
    const auto *traceTask = *reinterpret_cast<const void *const *>(mapBytes + 0x90);
    const auto traceAddress = *reinterpret_cast<const UInt64 *>(mapBytes + 0x98);
    const auto traceSize = mappingTraceSize(mapping);
    const auto traceId = mappingTraceReleaseBegin(mapping, traceTask, traceAddress, traceSize);
#endif
    GartCompletion traceCompletion = GartCompletion::NoFlush;
    const bool result = [&]() -> bool {
    const auto *bytes = static_cast<const UInt8 *>(mapping);
    const auto *task = *reinterpret_cast<const UInt8 *const *>(bytes + 0x90);
    if (task[0x268] == 1) {
        const auto *accelerator = *reinterpret_cast<const void *const *>(bytes + 0x88);
        auto *context = *reinterpret_cast<void *const *>(task + 0x260);
        const RenoirDmaUnwire::SdmaReleaseScope settlement{accelerator, mapping, context};
        return originalReleaseMap(mapping);
    }
    const auto *gart = *reinterpret_cast<const void *const *>(bytes + 0x118);
    const auto address = *reinterpret_cast<const UInt64 *>(bytes + 0x98);
    return runGartMapping(mapping, gart, address, GartOperation::Release, originalReleaseMap, &traceCompletion);
    }();
#ifdef SURFACE_MAP_LIFETIME_TRACE
    if (traceId)
        mappingTraceReleaseEnd(traceId, result, static_cast<UInt32>(traceCompletion), traceTask);
#endif
    return result;
}

void flushGart(void *gart, UInt64 address, UInt64 size) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (caller != mapGartFlushReturn && caller != releaseGartFlushReturn) {
        originalFlushGart(gart, address, size);
        return;
    }
    auto *request = activeVmInvocation(gartOperationHead);
    const auto operation = caller == mapGartFlushReturn ? GartOperation::Commit : GartOperation::Release;
    if (!request || request->operation != operation || request->gart != gart || request->address != address ||
        request->flushing) {
        originalFlushGart(gart, address, size);
        return;
    }
    const bool duplicate = request->completion != GartCompletion::NoFlush;
    request->size = size;
    request->flushing = true;
    request->completion = GartCompletion::Unconfirmed;
    originalFlushGart(gart, address, size);
    request->flushing = false;
    if (duplicate || request->batches != 1)
        request->completion = GartCompletion::Unconfirmed;
}

void invalidateVm(void *vmm, const void *range, const void *context, UInt32 hubs) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    constexpr UInt32 bothHubs = 3;
    if (caller != gfx9GartBatchReturn || context || (hubs & bothHubs) != bothHubs ||
        (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & VmAckRoutes) != VmAckRoutes) {
        originalInvalidateVm(vmm, range, context, hubs);
        return;
    }
    NativeGartAck entry{current_thread(), vmm};
    const auto generation = translationEpoch();
    {
        ScopedVmInvocation invocation{gartAckHead, entry};
        originalInvalidateVm(vmm, range, context, hubs);
    }
    const bool confirmed = entry.attempted == bothHubs && entry.acknowledged == bothHubs && !entry.duplicate &&
        generation && translationEpoch() == generation;
    auto &count = confirmed ? gartConfirmed : gartUnconfirmed;
    __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
    if (mapGartFlushReturn && range) {
        auto *request = activeVmInvocation(gartOperationHead);
        if (request && request->flushing && request->gart) {
            const auto *const gpuRange = static_cast<const UInt64 *>(range);
            const auto *gartHardware = *reinterpret_cast<void *const *>(
                static_cast<const UInt8 *>(request->gart) + 0x10);
            const auto *vmmHardware = *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(vmm) + 0x10);
            if (gartHardware == vmmHardware && gpuRange[0] == request->address && gpuRange[1] == request->size) {
                ++request->batches;
                if (confirmed)
                    request->completion = GartCompletion::Confirmed;
            }
        }
    }
}

void prepareVm(void *vmm, UInt32 *packet, const void *info, bool forSdma) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    originalPrepareVm(vmm, packet, info, forSdma);
    if (caller != prepareVmReturn || forSdma)
        return;
    auto *entry = activeVmInvocation(vmAckHead);
    if (!entry || entry->vmm != vmm || entry->info != info || entry->state != VmAckState::Unobserved)
        return;

    // Native AMD_VM_INVALIDATE_REQUEST offsets 0x40 through 0x50.
    entry->requestRegister = packet[16];
    entry->requestValue = packet[17];
    entry->ackRegister = packet[18];
    entry->ackMask = packet[19];
    entry->expected = packet[20];
    if (entry->requestRegister && entry->requestRegister != UINT32_MAX &&
        entry->ackRegister && entry->ackRegister != UINT32_MAX && entry->ackMask &&
        entry->expected && !(entry->expected & ~entry->ackMask))
        entry->state = VmAckState::Prepared;
}

void writeVmRegister(void *registers, UInt32 index, UInt32 value) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const bool available = caller == vmWriteReturn && static_cast<const UInt8 *>(registers)[0x44] == 1;
    originalWriteVmRegister(registers, index, value);
    if (caller != vmWriteReturn)
        return;
    auto *entry = activeVmInvocation(vmAckHead);
    if (!entry || entry->registers != registers || entry->state == VmAckState::Unobserved ||
        index != entry->requestRegister)
        return;
    // Native consumes an invalidate flag for the first request. Reissues
    // may carry the same request with the flag already set.
    if (!available || ((value ^ entry->requestValue) & ~0x00800000u)) {
        entry->state = VmAckState::Invalid;
        return;
    }
    // MMHUB does not use the GFXHUB GRBM request readback workaround.
    entry->state = entry->hub == 0 ? VmAckState::Issued : VmAckState::Ordered;
}

UInt32 readVmRegister(void *registers, UInt32 index) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto value = originalReadVmRegister(registers, index);
    if (caller != vmOrderReadReturn && caller != vmAckReadReturn)
        return value;
    auto *entry = activeVmInvocation(vmAckHead);
    if (!entry || entry->registers != registers)
        return value;
    if (caller == vmOrderReadReturn && entry->state == VmAckState::Issued && index == entry->requestRegister) {
        entry->state = value == UINT32_MAX ? VmAckState::Invalid : VmAckState::Ordered;
    } else if (caller == vmAckReadReturn && entry->state == VmAckState::Ordered &&
               index == entry->ackRegister && value != UINT32_MAX && (value & entry->ackMask) == entry->expected) {
        entry->state = VmAckState::Acknowledged;
    }
    return value;
}

bool sampleSdmaAck(const RenoirDmaUnwire::LockedWorkloop &scope, const void *vmm, const void *channel,
                   RenoirVm::Ticket ticket, UInt32 hub, const RenoirSdma::HubRequest &request,
                   RenoirSdma::OrderedAck &sample) {
    if (!vmm || !channel || !scope.accelerator() || !originalReadVmRegister || translationEpoch() != ticket.generation)
        return false;
    const auto pointerAt = [](const void *object, size_t offset) {
        return *reinterpret_cast<void *const *>(static_cast<const UInt8 *>(object) + offset);
    };
    const auto *hardware = pointerAt(vmm, 0x10);
    if (!isNativeGfx9Hardware(hardware) || pointerAt(channel, 0x20) != hardware ||
        pointerAt(scope.accelerator(), 0x1a38) != hardware)
        return false;
    auto *registers = pointerAt(hardware, 0x370);
    auto *smu = __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE);
    if (!registers || static_cast<const UInt8 *>(registers)[0x44] != 1 ||
        sampleWakeState(smu) != RenoirWake::State::Awake)
        return false;

    return RenoirSdma::snapshotAck(ticket, channel, hub, request, [registers](UInt32 reg) {
        return originalReadVmRegister(registers, reg);
    }, sample) && translationEpoch() == ticket.generation;
}

void programVm(void *vmm, const void *request) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    auto *counter = &otherVmCalls;
    if (caller == gartVmReturn)
        counter = &gartVmCalls;
    else if (caller == maskedVmReturn)
        counter = &maskedVmCalls;
    __atomic_fetch_add(counter, 1, __ATOMIC_RELAXED);

    if (counter == &otherVmCalls || !request || readField(request, 0) > 1 ||
        (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & VmAckRoutes) != VmAckRoutes) {
        originalProgramVm(vmm, request);
        return;
    }

    const auto *hardware = *reinterpret_cast<const UInt8 *const *>(static_cast<const UInt8 *>(vmm) + 0x10);
    const auto *registers = hardware ? *reinterpret_cast<const void *const *>(hardware + 0x370) : nullptr;
    NativeVmAck entry{current_thread(), vmm, request, registers};
    entry.hub = readField(request, 0);
    const auto generation = translationEpoch();
    {
        ScopedVmInvocation invocation{vmAckHead, entry};
        originalProgramVm(vmm, request);
    }
    const bool acknowledged = entry.state == VmAckState::Acknowledged && generation && translationEpoch() == generation;
    auto &count = acknowledged ? vmAcknowledged[entry.hub] : vmAckUnconfirmed[entry.hub];
    __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
    if (caller == maskedVmReturn) {
        auto *batch = activeVmInvocation(gartAckHead);
        if (batch && batch->vmm == vmm) {
            const UInt32 hub = 1u << entry.hub;
            batch->duplicate |= (batch->attempted & hub) != 0;
            batch->attempted |= hub;
            if (acknowledged)
                batch->acknowledged |= hub;
        }
    }
}

UInt32 writeVmPacket(void *channel, UInt32 *destination, const void *range, const UInt32 *masks) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (destination)
        RenoirDmaUnwire::beginSdmaPacket(channel, range, caller == sdmaPacketReturn);
    const auto dwords = originalWriteVmPacket(channel, destination, range, masks);
    if (destination && dwords) {
        if (caller == sdmaPacketReturn)
            RenoirDmaUnwire::recordSdmaEmission(channel, destination, range, masks, dwords);
        __atomic_fetch_add(&vmDmaPackets, 1, __ATOMIC_RELAXED);
    }
    return dwords;
}

UInt32 writeSdmaVmProgram(void *channel, UInt32 *destination, const void *info) {
    if (destination)
        RenoirDmaUnwire::beginSdmaPacket(channel, nullptr, false);
    return originalWriteSdmaVmProgram(channel, destination, info);
}

void endVmUpdate(void *context) {
    originalEndVmUpdate(context);
    __atomic_fetch_add(&vmUpdateEnds, 1, __ATOMIC_RELAXED);
}

template <typename T>
T ttlField(const void *object, size_t offset) {
    return *reinterpret_cast<const T *>(static_cast<const UInt8 *>(object) + offset);
}

bool sampleSdmaIdle(const void *accelerator, const RenoirDmaUnwire::ScopedWakeHold &wake) {
    auto *hardware = ttlField<void *>(accelerator, 0x1a38);
    return __atomic_load_n(&nativeTtlServicesReady, __ATOMIC_ACQUIRE) && isNativeGfx9Hardware(hardware) &&
        wake.retirementReadiness() == RenoirWake::Result::Ready &&
        RenoirMode2::sdmaIdle(ttlField<const void *>(hardware, 0x338));
}

const char *replayIdleBlocker;
UInt64 replaySdmaBinding;

bool checkReplayConsumersIdle(const void *hardware) {
    auto *smu = __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE);
    UInt64 sdmaBinding = 0;
    const char *blocker = "ttl_service_layout";
    if (!isNativeGfx9Hardware(hardware))
        blocker = "gfx9_hardware";
    else if (__atomic_load_n(&nativeTtlServicesReady, __ATOMIC_ACQUIRE))
        blocker = sampleWakeState(smu) == RenoirWake::State::Awake
            ? RenoirMode2::replayConsumersBlocker(ttlField<const void *>(hardware, 0x338), &sdmaBinding) : "gfx_awake";
    __atomic_store_n(&replaySdmaBinding, sdmaBinding, __ATOMIC_RELAXED);
    __atomic_store_n(&replayIdleBlocker, blocker, __ATOMIC_RELEASE);
    return blocker == nullptr;
}

bool verifyRecoveredGart(const void *accelerator, const void *mapping, RenoirVm::GpuVaRange range) {
    constexpr UInt64 PageSize = 4096;
    if (!accelerator || !mapping || !range.valid() || ((range.start | range.size) & (PageSize - 1)) ||
        (ttlField<UInt32>(mapping, 0x10) & 4))
        return false;
    const auto *hardware = ttlField<const void *>(accelerator, 0x1a38);
    const auto *gart = ttlField<const void *>(mapping, 0x118);
    if (!isNativeGfx9Hardware(hardware) || !gart || ttlField<const void *>(hardware, 0x3a0) != gart ||
        ttlField<const void *>(gart, 0x10) != hardware ||
        ttlField<mach_vm_address_t>(gart, 0) != __atomic_load_n(&nativeGfx9GartVtable, __ATOMIC_ACQUIRE))
        return false;
    const auto aperture = ttlField<UInt64>(gart, 0x20);
    const auto bytes = ttlField<UInt64>(gart, 0x28);
    if (range.start < aperture || range.start - aperture >= bytes || range.size > bytes - (range.start - aperture))
        return false;
    const auto *primary = ttlField<const volatile UInt64 *>(gart, 0x50);
    const auto *mirror = ttlField<const volatile UInt64 *>(gart, 0x58);
    if (!primary && !mirror)
        return false;

    const auto dummy = ttlField<UInt64>(gart, 0x40);
    const auto first = (range.start - aperture) / PageSize;
    const auto end = first + range.size / PageSize;
    for (auto page = first; page < end; ++page) {
        if ((primary && __atomic_load_n(primary + page, __ATOMIC_ACQUIRE) != dummy) ||
            (mirror && __atomic_load_n(mirror + page, __ATOMIC_ACQUIRE) != dummy))
            return false;
    }
    return true;
}

void bindTtlMailboxOwner(const void *context);

bool initTtlHardware(void *ttl) {
    const auto initialized = originalInitTtlHardware(ttl);
    if (!initialized || !ttl || !gpuTrialOptIn("SurfaceRenoirEntryTrial"))
        return initialized;

    const auto *device = getTtlDevice(ttl);
    const auto *descriptor = device ? ttlField<const void *>(device, 0xe8) : nullptr;
    const auto *policy = descriptor ? ttlField<const UInt8 *>(descriptor, 0x38) : nullptr;
    const auto *ipi = getTtlIpi(ttl);
    const auto *smu = ipi ? getIpiSmu(ipi) : nullptr;
    UInt32 binding = 0;
    if (smu && ttlField<mach_vm_address_t>(smu, 0x40) == appleSmuResetDispatcher) {
        binding = 1;
        const auto *context = ttlField<const void *>(smu, 0x28);
        if (context) {
            const auto reset = ttlField<mach_vm_address_t>(context, 0x6e8);
            if (reset) {
                binding = reset >= hwLibsBase && reset - hwLibsBase < hwLibsSize ? 2 : 3;
                if (binding == 3 && nativeMode2ArgumentVerified &&
                    RenoirMode2::isBoundNootedRedCallback(reset)) {
                    binding = 4;
                    bindTtlMailboxOwner(context);
                }
            }
        }
    }
    // The presence bit distinguishes a valid all-clear policy from no sample.
    const UInt32 observed = policy ? 0x100 | (*policy & 0x64) |
                                      (ttlField<UInt64>(descriptor, 0) == 0x8e ? 0x80 : 0) : 0;
    __atomic_store_n(&ttlResetObservation, observed | (binding << 16), __ATOMIC_RELAXED);
    return initialized;
}

void updateUserDoorbell(void *queue, UInt64 value) {
    __atomic_fetch_add(&userDoorbellWrites, 1, __ATOMIC_RELAXED);
    originalUserDoorbell(queue, value);
    noteWakeSource(UserSource);
}

bool initUserQueueMemory(void *queue, void *task, void *accelerator, void *context) {
    noteFirst(firstUq);
    const auto result = originalUserQueueMemory(queue, task, accelerator, context);
    if (result)
        __atomic_fetch_add(&userQueueMemoryInits, 1, __ATOMIC_RELAXED);
    return result;
}

// Recheck at a live enable, under the existing serialized disabled-owner
// transaction. A valid boot sample alone cannot prove retained registers.
UInt32 enabledPg=UINT32_MAX,enabledControl=UINT32_MAX,enabledSafe=UINT32_MAX,enabledContextStep;
bool gc93ReadyForEnable(void *smu,bool enabled=false) {
    const auto mark=[enabled](unsigned step) {
        if(enabled) __atomic_store_n(&enabledContextStep,step,__ATOMIC_RELEASE);
    };
    mark(1);
    if (!gc93Pinned() || !readGcRegister || ml_at_interrupt_context()) return false;
    const auto check=[=] {
        auto *cail = __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE);
        if (!restoreOwner.current(cail, Restore::Verified) ||
            sampleWakeState(smu) != RenoirWake::State::Awake) return false;
        mark(2);
        const auto mc = __atomic_load_n(&reservedCsbMc, __ATOMIC_ACQUIRE);
        const auto bytes = __atomic_load_n(&reservedCsbBytes, __ATOMIC_RELAXED);
        const auto current = [=] { return restoreOwner.current(cail, Restore::Verified) &&
            currentCgpgReply() && (enabled ? confirmedWakeOwner(smu) : !gfxWakeRequired()); };
        const auto read = [=](UInt32 reg) { return current() ? readGcRegister(cail, reg) : UINT32_MAX; };
        // CAIL can leave the RLC stopped or still handling a safe-mode
        // request. The slowdown bits alone say nothing about either.
        const auto control=read(0xec00);
        const auto safe=read(0xec05);
        const auto pg=read(RlcPowerGatingRegister);
        __atomic_store_n(&liveRlcControl, control, __ATOMIC_RELEASE);
        __atomic_store_n(&liveRlcSafe, safe, __ATOMIC_RELEASE);
        __atomic_store_n(&liveRlcPg, pg, __ATOMIC_RELEASE);
        if(enabled) {
            __atomic_store_n(&enabledPg,pg,__ATOMIC_RELEASE);
            __atomic_store_n(&enabledControl,control,__ATOMIC_RELEASE);
            __atomic_store_n(&enabledSafe,safe,__ATOMIC_RELEASE);
        }
        mark(3);
        if (control==UINT32_MAX || !(control&1) || safe==UINT32_MAX || (safe&1) ||
            (schedulerField<UInt8>(cail,0xe37)&2) || !RenoirGc93::powerPolicy(pg,enabled)) return false;
        mark(4);
        const auto pointer = __atomic_load_n(&restoreRegisterValue, __ATOMIC_ACQUIRE);
        unsigned changed = UINT32_MAX;
        if (!pointer || !readFbDword || !RenoirRlc::compareImage(restoreReference, pointer, current,
                [=] { return read(JumpTableRegister); },
                [=](UInt32 offset) { return readFbDword(cail, offset, CpTableBlock); }, changed) ||
            changed || !current()) return false;
        mark(5);
        if (mc != schedulerField<UInt64>(cail, 0x6a8) || bytes != readField(cail, 0x5c8) ||
            read(JumpTableRegister) != __atomic_load_n(&restoreRegisterValue, __ATOMIC_RELAXED) ||
            !RenoirGc93::powerPolicy(read(RlcPowerGatingRegister),enabled)) return false;
        mark(6);
        const auto srm = read(RlcSrmControlRegister);
        if(srm==UINT32_MAX || !(srm&1)) return false;
        mark(7);
        if (
            RenoirGc93::check(read(MecDoorbellLower), read(MecDoorbellUpper), mc, bytes, read) ==
                RenoirGc93::Complete) {
            mark(8);
        } else return false;
        return current() && read(0xec00)==control &&
            read(0xec05)==safe && read(RlcPowerGatingRegister)==pg &&
            !(schedulerField<UInt8>(cail,0xe37)&2) && current() &&
            sampleWakeState(smu) == RenoirWake::State::Awake;
    };
    if (!enabled) return sampleDisabledOwner(smu,check);
    const auto revision=__atomic_load_n(&cgpgTransitionCount,__ATOMIC_ACQUIRE);
    return confirmedWakeOwner(smu) && check() && confirmedWakeOwner(smu) &&
        revision==__atomic_load_n(&cgpgTransitionCount,__ATOMIC_ACQUIRE);
}

void observeFirstAllow(void *smu, mach_vm_address_t caller) {
    if (!allowReturn || caller != allowReturn || !readSmuRegister || !readGcRegister ||
        __atomic_load_n(&smuIssued[1], __ATOMIC_RELAXED) || !gpuTrialOptIn("SurfaceRenoirEntryTrial"))
        return;
    UInt64 expected = 0;
    if (!__atomic_compare_exchange_n(&firstAllowTick, &expected, mach_absolute_time(), false,
                                     __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;

    unsigned owners=0;
    for (unsigned i=0;i<RenoirAdmission::OwnerCount;++i)
        if (__atomic_load_n(&RenoirAdmission::outstanding[i],__ATOMIC_ACQUIRE)) owners|=1u<<i;
    __atomic_store_n(&firstOwners,owners,__ATOMIC_RELEASE);
    __atomic_store_n(&firstAdmission,__atomic_load_n(&RenoirAdmission::state,__ATOMIC_ACQUIRE),__ATOMIC_RELEASE);
    unsigned checks = 1;
    if (smu && smu == __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE)) {
        checks |= 2;
        if (sampleWakeState(smu) == RenoirWake::State::Awake) {
            checks |= 4;
            auto *cail = __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE);
            const auto epoch = RenoirVm::hardwareResetEpoch.available();
            const RenoirVm::RlcAccess access{epoch};
            if (access.held && readFbDword && !ml_at_interrupt_context() &&
                __atomic_load_n(&publishAfterInit, __ATOMIC_ACQUIRE) && restoreOwner.check(cail)) {
                __atomic_store_n(&firstEpoch, epoch, __ATOMIC_RELEASE);
                const bool valid = sampleDisabledOwner(smu, [=, &checks] {
                    const auto current = [=] {
                        return restoreOwner.current(cail, Restore::Checking) &&
                            !__atomic_load_n(&smuIssued[1], __ATOMIC_ACQUIRE);
                    };
                    const auto address = __atomic_load_n(&restoreRegisterValue, __ATOMIC_RELAXED);
                    unsigned different = UINT32_MAX;
                    if (!address || !RenoirRlc::compareImage(restoreReference, address, current,
                            [=] { return readGcRegister(cail, JumpTableRegister); },
                            [=](UInt32 offset) { return readFbDword(cail, offset, CpTableBlock); }, different))
                        return false;
                    __atomic_store_n(&firstImage, different, __ATOMIC_RELEASE);
                    if (different || !current()) return false;
                    checks |= 8;
                    const auto read = [=](UInt32 reg) {
                        return current() ? readGcRegister(cail, reg) : UINT32_MAX;
                    };
                    if (RenoirGc93::powerPolicy(read(RlcPowerGatingRegister),false))
                        checks |= 16;
                    // Native GC initializer reads this same DWORD at 0x483a17a.
                    if (gateTrial && checks==31)
                        __atomic_store_n(&firstAutoPg,read(0xec55),__ATOMIC_RELEASE);
                    const auto srm = read(RlcSrmControlRegister);
                    if (srm != UINT32_MAX && (srm & 1))
                        checks |= 32;
                    const auto lo = read(MecDoorbellLower);
                    const auto hi = read(MecDoorbellUpper);
                    __atomic_store_n(&mecDoorbellReadback[0], lo, __ATOMIC_RELAXED);
                    __atomic_store_n(&mecDoorbellReadback[1], hi, __ATOMIC_RELAXED);
                    if (checks == 63 && gc93Pinned() && restoreOwner.current(cail, Restore::Checking)) {
                        const auto mc = schedulerField<UInt64>(cail, 0x6a8);
                        const auto bytes = readField(cail, 0x5c8);
                        const auto hardware = RenoirGc93::check(lo, hi, mc, bytes, [=](UInt32 reg) {
                            if (!current()) return UINT32_MAX;
                            const auto value = readGcRegister(cail, reg);
                            const unsigned slot = reg >= RenoirGc93::CsbLow ?
                                3 + reg - RenoirGc93::CsbLow : reg - RenoirGc93::Ring;
                            if (slot < 6) __atomic_store_n(&gcSnapshot[slot], value, __ATOMIC_RELEASE);
                            return value;
                        });
                        if (mc == __atomic_load_n(&reservedCsbMc, __ATOMIC_ACQUIRE) &&
                            bytes == __atomic_load_n(&reservedCsbBytes, __ATOMIC_RELAXED) &&
                            mc == schedulerField<UInt64>(cail, 0x6a8) && bytes == readField(cail, 0x5c8) &&
                            restoreOwner.current(cail, Restore::Checking))
                            __atomic_store_n(&gc93Checks, hardware, __ATOMIC_RELEASE);
                    }
                    __atomic_store_n(&mecDoorbellSampled, 1, __ATOMIC_RELEASE);
                    return checks == 63 && current() &&
                        __atomic_load_n(&gc93Checks, __ATOMIC_ACQUIRE) == RenoirGc93::Complete &&
                        sampleWakeState(smu) == RenoirWake::State::Awake;
                });
                restoreOwner.verify(cail, valid);
                __atomic_store_n(&firstVerified, unsigned(verifiedRestore()), __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&firstAllowChecks, checks, __ATOMIC_RELEASE);
}

// PowerPlay calls the native argument reader after some successful sends.
// Keep the software lease across that native continuation, including the
// startup query whose error path still reads the argument.
struct PowerPlayReplySite {
    mach_vm_address_t sendReturn;
    mach_vm_address_t readReturn;
    bool readAfterFailure;
};

using ReadMailboxArgument = UInt32 (*)(void *, UInt32 *);
ReadMailboxArgument originalReadMailboxArgument;
IOLock *powerPlayMailbox;
PowerPlayReplySite powerPlayReplySites[12]{};
bool powerPlayMailboxReady;
thread_t powerPlayMailboxThread;
void *powerPlayReplyOwner;
mach_vm_address_t powerPlayReplyReturn;

using TtlSendMessage = UInt32 (*)(const void *, UInt32);
using TtlSendParameter = UInt32 (*)(const void *, UInt32, UInt32);
using TtlReadRegister = UInt32 (*)(const void *, UInt32, UInt32, UInt32, UInt32);
TtlSendMessage originalTtlSend[2]{};
TtlSendParameter originalTtlSendParameter[2]{};
TtlReadRegister originalTtlReadRegister;
SendMessage originalPowerPlaySendWithoutWait;
mach_vm_address_t dummySmuTimeout;
mach_vm_address_t nootedRedTimeout, ttlParameterEntries[2], ttlReadRegisterEntry;
struct {
    mach_vm_address_t sendReturn;
    mach_vm_address_t readReturn;
} ttlReplySites[2]{};
const void *ttlReplyContext;
mach_vm_address_t ttlReplyReturn;
UInt64 ttlReplyReads;
const void *ttlMailboxContext;
const void *mailboxResetContext;
bool ttlMailboxRoutesReady;
const char *unsupportedMailboxWriter;
UInt32 unsupportedMailboxCommand;
bool unsupportedMailboxBeforeBinding;
const char *unsupportedMailboxCallbackImage;
UInt64 unsupportedMailboxCallbackOffset;

const char *ttlTimeoutBlocker(const void *context, mach_vm_address_t *unverifiedCallback = nullptr) {
    const auto rejected = [unverifiedCallback](const char *reason, mach_vm_address_t callback) {
        if (unverifiedCallback)
            *unverifiedCallback = callback;
        return reason;
    };
    const auto *cos = ttlField<const void *>(context, 0x10);
    const auto callback = ttlField<mach_vm_address_t>(context, 0x6f0);
    if (!cos)
        return "ttl_cos_missing";
    if (const auto notify = ttlField<mach_vm_address_t>(cos, 0x128))
        return rejected("ttl_cos_timeout_callback", notify);
    if (!callback || callback == nootedRedTimeout)
        return nullptr;
    if (callback != dummySmuTimeout)
        return rejected("ttl_smu_notify_callback", callback);
    if (const auto payload = ttlField<mach_vm_address_t>(context, 0x6f8))
        return rejected("ttl_smu_notify_payload", payload);
    return nullptr;
}

bool verifiedTtlTimeoutPath(const void *context) {
    return ttlTimeoutBlocker(context) == nullptr;
}

// The caller holds the mailbox lock. Keep the first rejected writer visible.
void rejectMailboxWriter(const char *reason, UInt32 command, mach_vm_address_t callback = 0) {
    if (!__atomic_load_n(&unsupportedMailboxWriter, __ATOMIC_ACQUIRE)) {
        const char *image = callback ? "unknown" : "none";
        UInt64 offset = 0;
        const auto redBase = __atomic_load_n(&nootedRedBase, __ATOMIC_ACQUIRE);
        if (hwLibsBase && callback >= hwLibsBase && callback - hwLibsBase < hwLibsSize) {
            image = "hwlibs";
            offset = callback - hwLibsBase;
        } else if (redBase && callback >= redBase && callback - redBase < nootedRedSize) {
            image = "nootedred";
            offset = callback - redBase;
        }
        __atomic_store_n(&unsupportedMailboxCommand, command, __ATOMIC_RELAXED);
        __atomic_store_n(&unsupportedMailboxCallbackImage, image, __ATOMIC_RELAXED);
        __atomic_store_n(&unsupportedMailboxCallbackOffset, offset, __ATOMIC_RELAXED);
        __atomic_store_n(&unsupportedMailboxBeforeBinding,
                         !__atomic_load_n(&ttlMailboxContext, __ATOMIC_ACQUIRE), __ATOMIC_RELAXED);
        __atomic_store_n(&unsupportedMailboxWriter, reason, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ttlMailboxContext, static_cast<const void *>(nullptr), __ATOMIC_RELEASE);
}

bool lockPowerPlayMailbox() {
    const auto thread = current_thread();
    if (__atomic_load_n(&powerPlayMailboxThread, __ATOMIC_ACQUIRE) == thread)
        return false;
    IOLockLock(powerPlayMailbox);
    __atomic_store_n(&powerPlayMailboxThread, thread, __ATOMIC_RELEASE);
    return true;
}

void unlockPowerPlayMailbox() {
    powerPlayReplyOwner = nullptr;
    powerPlayReplyReturn = 0;
    ttlReplyContext = nullptr;
    ttlReplyReturn = 0;
    __atomic_store_n(&powerPlayMailboxThread, thread_t{}, __ATOMIC_RELEASE);
    IOLockUnlock(powerPlayMailbox);
}

bool verifiedTtlReplyBinding() {
    const auto base = __atomic_load_n(&nootedRedBase, __ATOMIC_ACQUIRE);
    if (!base || !ttlReplySites[0].sendReturn || !ttlReplySites[1].sendReturn || !ttlReadRegisterEntry)
        return false;
    const auto *image = reinterpret_cast<const void *>(base);
    const auto send = ttlField<mach_vm_address_t>(image, 0x32a450);
    return send && (send == ttlParameterEntries[0] || send == ttlParameterEntries[1]) &&
        ttlField<mach_vm_address_t>(image, 0x32a460) == ttlReadRegisterEntry;
}

void bindTtlMailboxOwner(const void *context) {
    if (!__atomic_load_n(&ttlMailboxRoutesReady, __ATOMIC_ACQUIRE) || !lockPowerPlayMailbox())
        return;
    const bool safe = !__atomic_load_n(&unsupportedMailboxWriter, __ATOMIC_ACQUIRE) &&
        verifiedTtlTimeoutPath(context) && verifiedTtlReplyBinding();
    __atomic_store_n(&ttlMailboxContext, safe ? context : nullptr, __ATOMIC_RELEASE);
    unlockPowerPlayMailbox();
}

template <typename Send>
UInt32 sendTtlMailbox(const void *context, UInt32 command, bool mode2Command, mach_vm_address_t caller, Send send) {
    if (!context || !__atomic_load_n(&ttlMailboxRoutesReady, __ATOMIC_ACQUIRE))
        return send();

    const auto thread = current_thread();
    if (__atomic_load_n(&powerPlayMailboxThread, __ATOMIC_ACQUIRE) == thread) {
        // The native NootedRed Mode 2 callback enters the same transport
        // while the recovery owner already holds the mailbox.
        return mailboxResetContext == context && command == 0x1e && mode2Command &&
            verifiedTtlTimeoutPath(context) ? send() : 2;
    }
    if (!lockPowerPlayMailbox())
        return 2;
    mach_vm_address_t callback = 0;
    if (const auto *blocker = ttlTimeoutBlocker(context, &callback)) {
        rejectMailboxWriter(blocker, command, callback);
        unlockPowerPlayMailbox();
        return send();
    }
    const auto *bound = __atomic_load_n(&ttlMailboxContext, __ATOMIC_ACQUIRE);
    if (bound && context != bound)
        rejectMailboxWriter("ttl_context_mismatch", command);
    const auto result = send();
    if (command == 2 && result == 0 && verifiedTtlReplyBinding()) {
        for (const auto &site : ttlReplySites) {
            if (site.sendReturn == caller) {
                ttlReplyContext = context;
                ttlReplyReturn = site.readReturn;
                return result;
            }
        }
    }
    unlockPowerPlayMailbox();
    return result;
}

template <size_t Variant>
UInt32 sendTtlMessage(const void *context, UInt32 command) {
    return sendTtlMailbox(context, command, false, 0, [=] { return originalTtlSend[Variant](context, command); });
}

template <size_t Variant>
UInt32 sendTtlParameter(const void *context, UInt32 command, UInt32 parameter) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    return sendTtlMailbox(context, command, parameter == 2, caller, [=] {
        return originalTtlSendParameter[Variant](context, command, parameter);
    });
}

UInt32 readTtlRegister(const void *context, UInt32 index, UInt32 instance, UInt32 space, UInt32 flags) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto read = [=] { return originalTtlReadRegister(context, index, instance, space, flags); };
    if (!__atomic_load_n(&ttlMailboxRoutesReady, __ATOMIC_ACQUIRE) ||
        (caller != ttlReplySites[0].readReturn && caller != ttlReplySites[1].readReturn))
        return read();

    const bool owns = __atomic_load_n(&powerPlayMailboxThread, __ATOMIC_ACQUIRE) == current_thread();
    const bool paired = owns && ttlReplyReturn == caller;
    if (!owns && !lockPowerPlayMailbox())
        return read();
    const bool valid = paired && ttlReplyContext == context && index == 0x292 && !instance && space == 4 && !flags;
    if (!valid)
        rejectMailboxWriter("ttl_unpaired_argument", 2);
    const auto result = read();
    if (valid)
        __atomic_fetch_add(&ttlReplyReads, 1, __ATOMIC_RELAXED);
    if (!owns || paired)
        unlockPowerPlayMailbox();
    return result;
}

UInt16 sendPowerPlayWithoutWait(void *self, UInt32 command) {
    if (!__atomic_load_n(&powerPlayMailboxReady, __ATOMIC_ACQUIRE))
        return originalPowerPlaySendWithoutWait(self, command);
    if (!lockPowerPlayMailbox())
        return 0xff;
    // This entry does not wait for its own response. If a native caller
    // reaches it, withdraw Mode 2 mailbox eligibility before dispatch.
    rejectMailboxWriter("powerplay_no_wait", command);
    const auto result = originalPowerPlaySendWithoutWait(self, command);
    unlockPowerPlayMailbox();
    return result;
}

bool acquireMode2Mailbox(void *, const void *smu) {
    if (!smu || !__atomic_load_n(&ttlMailboxRoutesReady, __ATOMIC_ACQUIRE))
        return false;
    const auto *context = ttlField<const void *>(smu, 0x28);
    if (!context || context != __atomic_load_n(&ttlMailboxContext, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&powerPlayMailboxThread, __ATOMIC_ACQUIRE) == current_thread() ||
        !IOLockTryLock(powerPlayMailbox))
        return false;
    if (context != __atomic_load_n(&ttlMailboxContext, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&unsupportedMailboxWriter, __ATOMIC_ACQUIRE) || !verifiedTtlTimeoutPath(context) ||
        !verifiedTtlReplyBinding()) {
        IOLockUnlock(powerPlayMailbox);
        return false;
    }
    mailboxResetContext = context;
    __atomic_store_n(&powerPlayMailboxThread, current_thread(), __ATOMIC_RELEASE);
    return true;
}

void releaseMode2Mailbox(void *, const void *) {
    mailboxResetContext = nullptr;
    unlockPowerPlayMailbox();
}

template <typename Send>
UInt16 sendPowerPlayMailbox(void *self, mach_vm_address_t caller, Send send) {
    if (!__atomic_load_n(&powerPlayMailboxReady, __ATOMIC_ACQUIRE))
        return send();
    if (!lockPowerPlayMailbox())
        return 0xff;

    const auto response = send();
    for (const auto &site : powerPlayReplySites) {
        if (site.sendReturn == caller && (response == 1 || site.readAfterFailure)) {
            powerPlayReplyOwner = self;
            powerPlayReplyReturn = site.readReturn;
            return response;
        }
    }
    unlockPowerPlayMailbox();
    return response;
}

UInt32 readPowerPlayMailboxArgument(void *self, UInt32 *value) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (!__atomic_load_n(&powerPlayMailboxReady, __ATOMIC_ACQUIRE))
        return originalReadMailboxArgument(self, value);

    const bool owns = __atomic_load_n(&powerPlayMailboxThread, __ATOMIC_ACQUIRE) == current_thread();
    if (owns) {
        if (powerPlayReplyReturn != caller)
            return 0xff;
        const bool matchesOwner = powerPlayReplyOwner == self;
        const auto result = matchesOwner ? originalReadMailboxArgument(self, value) : 0xff;
        unlockPowerPlayMailbox();
        return result;
    }

    if (!lockPowerPlayMailbox())
        return 0xff;
    const auto result = originalReadMailboxArgument(self, value);
    unlockPowerPlayMailbox();
    return result;
}

void sampleActivity(UInt64 *out) {
    out[0]=__atomic_load_n(&softwareDispatches,__ATOMIC_RELAXED);
    out[1]=__atomic_load_n(&hardwareBuffers,__ATOMIC_RELAXED);
    out[2]=__atomic_load_n(&vmDmaPackets,__ATOMIC_RELAXED);
    out[3]=__atomic_load_n(&userDoorbellWrites,__ATOMIC_RELAXED);
    out[4]=__atomic_load_n(&videoCallbacks,__ATOMIC_RELAXED);
    out[5]=__atomic_load_n(&computeEvidence.published,__ATOMIC_RELAXED);
    out[6]=__atomic_load_n(&computeEvidence.completed,__ATOMIC_RELAXED);
    out[7]=__atomic_load_n(&RenoirAdmission::state,__ATOMIC_ACQUIRE);
}
#include "GateTrial.inc"
UInt16 sendMessage(void *self, UInt32 command) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (command == AllowGfxOff)
        observeFirstAllow(self, caller);
    if (command >= PowerUpGfx && command <= DisallowGfxOff)
        __atomic_store_n(&smuIssued[command - PowerUpGfx], mach_absolute_time(), __ATOMIC_RELAXED);
    // Sample only at the pinned native send site, before firmware can
    // wake the engine. No GC access is made in a non-awake state.
    if ((bootRestoreOnly || gateTrial) && command == DisallowGfxOff && caller && caller == disallowReturn &&
        vmAckLock && wakeObservationPending() && !ml_at_interrupt_context()) {
        auto *a = activeVmInvocation(wakeAcquireHead);
        if (a && a->locked && a->smu == self && a->powerPlayOwner == callbackOwner(self) &&
            a->before == 0 && verifiedRestore())
            a->priorState = sampleWakeState(self);
    }
    const auto response = sendPowerPlayMailbox(self, caller, [=] { return gateTrial ? GateTrial::send(self,command,caller) : originalSend(self, command); });
    if (command == PowerUpGfx && response == 1 && caller && caller == powerUpReturn && self &&
        self == __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&mappingAcquireActive, __ATOMIC_ACQUIRE)) {
            auto *mapping = activeVmInvocation(mappingAcquireHead);
            if (mapping && mapping->smu == self)
                mapping->powerUpAccepted = true;
        }
        if (__atomic_load_n(&wakeRequestPhase, __ATOMIC_ACQUIRE) == WakeRunning &&
            __atomic_load_n(&armedWakeCaller, __ATOMIC_ACQUIRE) == current_thread() &&
            __atomic_load_n(&wakeCheckResult, __ATOMIC_ACQUIRE) == static_cast<unsigned>(RenoirWake::Result::Ready)) {
            unsigned expected = 0;
            if (__atomic_compare_exchange_n(&recoveryCheckStarted, &expected, 1, false,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                __atomic_store_n(&recoveryState, static_cast<unsigned>(checkNativeWake(self)), __ATOMIC_RELAXED);
        }
    }
    if (command == DisallowGfxOff && response == 1 && caller == disallowReturn && vmAckLock &&
        wakeObservationPending()) {
        auto *acquire = activeVmInvocation(wakeAcquireHead);
        if (acquire && acquire->smu == self)
            acquire->requestedWake = true;
    }
    switch (command) {
        case PowerUpGfx:
        case AllowGfxOff:
        case DisallowGfxOff: {
            __atomic_store_n(&smuReplied[command - PowerUpGfx], mach_absolute_time(), __ATOMIC_RELAXED);
            auto &counts = messages[command - PowerUpGfx];
            __atomic_fetch_add(response == 1 ? &counts.accepted : &counts.rejected, 1, __ATOMIC_RELAXED);
            break;
        }
    }
    return response;
}

NativeWakeAcquire *activeWakeAcquire() {
    if (__atomic_load_n(&mappingAcquireActive, __ATOMIC_ACQUIRE)) {
        if (auto *mapping = activeVmInvocation(mappingAcquireHead))
            return mapping;
    }
    if (wakeObservationPending())
        return activeVmInvocation(wakeAcquireHead);
    return nullptr;
}

UInt32 lockPowerPlay(void *owner, UInt32 *state) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto result = originalLockPowerPlay(owner, state);
    if (result == 0x19 || !owner || !state || !vmAckLock)
        return result;
    if (caller == wakeAcquireLockReturn) {
        auto *acquire = activeWakeAcquire();
        if (acquire && acquire->powerPlayOwner == owner && acquire->state) {
            acquire->before = readField(acquire->state, RenoirInhibitCount);
            acquire->lockState = *state;
            acquire->locked = true;
        }
    }
    if (caller == wakeReleaseLockReturn &&
        __atomic_load_n(&mappingReleaseActive, __ATOMIC_ACQUIRE)) {
        auto *release = activeVmInvocation(mappingReleaseHead);
        if (release && release->powerPlayOwner == owner && release->state) {
            release->before = readField(release->state, RenoirInhibitCount);
            release->lockState = *state;
            release->locked = true;
        }
    }
    return result;
}

UInt32 unlockPowerPlay(void *owner, UInt32 state) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if ((caller == wakeReleaseUnlockReturn || caller == wakeReleaseErrorUnlockReturn) &&
        __atomic_load_n(&mappingReleaseActive, __ATOMIC_ACQUIRE)) {
        auto *release = activeVmInvocation(mappingReleaseHead);
        if (release && release->powerPlayOwner == owner && release->locked && release->lockState == state) {
            const auto after = readField(release->state, RenoirInhibitCount);
            release->decremented = release->before && after == release->before - 1;
        }
    }
    if (caller == wakeAcquireUnlockReturn && vmAckLock) {
        // PowerUpGfx reaches the same unlock without taking a reference.
        auto *acquire = activeWakeAcquire();
        if (acquire && acquire->powerPlayOwner == owner && acquire->locked && acquire->lockState == state) {
            const auto after = readField(acquire->state, RenoirInhibitCount);
            acquire->referenceTaken = acquire->before != UINT32_MAX && after == acquire->before + 1;
            acquire->locked = false;
        }
    }
    return originalUnlockPowerPlay(owner, state);
}

IOReturn controlPowerPlay(void *service, const UInt32 *operation, UInt32 *output) {
    const auto bytes = static_cast<const UInt8 *>(service);
    if (__atomic_load_n(&wakeRequestPhase, __ATOMIC_ACQUIRE) != WakeArmed ||
        !operation || *operation != 3 ||
        !*reinterpret_cast<void *const *>(bytes + 8))
        return originalPowerPlayControl(service, operation, output);

    const auto thread = current_thread();
    thread_t expected = nullptr;
    if (!__atomic_compare_exchange_n(&armedWakeCaller, &expected, thread, false,
                                     __ATOMIC_RELEASE, __ATOMIC_RELAXED))
        return originalPowerPlayControl(service, operation, output);
    const auto result = originalPowerPlayControl(service, operation, output);
    __atomic_store_n(&armedWakeCaller, nullptr, __ATOMIC_RELEASE);
    return result;
}

UInt32 invokeGfxOffControl(void *owner, UInt32 operation, UInt32 *output) {
    return withPowerTransition([=] { return originalGfxOffControl(owner, operation, output); });
}

UInt32 controlGfxOff(void *owner, UInt32 operation, UInt32 *output) {
    constexpr UInt32 AllowOperation = 2;
    constexpr UInt32 DisallowOperation = 3;
    constexpr UInt32 PowerUpOperation = 4;
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto *bytes = static_cast<const UInt8 *>(owner);
    auto *smu = owner && (operation == AllowOperation || operation == DisallowOperation)
        ? *reinterpret_cast<void *const *>(bytes + 0x88) : nullptr;
    if (operation == AllowOperation && caller == nativeControlReturn && smu &&
        __atomic_load_n(&mappingReleaseActive, __ATOMIC_ACQUIRE)) {
        auto *release = activeVmInvocation(mappingReleaseHead);
        if (release && release->smu == smu && release->powerPlayOwner == callbackOwner(smu)) {
            release->state = *reinterpret_cast<void *const *>(bytes + 0xa0);
            const auto result = invokeGfxOffControl(owner, operation, output);
            const bool succeeded = result == 1 && output && *output == 1;
            if (release->decremented)
                release->result = succeeded ? InhibitRelease::Released : InhibitRelease::ReleasedWithError;
            else if (release->locked || succeeded)
                release->result = InhibitRelease::Unconfirmed;
            return result;
        }
    }
    if (operation == DisallowOperation && caller == nativeControlReturn && smu &&
        __atomic_load_n(&mappingAcquireActive, __ATOMIC_ACQUIRE)) {
        auto *mapping = activeVmInvocation(mappingAcquireHead);
        if (mapping) {
            mapping->smu = smu;
            mapping->powerPlayOwner = callbackOwner(smu);
            mapping->state = *reinterpret_cast<void *const *>(bytes + 0xa0);
            const auto result = invokeGfxOffControl(owner, operation, output);
            if (mapping->referenceTaken && result == 1 && output && *output == 1 &&
                confirmedWakeOwner(smu)) {
                mapping->readiness = checkNativeWake(smu);
                if (mapping->readiness == RenoirWake::Result::TimedOut) {
                    // Keep the Disallow reference. PowerUp runs with the
                    // native inner lock after the Disallow handler unlocked it.
                    UInt32 wakeOutput = 0;
                    const auto wakeStatus = invokeGfxOffControl(owner, PowerUpOperation, &wakeOutput);
                    if (wakeStatus == 1 && wakeOutput == 1 && mapping->powerUpAccepted)
                        mapping->readiness = checkNativeWake(smu);
                }
            }
            return result;
        }
    }
    UInt32 result;
    if (operation == DisallowOperation && smu && vmAckLock &&
        smu == __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE) &&
        (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & WakeAcquireRoute) &&
        __atomic_load_n(&firstAllowChecks, __ATOMIC_ACQUIRE) == 63 && verifiedRestore() &&
        wakeObservationPending()) {
        const auto generation = RenoirVm::hardwareResetEpoch.available();
        const unsigned sources = BootSource | __atomic_load_n(&wakeSources, __ATOMIC_ACQUIRE);
        NativeWakeAcquire acquire{current_thread(), smu, callbackOwner(smu)};
        acquire.state = *reinterpret_cast<void *const *>(bytes + 0xa0);
        {
            ScopedVmInvocation invocation{wakeAcquireHead, acquire};
            result = invokeGfxOffControl(owner, operation, output);
        }
        if (acquire.requestedWake && acquire.referenceTaken && result == 1 && output && *output == 1) {
            const auto fresh = sources & ~__atomic_fetch_or(&wakeChecked, sources, __ATOMIC_ACQ_REL);
            unsigned expected = 0;
            const bool first = __atomic_compare_exchange_n(&wakeCheckStarted, &expected, 1, false,
                                                           __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
            if (fresh || first) {
                const auto ready = checkNativeWake(smu);
                if (first) __atomic_store_n(&wakeCheckResult, static_cast<unsigned>(ready), __ATOMIC_RELEASE);
                if ((bootRestoreOnly || gateTrial) && fresh) {
                    __atomic_fetch_add(&observedStates[static_cast<unsigned>(acquire.priorState)], 1u, __ATOMIC_RELAXED);
                    const RenoirVm::RlcAccess access{generation};
                    const bool valid = access.held && ready == RenoirWake::Result::Ready &&
                        acquire.powerPlayOwner == callbackOwner(smu) && verifiedRestore() &&
                        gc93ReadyForEnable(smu) && generation == RenoirVm::hardwareResetEpoch.available();
                    __atomic_fetch_or(valid ? &wakePassed : &wakeRejected, fresh, __ATOMIC_RELEASE);
                    if (valid && acquire.priorState == RenoirWake::State::Off)
                        __atomic_fetch_add(&restoredFromOff, 1u, __ATOMIC_RELEASE);
                }
            }
        }
    } else {
        result = invokeGfxOffControl(owner, operation, output);
    }
    if (operation != DisallowOperation || !owner || caller != nativeControlReturn ||
        result != 1 || !output || *output != 1)
        return result;
    if (!smu || smu != __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE))
        return result;

    __atomic_fetch_add(&eligibleWakeCallbacks, 1, __ATOMIC_RELAXED);
    unsigned expected = WakeArmed;
    const auto armedCaller = __atomic_load_n(&armedWakeCaller, __ATOMIC_ACQUIRE);
    if (armedCaller && armedCaller == current_thread() &&
        __atomic_load_n(&wakeRequestPhase, __ATOMIC_ACQUIRE) == WakeArmed &&
        __atomic_load_n(&cgpgDisabled, __ATOMIC_RELAXED) == 1 &&
        !__atomic_load_n(&cgpgEnabled, __ATOMIC_RELAXED) &&
        sampleWakeState(smu) == RenoirWake::State::Awake &&
        __atomic_compare_exchange_n(&wakeRequestPhase, &expected, WakeRunning, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        // The verified PowerPlay service caller still holds its outer lock.
        // The native Disallow has already released its inner PowerPlay lock.
        UInt32 testOutput = 0;
        const auto testStatus = invokeGfxOffControl(owner, PowerUpOperation, &testOutput);
        __atomic_store_n(&wakeRequestStatus, testStatus, __ATOMIC_RELAXED);
        __atomic_store_n(&wakeRequestOutput, testOutput, __ATOMIC_RELAXED);
        __atomic_store_n(&wakeRequestPhase, WakeReturned, __ATOMIC_RELEASE);
    }
    return result;
}

UInt16 sendParameter(void *self, UInt32 command, UInt32 parameter) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const bool startup = command == SetGfxCGPG && cgpgStartupReturn && disallowReturn &&
        caller == cgpgStartupReturn &&
        gpuTrialOptIn("SurfaceRenoirEntryTrial");
    // Startup runs before live RLC save/restore readiness and before the
    // accelerator can establish ownership of all of its dispatch routes.
    if (startup) {
        __atomic_store_n(&originalCgpgArgument,parameter,__ATOMIC_RELAXED);
        __atomic_store_n(&originalCgpgSeen,1u,__ATOMIC_RELEASE);
    }
    if (startup && parameter == 1)
        parameter = 0;
    if (startup && parameter == 0) {
        unsigned checks = 1;
        if (__atomic_load_n(&publishAfterInit, __ATOMIC_ACQUIRE))
            checks |= 2;
        const auto readTick = __atomic_load_n(&rlcReadTick, __ATOMIC_ACQUIRE);
        const auto handshake = __atomic_load_n(&rlcReadback, __ATOMIC_RELAXED);
        __atomic_store_n(&rlcAtEnable, handshake, __ATOMIC_RELAXED);
        if (readTick && RenoirGc93::powerPolicy(handshake,false) &&
            __atomic_load_n(&saveRestoreEnabled[0], __ATOMIC_RELAXED))
            checks |= 4;
        if (readSmuRegister && !__atomic_load_n(&smuIssued[1], __ATOMIC_RELAXED))
            checks |= 8;
        __atomic_store_n(&enableGate, checks, __ATOMIC_RELAXED);
    }
    if (command == SetGfxCGPG)
        __atomic_store_n(&cgpgIssued, mach_absolute_time(), __ATOMIC_RELAXED);
    const auto response = sendPowerPlayMailbox(self, caller, [=] {
        const auto send = [=] { return originalSendParameter(self, command, parameter); };
        if (command != SetGfxCGPG)
            return send();
        const bool serialized = __atomic_load_n(&powerPlayMailboxThread, __ATOMIC_ACQUIRE) == current_thread();
        const auto generation = RenoirVm::hardwareResetEpoch.available();
        const auto qualified = [=] {
            return (!gateTrial || __atomic_load_n(&hiqRouted,__ATOMIC_ACQUIRE)) &&
                directWakeQualified && gfxOffResidencyQualified && cgpgRestoreQualified && verifiedRestore() &&
                __atomic_load_n(&gc93Checks, __ATOMIC_ACQUIRE) == RenoirGc93::Complete &&
                generation && mappingsCurrent(generation) && queueOwnershipRequested &&
                __atomic_load_n(&queueOwnershipRouted, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&clientWakeRouted, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&videoSubmitRouted, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&videoContextTable, __ATOMIC_ACQUIRE) &&
                RenoirDmaUnwire::clientWakeBindingsReady() && videoDrained() && gc93ReadyForEnable(self) && videoDrained() &&
                generation == RenoirVm::hardwareResetEpoch.available();
        };
        return observeNativeCgpg(self, parameter, startup, serialized, send, qualified);
    });
    if (command == SetGfxCGPG) {
        __atomic_store_n(&cgpgReplied, mach_absolute_time(), __ATOMIC_RELAXED);
        __atomic_store_n(&lastCgpgReply, (UInt64(parameter) << 16) | response, __ATOMIC_RELAXED);
        auto &count = response != 1 ? cgpgRejected : parameter ? cgpgEnabled : cgpgDisabled;
        __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
    }
    return response;
}

UInt32 readField(const void *object, size_t offset) {
    return *reinterpret_cast<const UInt32 *>(static_cast<const UInt8 *>(object) + offset);
}

UInt32 queryLinkCaps(void *callbacks, void *info) {
    RenoirStartup::Event query{};
    RenoirStartup::Extra details{};
    const auto site=__atomic_load_n(&adapterLinkReturn,__ATOMIC_ACQUIRE);
    const bool matched=gateTrial && site && site==reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (matched) {
        startupPoint(query,mach_absolute_time());
        details.callerMatched=1;
        details.adapterSize=readField(info,0);
        details.maskBefore=readField(info,0xe8);
    }
    const auto result = originalQueryLinkCaps(callbacks, info);
    // The adapter dispatcher has already populated the power mask when it calls this helper.
    const auto family = readField(callbacks, 0x18);
    const auto mask = readField(info, 0xe8);
    if (matched) {
        details.maskAfter=mask;
        details.family=family;
        startupDone(4,query,details);
    }
    __atomic_store_n(&lastAdapterQuery, (UInt64(family) << 32) | mask, __ATOMIC_RELAXED);
    __atomic_fetch_add(&adapterQueries, 1, __ATOMIC_RELAXED);
    return result;
}

UInt32 initPowerGating(void *cail) {
    // These fields drive the native save/restore initializer selection.
    const auto family = readField(cail, 0x190);
    const auto revision = readField(cail, 0x19c);
    const auto result = originalInitPowerGating(cail);
    const auto entry = (UInt64(result) << 32) | (UInt64(UInt16(family)) << 16) | UInt16(revision);
    __atomic_store_n(&lastPowerGatingInit, entry, __ATOMIC_RELEASE);
    __atomic_fetch_add(&powerGatingInits, 1, __ATOMIC_RELAXED);
    return result;
}

void observeRestoreSource(void *cail) {
    if (!goldenSettings || !nativeRenoirUcodeInfo)
        return;
    const auto settings = static_cast<const UInt8 *>(goldenSettings(cail));
    if (!settings)
        return;
    const auto entries = *reinterpret_cast<const void *const *const *>(settings + 0x10);
    if (!entries)
        return;
    unsigned match = entries == nativeRenoirUcodeInfo ? 0x20 : 0;
    const auto nativeEntries = static_cast<const void *const *>(nativeRenoirUcodeInfo);
    UInt32 total = 0;
    for (unsigned i = 3; i < 8; ++i) {
        if (entries[i]) {
            const auto count = readField(entries[i], 0x24);
            if (count > 512 || total > 512 - count) {
                total = UINT32_MAX;
                break;
            }
            total += count;
            if (entries[i] == nativeEntries[i])
                match |= 1u << (i - 3);
        }
    }
    __atomic_store_n(&descriptorDwords, total, __ATOMIC_RELAXED);
    __atomic_store_n(&nativeDescriptors, match, __ATOMIC_RELAXED);
}

void observeMcRange(void *cail, UInt64 table, UInt64 span) {
    __atomic_store_n(&reservedCsbMc, 0, __ATOMIC_RELEASE);
    if (!queryMcRange)
        return;
    const UInt32 type = (readField(cail, 0xe34) & 0x400) ? 6 : 1;
    McRange range {};
    const auto result = queryMcRange(cail, &range, type);
    unsigned checks = 1;
    if (result == 0 && range.type == type && range.length) {
        checks |= 2;
        if (gc93Pinned() && reservedBlockBase && type == 1) {
            const auto bytes = readField(cail, 0x5c8);
            const auto csb = reservedBlockBase(cail, 2);
            const auto address = RenoirGc93::clearStateAddress(range.base, range.length, csb, bytes, table, span);
            __atomic_store_n(&reservedCsbBytes, bytes, __ATOMIC_RELAXED);
            __atomic_store_n(&reservedCsbMc, address, __ATOMIC_RELEASE);
        }
        if (table < range.length && span <= range.length - table)
            checks |= 4;
        if (table < UINT64_MAX - range.base) {
            const auto address = range.base + table;
            if (address && (address & 0xff) == 0 && (address >> 8) < UINT32_MAX) {
                checks |= 8;
                __atomic_store_n(&restoreRegisterValue, static_cast<UInt32>(address >> 8), __ATOMIC_RELAXED);
            }
        }
    }
    __atomic_store_n(&mcType, type, __ATOMIC_RELAXED);
    __atomic_store_n(&mcResult, result, __ATOMIC_RELAXED);
    __atomic_store_n(&mcChecks, checks, __ATOMIC_RELAXED);
}

void observeRestoreMapping(void *cail) {
    if (!reservedBlockBase || cail != __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE))
        return;
    const auto begin = __atomic_load_n(&cpLayoutBegin, __ATOMIC_RELAXED);
    const auto end = __atomic_load_n(&cpLayoutEnd, __ATOMIC_RELAXED);
    const auto history = reservedBlockBase(cail, 1);
    const auto table = reservedBlockBase(cail, 6);
    unsigned checks = 1;
    if (begin < end)
        checks |= 2;
    if (history != UINT64_MAX && table != UINT64_MAX)
        checks |= 4;
    if (table == begin)
        checks |= 8;
    if (table != UINT64_MAX && (table & 0xff) == 0)
        checks |= 16;
    if (begin < end && table >= begin && table < end && end - table >= 2048)
        checks |= 32;
    __atomic_store_n(&mappingChecks, checks, __ATOMIC_RELAXED);
    if (checks == 0x3f) {
        observeRestoreSource(cail);
        observeMcRange(cail, table, end - begin);
    }
}

bool gpuTrialOptIn(const char *key);
bool restoreFirmwareMatches() {
    auto entry = IORegistryEntry::fromPath("IODeviceTree:/PCI0@0/GP17@8,1/IGPU@0");
    if (!entry)
        return false;
    auto property = entry->copyProperty("SWIP_Firmware_Info");
    entry->release();
    const auto versions = OSDynamicCast(OSDictionary, property);
    static constexpr struct {
        const char *key;
        UInt32 version;
    } expected[] = {
        {"CE Version", 80}, {"PFP Version", 196}, {"ME Version", 167},
        {"MEC Version", 480}, {"RLC Version", 60}
    };
    bool match = versions != nullptr;
    if (versions) {
        for (const auto &field : expected) {
            auto value = OSDynamicCast(OSNumber, versions->getObject(field.key));
            if (!value || value->unsigned32BitValue() != field.version) {
                match = false;
                break;
            }
        }
    }
    if (property)
        property->release();
    return match;
}

unsigned validateRestoreCopy(void *cail, UInt32 flags) {
    if (flags != 0x302 || !gpuTrialOptIn("SurfaceRenoirCopyTrial"))
        return 0;
    if (!writeFbDword || !readFbDword || !gc93Pinned() ||
        !__atomic_load_n(&reservedCsbMc, __ATOMIC_ACQUIRE))
        return 1;
    if (__atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE) != cail ||
        __atomic_load_n(&reserveApplied, __ATOMIC_RELAXED) != 1 ||
        __atomic_load_n(&reserveCpSpan, __ATOMIC_RELAXED) != sizeof(restoreReference) ||
        __atomic_load_n(&mappingChecks, __ATOMIC_RELAXED) != 0x3f ||
        __atomic_load_n(&mcChecks, __ATOMIC_RELAXED) != 0xf ||
        __atomic_load_n(&mcType, __ATOMIC_RELAXED) != 1)
        return 3;
    if (__atomic_load_n(&cgpgIssued, __ATOMIC_RELAXED) ||
        __atomic_load_n(&smuIssued[1], __ATOMIC_RELAXED) ||
        __atomic_load_n(&jumpRegisterWrites, __ATOMIC_RELAXED))
        return 7;
    if (!restoreFirmwareMatches())
        return 15;
    return 31;
}

void testRestoreCopy(void *cail, UInt32 flags) {
    const auto checks = validateRestoreCopy(cail, flags);
    __atomic_store_n(&copyChecks, checks, __ATOMIC_RELAXED);
    unsigned expected = 0;
    if (checks != 31 || !__atomic_compare_exchange_n(&copyStarted, &expected, 1, false,
                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;

    unsigned mismatches = 0;
    if (!readGcRegister || !originalWriteRegister ||
        !RenoirRlc::loadImage(restoreReference,
            [cail] { return restoreOwner.current(cail, Restore::Initializing) &&
                !__atomic_load_n(&jumpRegisterWrites, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&cgpgIssued, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&smuIssued[1], __ATOMIC_ACQUIRE); },
            [cail] { return readGcRegister(cail, JumpTableRegister); },
            [cail](UInt32 offset) { return readFbDword(cail, offset, CpTableBlock); },
            [cail](UInt32 offset, UInt32 word) { writeFbDword(cail, offset, word, CpTableBlock); },
            mismatches)) {
        restoreOwner.revoke();
        return;
    }
    __atomic_store_n(&copyMismatches, mismatches, __ATOMIC_RELAXED);
    __atomic_store_n(&copyDwords, arrsize(restoreReference), __ATOMIC_RELEASE);
}

void writeRegister(void *cail, UInt32 reg, UInt32 value);

unsigned validateRestorePointer(void *cail, UInt32 flags) {
    if (flags != 0x302 || !gpuTrialOptIn("SurfaceRenoirPublishTrial"))
        return 0;
    if (!readGcRegister || !originalWriteRegister ||
        __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE) != cail)
        return 1;
    if (__atomic_load_n(&copyDwords, __ATOMIC_ACQUIRE) != arrsize(restoreReference) ||
        __atomic_load_n(&copyMismatches, __ATOMIC_RELAXED) != 0 ||
        __atomic_load_n(&mcChecks, __ATOMIC_RELAXED) != 0xf ||
        !__atomic_load_n(&restoreRegisterValue, __ATOMIC_RELAXED))
        return 3;
    if (__atomic_load_n(&cgpgIssued, __ATOMIC_RELAXED) ||
        __atomic_load_n(&smuIssued[1], __ATOMIC_RELAXED) ||
        __atomic_load_n(&jumpRegisterWrites, __ATOMIC_RELAXED))
        return 7;
    if (readGcRegister(cail, JumpTableRegister) != 0)
        return 15;
    return 31;
}

void testRestorePointer(void *cail, UInt32 flags) {
    const auto checks = validateRestorePointer(cail, flags);
    __atomic_store_n(&publishChecks, checks, __ATOMIC_RELAXED);
    unsigned expected = 0;
    if (checks != 31 || !__atomic_compare_exchange_n(&publishStarted, &expected, 1, false,
                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;

    const auto address = __atomic_load_n(&restoreRegisterValue, __ATOMIC_RELAXED);
    if (!restoreOwner.current(cail, Restore::Initializing)) return;
    writeRegister(cail, JumpTableRegister, address);
    if (!restoreOwner.current(cail, Restore::Initializing)) return;
    const auto readback = readGcRegister(cail, JumpTableRegister);
    __atomic_store_n(&publishVerified, readback == address, __ATOMIC_RELEASE);
}

bool isRenoir(const void *cail);
void initGfxPowerGating(void *cail, UInt32 flags) {
    const bool restoring = isRenoir(cail) && restoreOwner.begin(cail);
    observeRestoreMapping(cail);
    if (restoring && gpuTrialOptIn("SurfaceRenoirCopyTrial")) {
        const RenoirVm::RlcAccess access{RenoirVm::hardwareResetEpoch.available()};
        if (!access.held) restoreOwner.revoke();
        if (access.held && restoreOwner.current(cail, Restore::Initializing))
            testRestoreCopy(cail, flags);
        if (access.held && restoreOwner.current(cail, Restore::Initializing))
            testRestorePointer(cail, flags);
    }
    __atomic_store_n(&gcEntered, mach_absolute_time(), __ATOMIC_RELAXED);
    __atomic_store_n(&gfxPowerGatingFlags, flags, __ATOMIC_RELAXED);
    originalInitGfxPowerGating(cail, flags);
    bool published = false;
    if (restoring && restoreOwner.current(cail, Restore::Initializing) &&
        __atomic_load_n(&publishVerified, __ATOMIC_ACQUIRE) && readGcRegister &&
        cail == __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE)) {
        const auto expected = __atomic_load_n(&restoreRegisterValue, __ATOMIC_RELAXED);
        const RenoirVm::RlcAccess access{RenoirVm::hardwareResetEpoch.available()};
        unsigned changed = 0;
        published = access.held && expected && readFbDword &&
            RenoirRlc::compareImage(restoreReference, expected,
                [cail] { return restoreOwner.current(cail, Restore::Initializing) &&
                    !__atomic_load_n(&cgpgIssued, __ATOMIC_ACQUIRE) &&
                    !__atomic_load_n(&smuIssued[1], __ATOMIC_ACQUIRE); },
                [cail] { return readGcRegister(cail, JumpTableRegister); },
                [cail](UInt32 offset) { return readFbDword(cail, offset, CpTableBlock); },
                changed) && !changed;
        __atomic_store_n(&postInitDifferences, published || changed ? changed : UINT32_MAX, __ATOMIC_RELEASE);
    }
    if (restoring) {
        restoreOwner.published(cail, published);
        __atomic_store_n(&publishAfterInit, restoreOwner.current(cail, Restore::Published), __ATOMIC_RELEASE);
    }
    observeHandshake(cail);
    __atomic_store_n(&gcReturned, mach_absolute_time(), __ATOMIC_RELAXED);
    __atomic_fetch_add(&gfxPowerGatingCalls, 1, __ATOMIC_RELEASE);
}

bool isRenoir(const void *cail) {
    return cail && readField(cail, 0x190) == 0x8e && readField(cail, 0x19c) == 0x92;
}

bool gpuTrialOptIn(const char *key) {
    auto entry = IORegistryEntry::fromPath("IODeviceTree:/PCI0@0/GP17@8,1/IGPU@0");
    if (!entry)
        return false;
    auto gpu = OSDynamicCast(IOPCIDevice, entry);
    bool enabled = false;
    if (gpu && gpu->configRead32(0) == 0x16361002 && gpu->configRead32(0x2c) == 0x00511414 &&
        gpu->configRead8(0x08) == 0xe1) {
        auto property = gpu->copyProperty(key);
        auto data = OSDynamicCast(OSData, property);
        constexpr UInt8 optIn[] = {1, 0, 0, 0};
        enabled = data && data->getLength() == sizeof(optIn) &&
            memcmp(data->getBytesNoCopy(), optIn, sizeof(optIn)) == 0;
        if (property)
            property->release();
    }
    entry->release();
    return enabled;
}

UInt32 getGatingFlags(void *cail) {
    const auto flags = originalGetGatingFlags(cail);
    if (reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0)) == reserveFlagsReturn &&
        isRenoir(cail)) {
        __atomic_store_n(&reserveFlags, flags, __ATOMIC_RELAXED);
        __atomic_fetch_add(&reserveFlagsReads, 1, __ATOMIC_RELEASE);
        // Only the native reservation owner sees bit 2. Its size, alignment,
        // mapping, and error checks still run. GC init and PowerPlay see native flags.
        // Do not change native reservation flags on a partial installation.
        constexpr unsigned required = 2 | 4 | 32 | 128 | 512 | 2048 | 4096;
        if (flags == 0x302 && gc93Pinned() && readGcRegister && readSmuRegister &&
            writeFbDword && readFbDword && reservedBlockBase && queryMcRange &&
            cgpgStartupReturn && allowReturn && disallowReturn &&
            (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & required) == required &&
            gpuTrialOptIn("SurfaceRenoirReserveTrial") && gpuTrialOptIn("SurfaceRenoirEntryTrial") &&
            gpuTrialOptIn("SurfaceRenoirCopyTrial") && gpuTrialOptIn("SurfaceRenoirPublishTrial")) {
            __atomic_fetch_add(&reserveApplied, 1, __ATOMIC_RELAXED);
            return flags | 4;
        }
    }
    return flags;
}

UInt32 reserveRlc(void *cail, void *layout, void *reservation) {
    const bool tracked = isRenoir(cail);
    if (tracked) {
        restoreOwner.reserve(cail);
        __atomic_store_n(&reserveEntered, mach_absolute_time(), __ATOMIC_RELAXED);
    }
    const auto result = originalReserveRlc(cail, layout, reservation);
    if (tracked) {
        UInt64 span = UINT64_MAX;
        if (result == 0 && layout) {
            const auto fields = static_cast<const UInt8 *>(layout);
            const auto begin = *reinterpret_cast<const UInt64 *>(fields + 0x460);
            const auto end = *reinterpret_cast<const UInt64 *>(fields + 0x458);
            if (end >= begin) {
                span = end - begin;
                __atomic_store_n(&cpLayoutBegin, begin, __ATOMIC_RELAXED);
                __atomic_store_n(&cpLayoutEnd, end, __ATOMIC_RELAXED);
                __atomic_store_n(&reservedLayoutOwner, cail, __ATOMIC_RELEASE);
            }
        }
        __atomic_store_n(&reserveCpSpan, span, __ATOMIC_RELAXED);
        __atomic_store_n(&reserveResult, result, __ATOMIC_RELAXED);
        restoreOwner.reserved(!result && span == sizeof(restoreReference));
        __atomic_store_n(&reserveReturned, mach_absolute_time(), __ATOMIC_RELEASE);
    }
    return result;
}

void initJumpTable(void *cail) {
    const bool tracked = isRenoir(cail);
    if (tracked)
        __atomic_store_n(&jumpEntered, mach_absolute_time(), __ATOMIC_RELAXED);
    originalInitJumpTable(cail);
    if (tracked)
        __atomic_store_n(&jumpReturned, mach_absolute_time(), __ATOMIC_RELAXED);
}

void writeRegister(void *cail, UInt32 reg, UInt32 value) {
    const bool protectedReg = reg == JumpTableRegister || reg == RlcPowerGatingRegister ||
        reg == RlcSrmControlRegister;
    bool programming = false;
    if (protectedReg && cail == __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE) &&
        restoreOwner.exposed()) {
        // Only native startup programming, never a pointer replacement,
        // a save/restore disable, or a write after the first Allow.
        programming = ((reg == RlcPowerGatingRegister && !(value & 0x8000)) ||
            (reg == RlcSrmControlRegister && (value & 1))) && value != UINT32_MAX &&
            !__atomic_load_n(&firstAllowTick, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&smuIssued[1], __ATOMIC_ACQUIRE) &&
            readGcRegister && restoreOwner.program(cail);
        if (!programming) restoreOwner.revoke();
    }
    const auto slot=gateTrial && reg==RlcPowerGatingRegister &&
        cail && cail==__atomic_load_n(&reservedLayoutOwner,__ATOMIC_ACQUIRE) ?
        startupEvidence.reservePg() : 3u;
    RenoirStartup::Event write;
    if (slot<3) {
        write={};
        startupPoint(write,mach_absolute_time());
        write.pg=value;
    }
    originalWriteRegister(cail, reg, value);
    if (slot<3) startupDone(slot,write);
    if (programming) {
        const auto mask = reg == RlcPowerGatingRegister ? RenoirGc93::PowerPolicyMask : 1u;
        const RenoirVm::RlcAccess access{RenoirVm::hardwareResetEpoch.available()};
        const auto observed = access.held && restoreOwner.current(cail, Restore::Programming) ?
            readGcRegister(cail, reg) : UINT32_MAX;
        restoreOwner.programmed(cail, observed != UINT32_MAX && !((observed ^ value) & mask) &&
            !__atomic_load_n(&firstAllowTick, __ATOMIC_ACQUIRE));
        __atomic_fetch_add(&startupWrites, 1u, __ATOMIC_RELAXED);
    }
    if (reg == JumpTableRegister && isRenoir(cail)) {
        __atomic_store_n(&jumpAddressClass, value == UINT32_MAX ? 2u : value != 0, __ATOMIC_RELAXED);
        __atomic_store_n(&lastJumpRegisterWrite, mach_absolute_time(), __ATOMIC_RELAXED);
        __atomic_fetch_add(&jumpRegisterWrites, 1, __ATOMIC_RELAXED);
    } else if (reg == RlcPowerGatingRegister && isRenoir(cail)) {
        __atomic_store_n(&rlcPowerFlags, value & RenoirGc93::PowerPolicyMask, __ATOMIC_RELAXED);
        __atomic_fetch_add(&rlcControlWrites, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&rlcWriteTick, mach_absolute_time(), __ATOMIC_RELAXED);
        observeHandshake(cail);
    } else if ((reg == MecDoorbellLower || reg == MecDoorbellUpper) && isRenoir(cail)) {
        __atomic_fetch_add(&mecDoorbellWrites[reg - MecDoorbellLower], 1, __ATOMIC_RELAXED);
    }
}

UInt32 readRegister(void *powerPlay, UInt32 reg) {
    const auto value = originalReadRegister(powerPlay, reg);
    if (reg == SmuGfxStatus && value != UINT32_MAX &&
        reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0)) == statusReadReturn) {
        const auto state = (value >> 1) & 3;
        const auto now = mach_absolute_time();
        UInt64 unset = 0;
        __atomic_compare_exchange_n(&firstNativeState[state], &unset, now, false,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        __atomic_store_n(&lastNativeState[state], now, __ATOMIC_RELAXED);
        __atomic_fetch_add(&nativeSamples[state], 1, __ATOMIC_RELAXED);
    }
    return value;
}

void enableSaveRestore9_0(void *cail, UInt32 enable) {
    if (!enable && cail == __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE) &&
        restoreOwner.exposed()) restoreOwner.revoke();
    originalEnableSaveRestore9_0(cail, enable);
    __atomic_fetch_add(enable ? &saveRestoreEnabled[0] : &saveRestoreDisabled[0], 1, __ATOMIC_RELAXED);
}

void enableSaveRestore9_2_1(void *cail, UInt32 enable) {
    if (!enable && cail == __atomic_load_n(&reservedLayoutOwner, __ATOMIC_ACQUIRE) &&
        restoreOwner.exposed()) restoreOwner.revoke();
    originalEnableSaveRestore9_2_1(cail, enable);
    __atomic_fetch_add(enable ? &saveRestoreEnabled[1] : &saveRestoreDisabled[1], 1, __ATOMIC_RELAXED);
}

bool matches(mach_vm_address_t address, mach_vm_address_t base, size_t size,
             size_t offset, const UInt8 *expected, size_t count) {
    return address >= base && address - base < size && offset <= size - (address - base)
        && count <= size - (address - base) - offset
        && memcmp(reinterpret_cast<const void *>(address + offset), expected, count) == 0;
}

template <typename Function, typename Original, size_t Count>
bool traceRoute(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size,
                unsigned bit, const char *symbol, const UInt8 (&signature)[Count],
                Function replacement, Original &original) {
    patcher.clearError();
    const auto address = patcher.solveSymbol(id, symbol, base, size, true);
    if (gateTrial && bit==8) {
        // cailQueryAdapterInfo calls this helper then returns its saved status.
        static constexpr UInt8 callSite[]={0x48,0x89,0xdf,0x4c,0x89,0xf6,0xe8,0x99,0xfd,0xff,0xff,0x44,0x89,0xf8};
        if (matches(address,base,size,0x25c,callSite,sizeof(callSite)))
            __atomic_store_n(&adapterLinkReturn,address+0x267,__ATOMIC_RELEASE);
    }
    if (gateTrial && bit==(1u<<16)) {
        static constexpr UInt8 text[]={
#include "RtBytes.inc"
        };
        if (matches(address,base,size,0,text,sizeof(text)))
            GateTrial::put(GateTrial::submitReturn,address+0xf0);
    }
    KernelPatcher::RouteRequest route{symbol, replacement, original};
    if (!matches(address, base, size, 0, signature, Count) ||
        !patcher.routeMultiple(id, &route, 1, base, size))
        return false;
    if (bit)
        __atomic_fetch_or(&installed, bit, __ATOMIC_RELEASE);
    return true;
}

bool routeQueueMapping(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    constexpr char prepare[] = "__ZN27AMDRadeonX5000_AMDUserQueue12prepareQueueEv";
    constexpr char complete[] = "__ZN27AMDRadeonX5000_AMDUserQueue13completeQueueEv";
    static constexpr UInt8 prepareEntry[] = {
        0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x83,0xec,0x20,0xb3,1,0x80,0xbf,0x18,1,0,0,0,0x0f,0x85,7,1,0,0};
    static constexpr UInt8 completeEntry[] = {
        0x55,0x48,0x89,0xe5,0x53,0x50,0x48,0x89,0xfb,0x48,0xc7,0x87,0xd0,0,0,0,0,0,0,0};
    static constexpr UInt8 managerSet[] = {0x41,0xc6,0x86,0x18,1,0,0,1};
    static constexpr UInt8 managerClear[] = {0xc6,0x83,0x18,1,0,0,0};
    static constexpr UInt8 publish[] = {0x48,0x8b,0x45,0xe0,0x49,0x89,0x86,0xd0,0,0,0,0xeb,0x24};
    static constexpr UInt8 cleanup[] = {0x4c,0x89,0xf7,0xe8,0x79,0xfd,0xff,0xff};
    patcher.clearError();
    const auto start = patcher.solveSymbol(id, prepare, base, size, true);
    patcher.clearError();
    const auto end = patcher.solveSymbol(id, complete, base, size, true);
    if (start != end + 0x166 ||
        !matches(start, base, size, 0, prepareEntry, sizeof(prepareEntry)) ||
        !matches(start, base, size, 0xb6, managerSet, sizeof(managerSet)) ||
        !matches(start, base, size, 0xf0, publish, sizeof(publish)) ||
        !matches(start, base, size, 0x119, cleanup, sizeof(cleanup)) ||
        !matches(end, base, size, 0x3a, managerClear, sizeof(managerClear)))
        return false;
    return traceRoute(patcher, id, base, size, 0, complete, completeEntry,
                      completeUserQueue, originalCompleteUserQueue) &&
           traceRoute(patcher, id, base, size, 0, prepare, prepareEntry,
                      prepareUserQueue, originalPrepareUserQueue);
}

void routeMappingWake(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    constexpr auto required = ProgramVmRoute | VmAckRoutes | GartAckRoute;
    if ((__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & required) != required)
        return;
    static constexpr UInt8 nativeAcquireEntry[] = {
        0x80, 0xbf, 0xb8, 0x06, 0x02, 0x00, 0x01, 0x75, 0x3c, 0x55, 0x48, 0x89, 0xe5, 0x48,
        0x83, 0xec, 0x10, 0x48, 0x8d, 0x4d, 0xf8, 0xc7, 0x01, 0x03
    };
    static constexpr UInt8 nativeReleaseEntry[] = {
        0x80, 0xbf, 0xb8, 0x06, 0x02, 0x00, 0x01, 0x75, 0x3c, 0x55, 0x48, 0x89, 0xe5, 0x48,
        0x83, 0xec, 0x10, 0x48, 0x8d, 0x4d, 0xf8, 0xc7, 0x01, 0x02
    };
    static constexpr UInt8 cpuMapEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50,
        0x48, 0x89, 0xfb, 0x48, 0x8b, 0x87, 0x90, 0x00, 0x00, 0x00, 0x80, 0xb8, 0x68, 0x02,
        0x00, 0x00, 0x01
    };
    static constexpr UInt8 gartMapFields[] = {
        0x48, 0x8b, 0xbb, 0x18, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x73, 0x18, 0x48, 0x8b, 0x93,
        0x98, 0x00, 0x00, 0x00
    };
    static constexpr UInt8 dmaMapEntry[] = {
        0x48, 0x39, 0xb7, 0x80, 0x00, 0x00, 0x00, 0x76, 0x03, 0x31, 0xc0, 0xc3, 0x55, 0x48,
        0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54
    };
    static constexpr UInt8 updateFlushCall[] = {
        0x49, 0x8b, 0x0f, 0x4c, 0x89, 0xff, 0x4c, 0x8b, 0x75, 0xb8, 0x4c, 0x89, 0xf6, 0x48,
        0x89, 0xc2, 0xff, 0x91, 0x98, 0x01, 0x00, 0x00
    };
    static constexpr UInt8 clearFlushCall[] = {
        0x49, 0x8b, 0x07, 0x4c, 0x89, 0xff, 0x4c, 0x89, 0xf6, 0x48, 0x89, 0xda, 0xff, 0x90,
        0x98, 0x01, 0x00, 0x00
    };
    static constexpr UInt8 releaseMapEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48,
        0x8b, 0x87, 0x90, 0x00, 0x00, 0x00, 0x80, 0xb8, 0x68, 0x02, 0x00, 0x00, 0x01
    };
    static constexpr UInt8 releaseMapFields[] = {
        0x4c, 0x8b, 0xb3, 0x18, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x03, 0x4c, 0x8b, 0xbb, 0x98,
        0x00, 0x00, 0x00, 0x48, 0x89, 0xdf, 0xff, 0x90, 0x68, 0x01, 0x00, 0x00, 0x49, 0x8b,
        0x0e, 0x48, 0x8b, 0x89, 0x38, 0x01, 0x00, 0x00
    };
    static constexpr UInt8 gartFlushEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x18, 0x49,
        0x89, 0xd6, 0x49, 0x89, 0xf7, 0x48, 0x89, 0xfb
    };
    const auto solve = [&](const char *symbol) {
        patcher.clearError();
        return patcher.solveSymbol(id, symbol, base, size, true);
    };
    const auto disable = solve("__ZN28AMDRadeonX5000_AMDRTHardware13disableGfxOffEv");
    const auto enable = solve("__ZN28AMDRadeonX5000_AMDRTHardware12enableGfxOffEv");
    const auto table = solve("__ZTV30AMDRadeonX5000_AMDGFX9Hardware");
    if (!matches(disable, base, size, 0, nativeAcquireEntry, sizeof(nativeAcquireEntry)) ||
        !matches(enable, base, size, 0, nativeReleaseEntry, sizeof(nativeReleaseEntry)) ||
        !table || table < base || table - base >= size || size - (table - base) < 0x408)
        return;

    const auto vtable = table + 2 * sizeof(void *);
    if (*reinterpret_cast<const mach_vm_address_t *>(vtable + 0x3e8) != disable ||
        *reinterpret_cast<const mach_vm_address_t *>(vtable + 0x3f0) != enable)
        return;

    nativeDisableGfxOff = reinterpret_cast<NativeGfxInhibit>(disable);
    nativeEnableGfxOff = reinterpret_cast<NativeGfxInhibit>(enable);
    __atomic_store_n(&nativeGfx9HardwareVtable, vtable, __ATOMIC_RELEASE);
    static constexpr char mapSymbol[] = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap22commitIntoGPUPageTableEv";
    const auto commit = solve(mapSymbol);
    static constexpr char contextSymbol[] =
        "__ZN29AMDRadeonX5000_AMDHWVMContext5mapVAEyP13IOAccelMemoryyyN24AMDRadeonX5000_IAMDHWVMM10VmMapFlagsE";
    static constexpr char flushSymbol[] = "__ZN28AMDRadeonX5000_AMDGFX9HWGart24flushAndInvalidateCachesEyy";
    static constexpr char releaseSymbol[] = "__ZN32AMDRadeonX5000_AMDAccelMemoryMap23releaseFromGPUPageTableEv";
    const auto context = solve(contextSymbol);
    const auto update = solve("__ZN24AMDRadeonX5000_AMDHWGart15updatePageTableEP16IOAccelSysMemoryybb");
    const auto clear = solve("__ZN24AMDRadeonX5000_AMDHWGart14clearPageTableEyy");
    const auto gartTable = solve("__ZTV28AMDRadeonX5000_AMDGFX9HWGart");
    const auto release = solve(releaseSymbol);
    if (!matches(commit, base, size, 0xb2, gartMapFields, sizeof(gartMapFields)) ||
        !matches(context, base, size, 0, dmaMapEntry, sizeof(dmaMapEntry)) ||
        !matches(update, base, size, 0x197, updateFlushCall, sizeof(updateFlushCall)) ||
        !matches(clear, base, size, 0xfc, clearFlushCall, sizeof(clearFlushCall)) ||
        !matches(release, base, size, 0xd6, releaseMapFields, sizeof(releaseMapFields)) ||
        !traceRoute(patcher, id, base, size, 0, flushSymbol, gartFlushEntry, flushGart, originalFlushGart))
        return;
    mapGartFlushReturn = update + 0x197 + sizeof(updateFlushCall);
    releaseGartFlushReturn = clear + 0xfc + sizeof(clearFlushCall);
    static constexpr UInt8 clearPageStores[] = {
        0x49, 0x8b, 0x4f, 0x50, 0x48, 0x85, 0xc9, 0x74, 0x1d, 0x85, 0xc0, 0x74, 0x3e,
        0x48, 0x8d, 0x0c, 0xd1, 0x89, 0xc6, 0x49, 0x8b, 0x7f, 0x40, 0x45, 0x31, 0xc0,
        0x4a, 0x89, 0x3c, 0xc1, 0x49, 0xff, 0xc0, 0x4c, 0x39, 0xc6, 0x75, 0xf4,
        0x49, 0x8b, 0x4f, 0x58, 0x48, 0x85, 0xc9, 0x74, 0x1c, 0x85, 0xc0, 0x74, 0x18,
        0x48, 0x8d, 0x0c, 0xd1, 0x89, 0xc0, 0x49, 0x8b, 0x57, 0x40, 0x31, 0xf6,
        0x48, 0x89, 0x14, 0xf1, 0x48, 0xff, 0xc6, 0x48, 0x39, 0xf0, 0x75, 0xf4,
    };
    constexpr size_t GartAddressPoint = 2 * sizeof(mach_vm_address_t);
    if (gartTable >= base && gartTable - base < size &&
        size - (gartTable - base) >= GartAddressPoint + 0x138 + sizeof(mach_vm_address_t) &&
        ttlField<mach_vm_address_t>(reinterpret_cast<const void *>(gartTable), GartAddressPoint + 0x138) == clear &&
        matches(clear, base, size, 0xb1, clearPageStores, sizeof(clearPageStores))) {
        __atomic_store_n(&nativeGfx9GartVtable, gartTable + GartAddressPoint, __ATOMIC_RELEASE);
        RenoirDmaUnwire::setRecoveredGartVerifier(verifyRecoveredGart);
    }

    KernelPatcher::RouteRequest contextRoute{contextSymbol, mapContext, originalMapContext};
    // The first instruction is relocatable. The following short conditional
    // is not relocatable by Lilu's trampoline, so do not allow a long patch.
    patcher.clearError();
    if (patcher.routeMultipleShort(id, &contextRoute, 1, base, size) &&
        traceRoute(patcher, id, base, size, 0, mapSymbol, cpuMapEntry, commitMap, originalCommitMap) &&
        traceRoute(patcher, id, base, size, 0, releaseSymbol, releaseMapEntry, releaseMap, originalReleaseMap)) {
        RenoirDmaUnwire::setGartReleaseTarget(release);
        __atomic_fetch_or(&installed, 1u << 31, __ATOMIC_RELEASE);
#ifdef SURFACE_MAP_LIFETIME_TRACE
        constexpr char AssignVmidSymbol[] =
            "__ZN23AMDRadeonX5000_AMDHWVMM10assignVMIDEP30AMDRadeonX5000_IAMDHWVMContextRjP30AMDRadeonX5000_AMDAccelChannelPP12IOAccelEventPb";
        constexpr char ReleaseVmidSymbol[] =
            "__ZN23AMDRadeonX5000_AMDHWVMM11releaseVMIDEP30AMDRadeonX5000_IAMDHWVMContext";
        constexpr UInt8 AssignEntry[] = {
            0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x48
        };
        constexpr UInt8 AssignSelector[] = {
            0x47,0x8b,0xb4,0xa6,0x18,0x01,0x00,0x00,0x44,0x89,0x33,0x45,0x85,0xf6,0x75,0x72
        };
        constexpr UInt8 AssignReplace[] = {
            0x49,0x81,0xc0,0x90,0x00,0x00,0x00,0x4a,0x8b,0x3c,0x07,0x48,0x85,0xff,0x74,0x10
        };
        constexpr UInt8 ReleaseEntry[] = {
            0x8b,0x97,0x9c,0x0a,0x00,0x00,0x85,0xd2,0x74,0x4d,0x55,0x48,0x89,0xe5
        };
        const auto assign = solve(AssignVmidSymbol);
        const auto releaseVmid = solve(ReleaseVmidSymbol);
        if (matches(assign, base, size, 0, AssignEntry, sizeof(AssignEntry)) &&
            matches(assign, base, size, 0x40, AssignSelector, sizeof(AssignSelector)) &&
            matches(assign, base, size, 0x84, AssignReplace, sizeof(AssignReplace)) &&
            matches(releaseVmid, base, size, 0, ReleaseEntry, sizeof(ReleaseEntry))) {
            KernelPatcher::RouteRequest vmidRoutes[] = {
                {AssignVmidSymbol, mappingTraceAssignVmid, originalMappingTraceAssignVmid},
                {ReleaseVmidSymbol, mappingTraceReleaseVmid, originalMappingTraceReleaseVmid},
            };
            if (patcher.routeMultipleShort(id, vmidRoutes, arrsize(vmidRoutes), base, size))
                __atomic_store_n(&mappingTraceVmidRouted, true, __ATOMIC_RELEASE);
        }

        constexpr char TimestampSymbol[] =
            "__ZN29AMDRadeonX5000_AMDSWScheduler16timestampUpdatedEmPVKjPj";
        constexpr UInt8 TimestampEntry[] = {
            0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x81,0xec,
            0x28,0x01,0x00,0x00
        };
        if (!originalSchedulerTimestamp &&
            traceRoute(patcher, id, base, size, 0, TimestampSymbol, TimestampEntry,
                       mappingTraceTimestamp, originalMappingTraceTimestamp))
            __atomic_store_n(&mappingTraceTimestampRouted, true, __ATOMIC_RELEASE);
#endif
    }
}

void routePowerPlayMailbox(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size,
                           mach_vm_address_t send, mach_vm_address_t sendParameter) {
    constexpr char ReadArgument[] = "_Renoir_ReadArgFromSmc";
    constexpr UInt8 ReadEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xf3, 0x49, 0x89, 0xfe, 0x48, 0x8b, 0x3f,
    };
    struct Pair {
        ptrdiff_t offset;
        size_t length;
        UInt64 hash;
        bool parameter;
        bool readAfterFailure;
    };
    constexpr Pair NativePairs[] = {
        {-0x8316, 0x26, 0x7be7f2a5ad6fd78dull, true, false},
        {-0x829d, 0x1f, 0x437c6d6f3fd91d4bull, true, false},
        {-0x74db, 0x1b, 0x376242aa33f3c869ull, false, false},
        {-0x73ea, 0x1b, 0xec425e07575d7b33ull, false, false},
        {-0x3d30, 0x26, 0x80ee6596c0ac5b72ull, true, false},
        {-0x2d99, 0x1f, 0xf1e0efa638adbbc2ull, false, false},
        {-0x261a, 0x1f, 0x4620289b17b01302ull, false, false},
        {-0x25db, 0x1f, 0x9ea5e6fe91bd5863ull, false, false},
        {-0x24e3, 0x1f, 0xf0d13481c7bbe6b6ull, false, false},
        {-0x1e6b, 0x81, 0xd68b0beab253ca01ull, false, true},
        {0x9b5, 0x1a, 0xbf340210dfc372fcull, false, false},
        {0xb00, 0x1e, 0xf989ba71ff113114ull, false, false},
    };
    static_assert(arrsize(NativePairs) == arrsize(powerPlayReplySites));
    if ((__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & 6u) != 6u || !send || !sendParameter)
        return;
    patcher.clearError();
    const auto read = patcher.solveSymbol(id, ReadArgument, base, size, true);
    if (!matches(read, base, size, 0, ReadEntry, sizeof(ReadEntry)))
        return;

    const auto callTarget = [](const UInt8 *call) -> mach_vm_address_t {
        int32_t displacement = 0;
        __builtin_memcpy(&displacement, call + 1, sizeof(displacement));
        return reinterpret_cast<mach_vm_address_t>(call + 5) + static_cast<mach_vm_address_t>(displacement);
    };
    for (size_t index = 0; index < arrsize(NativePairs); ++index) {
        const auto &pair = NativePairs[index];
        const auto address = read + static_cast<mach_vm_address_t>(pair.offset);
        if (address < base || address - base > size || pair.length > size - (address - base))
            return;
        const auto *code = reinterpret_cast<const UInt8 *>(address);
        UInt64 hash = 14695981039346656037ull;
        for (size_t byte = 0; byte < pair.length; ++byte)
            hash = (hash ^ code[byte]) * 1099511628211ull;
        const auto *readCall = code + pair.length - 5;
        if (hash != pair.hash || code[0] != 0xe8 || *readCall != 0xe8 ||
            callTarget(code) != (pair.parameter ? sendParameter : send) || callTarget(readCall) != read)
            return;
        powerPlayReplySites[index] = {address + 5, address + pair.length, pair.readAfterFailure};
    }

    auto *lock = IOLockAlloc();
    if (!lock)
        return;
    KernelPatcher::RouteRequest route{ReadArgument, readPowerPlayMailboxArgument, originalReadMailboxArgument};
    if (!patcher.routeMultiple(id, &route, 1, base, size)) {
        IOLockFree(lock);
        return;
    }
    powerPlayMailbox = lock;
    __atomic_store_n(&powerPlayMailboxReady, true, __ATOMIC_RELEASE);
}

void routeTtlMailbox(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    if (!__atomic_load_n(&powerPlayMailboxReady, __ATOMIC_ACQUIRE))
        return;
    constexpr char Plain[] = "_smu_9_0_send_message";
    constexpr char Parameter[] = "_smu_9_0_send_message_with_parameter";
    constexpr char PlainVariant[] = "_smu_9_0_1_send_message";
    constexpr char ParameterVariant[] = "_smu_9_0_1_send_message_with_parameter";
    constexpr char NoWait[] = "_Renoir_SendMsgToSmcWithoutWaiting";
    constexpr char ReadRegister[] = "_smu_cgs_read_register";
    constexpr UInt8 PlainEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x89, 0xf3, 0x49, 0x89, 0xfe,
    };
    constexpr UInt8 ParameterEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x89, 0xd3, 0x41, 0x89, 0xf6, 0x49, 0x89,
        0xff,
    };
    constexpr UInt8 TimeoutCallback[] = {
        0x48, 0x8b, 0x43, 0x10, 0x48, 0x8b, 0x88, 0x28, 0x01, 0x00, 0x00, 0x41, 0xbe, 0x03, 0x00, 0x00, 0x00,
    };
    constexpr UInt8 TimeoutEvent[] = {
        0x48, 0x8d, 0x75, 0xe0, 0x48, 0xc7, 0x46, 0x08, 0, 0, 0, 0, 0x48, 0xb8, 0x10, 0, 0, 0,
        0x0b, 0, 0, 0, 0x48, 0x89, 0x06, 0x48, 0x89, 0xdf, 0x31, 0xd2, 0xe8, 0xb4, 0x2b, 0, 0,
    };
    constexpr UInt8 NotifyEvent[] = {
        0x49, 0x89, 0xf6, 0x48, 0x85, 0xf6, 0x0f, 0x84, 0xc1, 0, 0, 0, 0x41, 0x83, 0x3e, 0x10,
        0x0f, 0x85, 0xb7, 0, 0, 0, 0x48, 0x89, 0xfb, 0x48, 0x83, 0xbf, 0xf0, 0x06, 0, 0, 0,
    };
    constexpr UInt8 NotifyDispatch[] = {
        0x48, 0x89, 0xdf, 0x4c, 0x89, 0xf6, 0x4c, 0x89, 0xfa, 0xff, 0x93, 0xf0, 0x06, 0, 0,
    };
    constexpr UInt8 DummyCallback[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x8b, 0x87, 0xf8, 0x06, 0x00, 0x00, 0x48, 0x85, 0xc0,
    };
    constexpr UInt8 ReadEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x4c, 0x8b, 0x4f, 0x08, 0x80, 0xbf, 0xd0, 0x02, 0, 0, 0, 0x74, 0x13,
    };
    constexpr UInt8 RedNotifyEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x8b, 0x4e, 0x04, 0x83, 0xf9, 0x0c, 0x72, 0x23};
    constexpr UInt8 RedTimeoutBranch[] = {0xd1, 0xc9, 0x31, 0xc0, 0x83, 0xf9, 0x05, 0x77, 0x4a};
    constexpr UInt8 RedTimeoutReturn[] = {0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d, 0xc3};
    constexpr UInt8 RedVersionQuery[] = {
        0xbe, 2, 0, 0, 0, 0x31, 0xd2, 0xff, 0x15, 0x41, 0x44, 0x2f, 0, 0x85, 0xc0, 0x75, 0x1c,
        0x4c, 0x89, 0xf7, 0xbe, 0x92, 2, 0, 0, 0x31, 0xd2, 0xb9, 4, 0, 0, 0, 0x45, 0x31, 0xc0,
        0xff, 0x15, 0x35, 0x44, 0x2f, 0,
    };
    constexpr UInt8 RedFirmwareQuery[] = {
        0xbe, 2, 0, 0, 0, 0x31, 0xd2, 0xff, 0x15, 0xf6, 0x43, 0x2f, 0, 0x85, 0xc0, 0x75, 0x23,
        0x4c, 0x89, 0xf7, 0xbe, 0x92, 2, 0, 0, 0x31, 0xd2, 0xb9, 4, 0, 0, 0, 0x45, 0x31, 0xc0,
        0x41, 0x89, 0xc6, 0xff, 0x15, 0xe7, 0x43, 0x2f, 0,
    };
    const auto solve = [&](const char *symbol) {
        patcher.clearError();
        return patcher.solveSymbol(id, symbol, base, size, true);
    };
    const auto timeout = solve("_smu_cos_wait_for");
    const auto notify = solve("_smu_event_notify");
    const auto dummy = solve("_dummy_smu_notify_event");
    const auto parameter = solve(Parameter);
    const auto parameterVariant = solve(ParameterVariant);
    const auto readRegister = solve(ReadRegister);
    if (!matches(solve(Plain), base, size, 0, PlainEntry, sizeof(PlainEntry)) ||
        !matches(parameter, base, size, 0, ParameterEntry, sizeof(ParameterEntry)) ||
        !matches(solve(PlainVariant), base, size, 0, PlainEntry, sizeof(PlainEntry)) ||
        !matches(parameterVariant, base, size, 0, ParameterEntry, sizeof(ParameterEntry)) ||
        !matches(solve(NoWait), base, size, 0, PlainEntry, sizeof(PlainEntry)) ||
        !matches(readRegister, base, size, 0, ReadEntry, sizeof(ReadEntry)) ||
        !matches(timeout, base, size, 0xae, TimeoutCallback, sizeof(TimeoutCallback)) ||
        !matches(timeout, base, size, 0x8b, TimeoutEvent, sizeof(TimeoutEvent)) ||
        timeout + 0xae + 0x2bb4 != notify ||
        !matches(notify, base, size, 0x18, NotifyEvent, sizeof(NotifyEvent)) ||
        !matches(notify, base, size, 0x7a, NotifyDispatch, sizeof(NotifyDispatch)) ||
        !matches(dummy, base, size, 0, DummyCallback, sizeof(DummyCallback)))
        return;

    const auto red = __atomic_load_n(&nootedRedBase, __ATOMIC_ACQUIRE);
    if (!red || nootedRedSize < 0x32a468 ||
        !matches(red, red, nootedRedSize, 0x35e90, RedNotifyEntry, sizeof(RedNotifyEntry)) ||
        !matches(red, red, nootedRedSize, 0x35ec1, RedTimeoutBranch, sizeof(RedTimeoutBranch)) ||
        !matches(red, red, nootedRedSize, 0x35f14, RedTimeoutReturn, sizeof(RedTimeoutReturn)) ||
        !matches(red, red, nootedRedSize, 0x36002, RedVersionQuery, sizeof(RedVersionQuery)) ||
        !matches(red, red, nootedRedSize, 0x3604d, RedFirmwareQuery, sizeof(RedFirmwareQuery)))
        return;

    KernelPatcher::RouteRequest routes[] = {
        {Plain, sendTtlMessage<0>, originalTtlSend[0]},
        {Parameter, sendTtlParameter<0>, originalTtlSendParameter[0]},
        {PlainVariant, sendTtlMessage<1>, originalTtlSend[1]},
        {ParameterVariant, sendTtlParameter<1>, originalTtlSendParameter[1]},
        {NoWait, sendPowerPlayWithoutWait, originalPowerPlaySendWithoutWait},
        {ReadRegister, readTtlRegister, originalTtlReadRegister},
    };
    if (!patcher.routeMultiple(id, routes, base, size))
        return;
    dummySmuTimeout = dummy;
    // Apple's timeout passes event 16 with data 11. The verified NootedRed
    // branch rotates 11 above its write cases and returns without reentry.
    nootedRedTimeout = red + 0x35e90;
    ttlParameterEntries[0] = parameter;
    ttlParameterEntries[1] = parameterVariant;
    ttlReadRegisterEntry = readRegister;
    ttlReplySites[0] = {red + 0x3600f, red + 0x3602b};
    ttlReplySites[1] = {red + 0x3605a, red + 0x36079};
    static constexpr RenoirMode2::MailboxExclusion nativeMailbox{acquireMode2Mailbox, releaseMode2Mailbox};
    RenoirMode2::bindMailboxExclusion(nativeMailbox);
    __atomic_store_n(&ttlMailboxRoutesReady, true, __ATOMIC_RELEASE);
}

#include "RenoirDpm.inc"

#include "VideoFenceRoutes.inc"
void bindVideoContext(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    // Verify the actual address point installed by newVideoContext's
    // Navi10 constructor, not just a matching class name.
    patcher.clearError();
    const auto table = patcher.solveSymbol(id, "__ZTV36AMDRadeonX6000_AMDNavi10VideoContext", base, size, true);
    patcher.clearError();
    const auto ctor = patcher.solveSymbol(id, "__ZN36AMDRadeonX6000_AMDNavi10VideoContextC1Ev", base, size, true);
    constexpr UInt8 install[] = {0x48,0x8d,0x05,0x84,0x3a,0x12,0,0x48,0x89,0x03};
    if (table < base || table-base >= size || size-(table-base) < 24 ||
        !matches(ctor,base,size,0x19,install,sizeof(install)) ||
        ctor+0x20+0x123a84 != table+16) return;
    __atomic_store_n(&videoContextTable,reinterpret_cast<const void *>(table+16),__ATOMIC_RELEASE);
    routeVideoFences(patcher,id,base,size);
}

bool routeVideoSubmit(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    constexpr char submit[] = "__ZN15IOAccelContext219submit_data_buffersEP33IOAccelContextSubmitDataBuffersInP34IOAccelContextSubmitDataBuffersOutyPy";
    constexpr UInt8 entry[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,
        0x58,0x48,0x83,0xbf,0xa0,5,0,0,0,0x0f,0x84,0x5c,1,0,0};
    constexpr UInt8 owner1[] = {0x4c,0x8b,0xa3,0xa8,5,0,0,0x4d,0x8d,0xac,0x24,0x90,0,0,0};
    constexpr UInt8 owner2[] = {0x4c,0x8b,0xab,0xa8,5,0,0,0x4d,0x8d,0xbd,0x90,0,0,0};
    constexpr UInt8 busy1[] = {0x4c,0x89,0xe7,0xe8,0x8d,0xb4,3,0};
    constexpr UInt8 busy2[] = {0x4c,0x89,0xef,0xe8,0x3d,0xb3,3,0};
    patcher.clearError();
    const auto method = patcher.solveSymbol(id,submit,base,size,true);
    return matches(method,base,size,0x313,owner1,sizeof(owner1)) &&
        matches(method,base,size,0x465,owner2,sizeof(owner2)) &&
        matches(method,base,size,0x33f,busy1,sizeof(busy1)) &&
        matches(method,base,size,0x48f,busy2,sizeof(busy2)) &&
        traceRoute(patcher,id,base,size,0,submit,entry,submitVideoData,originalVideoSubmit);
}

void loadTarget(void *, KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    if (id == KernelPatcher::KextInfo::Unloaded) return;
    if (bootRestoreOnly && id != targets[1].loadIndex) {
        if (id == targets[4].loadIndex) bindVideoContext(patcher,id,base,size);
        if (id == targets[3].loadIndex && routeVideoSubmit(patcher,id,base,size))
            __atomic_store_n(&videoSubmitRouted,true,__ATOMIC_RELEASE);
        if (id == targets[0].loadIndex) {
            static constexpr UInt8 hardwareRingEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x8b,
                0x7f, 0x60, 0x48, 0x8b, 0x07
            };
            traceRoute(patcher, id, base, size, 1u << 15,
                       "__ZN24AMDRadeonX5000_AMDHWRing9writeTailEv",
                       hardwareRingEntry, submitHardwareRing, originalHardwareRing);
            static constexpr UInt8 realtimeRingEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x49, 0x89, 0xfe, 0x48, 0x8b,
                0x5f, 0x58, 0x8a, 0x8f, 0xa0, 0x00, 0x00, 0x00, 0x48, 0xd3, 0xe3,
                0xf6, 0x87, 0xa4, 0x00, 0x00, 0x00, 0x02, 0x75, 0x3b,
                0x41, 0x8b, 0xb6, 0x94, 0x00, 0x00, 0x00, 0x85, 0xf6, 0x74, 0x44
            };
            traceRoute(patcher, id, base, size, 1u << 16,
                       "__ZN24AMDRadeonX5000_AMDRTRing9writeTailEv",
                       realtimeRingEntry, submitRealtimeRing, originalRealtimeRing);
            static constexpr UInt8 userDoorbellEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0x08, 0x01, 0x00, 0x00, 0x48,
                0x89, 0x30, 0x48, 0x8b, 0x87, 0xd0, 0x00, 0x00, 0x00, 0x48, 0x89, 0x30
            };
            traceRoute(patcher, id, base, size, 1u << 17,
                       "__ZN27AMDRadeonX5000_AMDUserQueue14updateDoorbellEy",
                       userDoorbellEntry, updateUserDoorbell, originalUserDoorbell);
        }
        patcher.clearError();
        return;
    }
    if (id == targets[4].loadIndex && id != KernelPatcher::KextInfo::Unloaded) {
        if (queueOwnershipRequested) bindVideoContext(patcher,id,base,size);
        patcher.clearError();
        RenoirMode2::bindX6000VcnOwner(patcher, id, base, size);
        patcher.clearError();
    } else if (id == targets[3].loadIndex && id != KernelPatcher::KextInfo::Unloaded) {
        __atomic_fetch_or(&seen, 4, __ATOMIC_RELAXED);
        RenoirDmaUnwire::route(patcher, id, base, size);
        if (RenoirDmaUnwire::routeClientAdmission(patcher, id, base, size) &&
            queueOwnershipRequested && vmAckLock && !checkKernelArgument("-surfacepm-mode2")) {
            if (routeVideoSubmit(patcher,id,base,size))
                __atomic_store_n(&videoSubmitRouted,true,__ATOMIC_RELEASE);
            constexpr char external[] = "__ZN19IOAccelCommandQueue24s_submit_command_buffersEPS_PvP25IOExternalMethodArguments";
            constexpr char submit[] = "__ZN19IOAccelCommandQueue22submit_command_buffersEPK29IOAccelCommandQueueSubmitArgs";
            constexpr UInt8 entry[] = {
                0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,
                0x18,0x49,0x89,0xf4,0x48,0x89,0xfb,0x4c,0x8b,0xb7,0xc0,5,0,0};
            constexpr UInt8 validated[] = {0x4c,0x89,0xf7,0x4c,0x89,0xfe,0xe8,4,0xc,0,0,0x41,0x89,0xc6,0xeb,0xbd};
            constexpr UInt8 busy[] = {0xe8,0x8f,0xce,0xff,0xff};
            constexpr UInt8 unlock[] = {0xe8,0x75,0xcb,0xff,0xff,0x48,0x8b,0xbb,0x88,0,0,0,0xe8,0xc9,0x89,0x1b,0xeb,0x44,0x89,0xf0};
            patcher.clearError();
            const auto method = patcher.solveSymbol(id, external, base, size, true);
            patcher.clearError();
            const auto target = patcher.solveSymbol(id, submit, base, size, true);
            if (target == method + 0xd00 &&
                matches(method, base, size, 0xf1, validated, sizeof(validated)) &&
                matches(target, base, size, 0x44, busy, sizeof(busy)) &&
                matches(target, base, size, 0x370, unlock, sizeof(unlock))) {
                clientSubmitReturn = method + 0xfc;
                if (traceRoute(patcher, id, base, size, 0, submit, entry, submitClientBuffers, originalClientSubmit))
                    __atomic_store_n(&clientWakeRouted, true, __ATOMIC_RELEASE);
            }
        }
    } else if (id == targets[2].loadIndex && id != KernelPatcher::KextInfo::Unloaded) {
        if (RenoirMode2::bindNootedRedImage(base, size)) {
            nootedRedSize = size;
            __atomic_store_n(&nootedRedBase, base, __ATOMIC_RELEASE);
        }
    } else if (id == targets[0].loadIndex) {
        __atomic_fetch_or(&seen, 1, __ATOMIC_RELAXED);
        // The SDMA path interposes AMDHWChannel::timestampUpdated. Verify
        // its original body in this same X5000 load before any interposition.
        // Keep this proof local to the image being routed.
        const bool timestampPinned=gateTrial && [&]() -> bool {
            patcher.clearError();
            #include "HiqTimestamp.inc"
            return true;
        }();
        patcher.clearError();
        RenoirMode2::installX5000EngineStops(patcher, id, base, size);
        RenoirDmaUnwire::routeGartAddress(patcher, id, base, size);
        RenoirDmaUnwire::routeDirectAdmission(patcher, id, base, size);
        RenoirDmaUnwire::routeSdmaResources(patcher, id, base, size);
        static constexpr char symbol[] = "__ZN30AMDRadeonX5000_AMDGFX9Hardware19gfxOffTimerCallbackEv";
        static constexpr UInt8 entry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50,
                                         0x48, 0x89, 0xfb, 0x41, 0xbe, 0x80, 0xf0, 0xfa, 0x02};
        static constexpr UInt8 fields[] = {0x80, 0xbf, 0x60, 0x08, 0x02, 0x00, 0x01, 0x0f, 0x85, 0x91,
                                          0x00, 0x00, 0x00, 0x4c, 0x8b, 0xbb, 0x40, 0x08, 0x02, 0x00};
        const auto address = patcher.solveSymbol(id, symbol, base, size, true);
        KernelPatcher::RouteRequest route{symbol, timer, originalTimer};
        if (matches(address, base, size, 0, entry, sizeof(entry)) &&
            matches(address, base, size, sizeof(entry), fields, sizeof(fields)) &&
            patcher.routeMultiple(id, &route, 1, base, size))
            __atomic_fetch_or(&installed, 1, __ATOMIC_RELEASE);

        static constexpr UInt8 advanceEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x58, 0x49, 0x89, 0xf7
        };
        static constexpr UInt8 advanceCursorWrite[] = {
            0xff, 0xc6, 0x48, 0x8b, 0x4d, 0xb0, 0x89, 0x71, 0x6c, 0x41, 0x89, 0x74, 0x24, 0x04
        };
        static constexpr UInt8 submitAdvance[] = {
            0x48, 0x8b, 0x7b, 0x48, 0xe8, 0x58, 0xe7, 0xc5, 0xfb, 0x49, 0x8b, 0x76,
            0x28, 0x85, 0xc0, 0x74, 0x28, 0x48, 0x89, 0xdf, 0xe8, 0x3c, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 retryAdvance[] = {
            0x48, 0x89, 0xfb, 0x48, 0x8b, 0x7f, 0x48, 0xe8, 0x5d, 0xd8, 0xc5, 0xfb,
            0x41, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x31, 0xc0, 0x48, 0x8b, 0x73, 0x58,
            0x48, 0x69, 0xc0, 0x98, 0x00, 0x00, 0x00, 0x80, 0x7c, 0x06, 0x71, 0x01,
            0x75, 0x16, 0x48, 0x8d, 0x0c, 0x06, 0x48, 0x83, 0xc1, 0x71, 0xc6, 0x01,
            0x00, 0x48, 0x01, 0xc6, 0x48, 0x89, 0xdf, 0xe8, 0x07, 0xf3, 0xff, 0xff
        };
        static constexpr UInt8 schedulerEventInit[] = {
            0x48, 0x8d, 0x35, 0x48, 0x00, 0x00, 0x00, 0x48, 0x89, 0xdf, 0x31, 0xd2,
            0x31, 0xc9, 0xe8, 0xec, 0xeb, 0xc5, 0xfb, 0x48, 0x89, 0x43, 0x30,
            0x48, 0x85, 0xc0, 0x74, 0x14, 0x48, 0x8b, 0x7b, 0x28, 0x48, 0x8b,
            0x0f, 0x48, 0x89, 0xc6, 0xff, 0x91, 0x40, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 schedulerEventAction[] = {
            0x55, 0x48, 0x89, 0xe5, 0x5d, 0xe9, 0xbe, 0x12, 0x00, 0x00
        };
        static constexpr char enqueueSymbol[] =
            "__ZN29AMDRadeonX5000_AMDSWScheduler19submitCommandBufferEmP30AMD_SUBMIT_COMMAND_BUFFER_INFOP16AMD_BARRIER_INFO";
        static constexpr UInt8 enqueueEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
            0x48, 0x83, 0xec, 0x18, 0x48, 0x83, 0xfe, 0x7f,
        };
        static constexpr char retrySymbol[] = "__ZN29AMDRadeonX5000_AMDSWScheduler7advanceEv";
        static constexpr UInt8 retryEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53};
        static constexpr UInt8 schedulerHardwareInit[] = {0x4c, 0x89, 0x73, 0x18};
        patcher.clearError();
        const auto submit = patcher.solveSymbol(id, enqueueSymbol, base, size, true);
        patcher.clearError();
        const auto retry = patcher.solveSymbol(id, retrySymbol, base, size, true);
        patcher.clearError();
        const auto init = patcher.solveSymbol(id,
            "__ZN29AMDRadeonX5000_AMDSWScheduler10initializeEP30AMDRadeonX5000_IAMDHWInterface",
            base, size, true);
        static constexpr char advanceSymbol[] =
            "__ZN29AMDRadeonX5000_AMDSWScheduler7advanceERNS_12HwChannelCtxE";
        patcher.clearError();
        const auto advance = patcher.solveSymbol(id, advanceSymbol, base, size, true);
        if (matches(init, base, size, 0xe7, schedulerEventInit, sizeof(schedulerEventInit)) &&
            matches(init, base, size, 0x136, schedulerEventAction, sizeof(schedulerEventAction)) &&
            matches(submit, base, size, 0x105, submitAdvance, sizeof(submitAdvance)) &&
            matches(retry, base, size, 0x07, retryAdvance, sizeof(retryAdvance)) &&
            matches(advance, base, size, 0x40d, advanceCursorWrite, sizeof(advanceCursorWrite))) {
            submitAdvanceReturn = submit + 0x105 + sizeof(submitAdvance);
            retryAdvanceReturn = retry + 0x07 + sizeof(retryAdvance);
            if (traceRoute(patcher, id, base, size, 8192, advanceSymbol, advanceEntry,
                           schedulerAdvance, originalSchedulerAdvance) &&
                matches(init, base, size, 0x52, schedulerHardwareInit, sizeof(schedulerHardwareInit))) {
                traceRoute(patcher, id, base, size, 0, enqueueSymbol, enqueueEntry,
                           enqueueScheduler, originalSchedulerEnqueue);
                traceRoute(patcher, id, base, size, 0, retrySymbol, retryEntry,
                           retryScheduler, originalSchedulerRetry);
            }
        }
        static constexpr UInt8 hardwareBufferEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x58, 0x49, 0x89, 0xf6, 0x48, 0x89, 0xfb
        };
        static constexpr UInt8 hardwareRingEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x8b,
            0x7f, 0x60, 0x48, 0x8b, 0x07
        };
        static constexpr UInt8 resetChannelEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0x87, 0xc0,
            0x00, 0x00, 0x00
        };
        static constexpr UInt8 resetChannelWriteback[] = {
            0x8b, 0x8b, 0x80, 0x00, 0x00, 0x00, 0x89, 0x08, 0x89, 0x8b, 0x84, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 resetHardwareEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
            0x48, 0x83, 0xec, 0x18, 0x48, 0x89, 0xd3, 0x41, 0x89, 0xf4, 0x49, 0x89, 0xfe
        };
        static constexpr UInt8 resetEngineDispatch[] = {
            0x49, 0x8b, 0x4d, 0x00, 0x4c, 0x89, 0xef, 0x89, 0xc6, 0x48, 0x8d, 0x55, 0xd0,
            0xff, 0x91, 0xe8, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 resetChannelDispatch[] = {
            0x48, 0x8b, 0x07, 0xff, 0x90, 0xc0, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 realtimeRingEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x49, 0x89, 0xfe, 0x48, 0x8b,
            0x5f, 0x58, 0x8a, 0x8f, 0xa0, 0x00, 0x00, 0x00, 0x48, 0xd3, 0xe3,
            0xf6, 0x87, 0xa4, 0x00, 0x00, 0x00, 0x02, 0x75, 0x3b,
            0x41, 0x8b, 0xb6, 0x94, 0x00, 0x00, 0x00, 0x85, 0xf6, 0x74, 0x44
        };
        static constexpr UInt8 realtimeHeadEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0xf6, 0x87, 0xa4,
            0x00, 0x00, 0x00, 0x01, 0x75, 0x1b, 0x8b, 0xb3, 0x8c, 0x00, 0x00, 0x00,
            0x85, 0xf6, 0x74, 0x1d
        };
        static constexpr UInt8 userDoorbellEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0x08, 0x01, 0x00, 0x00, 0x48,
            0x89, 0x30, 0x48, 0x8b, 0x87, 0xd0, 0x00, 0x00, 0x00, 0x48, 0x89, 0x30
        };
        static constexpr UInt8 userQueueMemoryEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x89, 0xd3,
            0x49, 0x89, 0xff, 0x48, 0x8d, 0x05, 0xae, 0xeb, 0x0b, 0x00
        };
        traceRoute(patcher, id, base, size, 1u << 14,
                   "__ZN27AMDRadeonX5000_AMDHWChannel19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO",
                   hardwareBufferEntry, submitHardwareBuffer, originalSubmitBuffer);
        traceRoute(patcher, id, base, size, 1u << 15,
                   "__ZN24AMDRadeonX5000_AMDHWRing9writeTailEv",
                   hardwareRingEntry, submitHardwareRing, originalHardwareRing);
        static constexpr char resetChannelSymbol[] = "__ZN27AMDRadeonX5000_AMDHWChannel5resetEv";
        patcher.clearError();
        const auto channelReset = patcher.solveSymbol(id, resetChannelSymbol, base, size, true);
        if (matches(channelReset, base, size, 0x2f, resetChannelWriteback, sizeof(resetChannelWriteback)) &&
            traceRoute(patcher, id, base, size, 0, resetChannelSymbol, resetChannelEntry, resetChannel,
                       originalResetChannel)) {
            replayChannelResetEntry = channelReset;
            __atomic_fetch_or(&vmResetRoutes, ChannelResetRoute, __ATOMIC_RELEASE);
        }
        static constexpr char resetHardwareSymbol[] = "__ZN26AMDRadeonX5000_AMDHardware13resetHardwareEjPj";
        patcher.clearError();
        const auto hardwareReset = patcher.solveSymbol(id, resetHardwareSymbol, base, size, true);
        static constexpr UInt8 channelCount[] = {0x55, 0x48, 0x89, 0xe5, 0x8b, 0x87, 0x10, 0x05, 0, 0, 0x5d, 0xc3};
        patcher.clearError();
        const auto hardwareTable = patcher.solveSymbol(id, "__ZTV30AMDRadeonX5000_AMDGFX9Hardware", base, size, true) +
            2 * sizeof(mach_vm_address_t);
        if (hardwareTable >= base && hardwareTable - base < size && size - (hardwareTable - base) >= 0x348) {
            const auto count = *reinterpret_cast<const mach_vm_address_t *>(hardwareTable + 0x340);
            if (matches(count, base, size, 0, channelCount, sizeof(channelCount))) {
                replayChannelCountEntry = count;
                __atomic_store_n(&nativeGfx9HardwareVtable, hardwareTable, __ATOMIC_RELEASE);
            }
        }
        patcher.clearError();
        const auto vega10Table = patcher.solveSymbol(id, "__ZTV32AMDRadeonX5000_AMDVega10Hardware",
                                                    base, size, true) + 2 * sizeof(mach_vm_address_t);
        if (replayChannelCountEntry && vega10Table >= base && vega10Table - base < size &&
            size - (vega10Table - base) >= 0x3f8 && size - (hardwareTable - base) >= 0x3f8) {
            const auto *gfx9 = reinterpret_cast<const mach_vm_address_t *>(hardwareTable);
            const auto *vega10 = reinterpret_cast<const mach_vm_address_t *>(vega10Table);
            const auto count = vega10[0x340 / sizeof(*vega10)];
            if (matches(count, base, size, 0, channelCount, sizeof(channelCount)) &&
                vega10[0x3a8 / sizeof(*vega10)] == gfx9[0x3a8 / sizeof(*gfx9)] &&
                vega10[0x3e8 / sizeof(*vega10)] == gfx9[0x3e8 / sizeof(*gfx9)] &&
                vega10[0x3f0 / sizeof(*vega10)] == gfx9[0x3f0 / sizeof(*gfx9)]) {
                replayVega10ChannelCountEntry = count;
                __atomic_store_n(&nativeVega10HardwareVtable, vega10Table, __ATOMIC_RELEASE);
            }
        }
        patcher.clearError();
        const auto initTtl = patcher.solveSymbol(id,
            "__ZN28AMDRadeonX5000_AMDRTHardware13initializeTtlEP16_GART_PARAMETERS", base, size, true);
        static constexpr UInt8 initializeTtlService[] = {
            0x48, 0x8b, 0xbb, 0x38, 0x03, 0, 0, 0x48, 0x8b, 0x07, 0x48, 0x8d, 0x75, 0x88, 0xff, 0x50, 0x30,
        };
        if (matches(initTtl, base, size, 0x1c1, initializeTtlService, sizeof(initializeTtlService)))
            __atomic_store_n(&nativeTtlServicesReady, true, __ATOMIC_RELEASE);
        if (matches(hardwareReset, base, size, 0x122, resetEngineDispatch, sizeof(resetEngineDispatch)) &&
            matches(hardwareReset, base, size, 0x18e, resetChannelDispatch, sizeof(resetChannelDispatch)) &&
            traceRoute(patcher, id, base, size, 0, resetHardwareSymbol, resetHardwareEntry, resetHardware,
                       originalResetHardware)) {
            replayHardwareResetEntry = hardwareReset;
            __atomic_fetch_or(&vmResetRoutes, HardwareResetRoute, __ATOMIC_RELEASE);
        }
        static constexpr char resetAndReplaySymbol[] =
            "__ZN30AMDRadeonX5000_AMDAccelChannel22resetHardwareAndReplayEv";
        static constexpr UInt8 resetAndReplayEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
            0x48, 0x83, 0xec, 0x48, 0x48, 0x89, 0xfb
        };
        static constexpr UInt8 replayHardwareCall[] = {
            0x48, 0x8b, 0xbb, 0xc8, 0x05, 0x00, 0x00, 0x48, 0x8b, 0x07, 0x48, 0x8d, 0x55, 0xa8,
            0xff, 0x90, 0xa8, 0x03, 0x00, 0x00, 0x84, 0xc0, 0x0f, 0x84, 0x46, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 replayOwner[] = {0x48, 0x8b, 0x7f, 0x18, 0x44, 0x8b, 0xbf, 0x78, 0x1e, 0, 0};
        static constexpr UInt8 replayFailure[] = {
            0x80, 0xbb, 0xd4, 0x01, 0x00, 0x00, 0x00, 0x0f, 0x85, 0x8a, 0x00, 0x00, 0x00,
        };
        static constexpr UInt8 replayResume[] = {
            0x48, 0x8b, 0x7d, 0xa0, 0xe8, 0xb0, 0x03, 0x05, 0x00, 0x45, 0x31, 0xe4, 0x4c, 0x8b, 0x75, 0x98
        };
        static constexpr UInt8 replayBuffersDispatch[] = {0xff, 0x90, 0x50, 0x02, 0, 0};
        static constexpr UInt8 replayUserQueue[] = {
            0x48, 0x8b, 0xbb, 0xe8, 0, 0, 0, 0x48, 0x8b, 0x07, 0xff, 0x90, 0x48, 0x01, 0, 0, 0x84, 0xc0,
            0x74, 0x1d, 0x4c, 0x89, 0xf7, 0x48, 0x89, 0xde, 0xe8, 0x83, 0xd5, 0x02, 0, 0x49, 0x89, 0xc7,
            0x48, 0x89, 0xc7, 0xe8, 0xae, 0x7c, 0x02, 0, 0x4c, 0x89, 0xbd, 0xc0, 0xfe, 0xff, 0xff,
        };
        static constexpr UInt8 replaySchedulerEnqueue[] = {
            0x80, 0xbb, 0xa0, 0x01, 0, 0, 0x01, 0x75, 0x72, 0x48, 0x8b, 0xbb, 0xc8, 0x05, 0, 0,
            0x48, 0x8b, 0x07, 0xff, 0x90, 0xb8, 0x03, 0, 0, 0x48, 0x8b, 0xb3, 0x98, 0x01, 0, 0,
            0x49, 0x8d, 0x8c, 0x24, 0x40, 0x01, 0, 0, 0x48, 0x89, 0xc7, 0x48, 0x8d, 0x95, 0xb8, 0xfe, 0xff, 0xff,
            0xe8, 0x64, 0xf6, 0x04, 0, 0x84, 0xc0, 0x75, 0x57,
        };
        static constexpr UInt8 replayDirectSubmit[] = {
            0x48, 0x8b, 0xbb, 0xe8, 0, 0, 0, 0x48, 0x8b, 0x07, 0x48, 0x8d, 0xb5, 0xb8, 0xfe, 0xff, 0xff,
            0xff, 0x90, 0x88, 0x01, 0, 0,
        };
        patcher.clearError();
        const auto replayBuffers = patcher.solveSymbol(
            id, "__ZN30AMDRadeonX5000_AMDAccelChannel13replayBuffersEP11IOAccelTask", base, size, true);
        patcher.clearError();
        const auto replay = patcher.solveSymbol(id, resetAndReplaySymbol, base, size, true);
        const auto resume = patcher.solveSymbol(id, "__ZN29AMDRadeonX5000_AMDSWScheduler6resumeEv", base, size, true);
        constexpr UInt8 ResumeScheduler[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0x7f, 0x48,
            0xe8, 0xc8, 0xd6, 0xc4, 0xfb, 0xc6, 0x43, 0x70, 0x00,
        };
        if (matches(resume, base, size, 0, ResumeScheduler, sizeof(ResumeScheduler)) &&
            resume == replay + 0x1a0 + 0x503b0)
            resumeReplayScheduler = reinterpret_cast<void (*)(void *)>(resume);
        if (matches(replay, base, size, 0x22, replayOwner, sizeof(replayOwner)) &&
            matches(replay, base, size, 0xba, replayHardwareCall, sizeof(replayHardwareCall)) &&
            matches(replay, base, size, 0x197, replayResume, sizeof(replayResume)) &&
            matches(replay, base, size, 0x1ca, replayBuffersDispatch, sizeof(replayBuffersDispatch)) &&
            matches(replayBuffers, base, size, 0x1aa, replayUserQueue, sizeof(replayUserQueue)) &&
            matches(replayBuffers, base, size, 0x283, replaySchedulerEnqueue, sizeof(replaySchedulerEnqueue)) &&
            matches(replayBuffers, base, size, 0x2fe, replayDirectSubmit, sizeof(replayDirectSubmit)) &&
            matches(replay, base, size, 0x21c, replayFailure, sizeof(replayFailure)) &&
            traceRoute(patcher, id, base, size, 0, resetAndReplaySymbol, resetAndReplayEntry, resetAndReplay,
                       originalResetAndReplay)) {
            replayResetReturn = replay + 0xce;
            constexpr unsigned resetBindings = ChannelResetRoute | HardwareResetRoute;
            patcher.clearError();
            const auto ringHead = patcher.solveSymbol(id, "__ZN24AMDRadeonX5000_AMDRTRing7getHeadEv", base, size, true);
            if (replayChannelCountEntry && matches(ringHead, base, size, 0, realtimeHeadEntry, sizeof(realtimeHeadEntry)) &&
                (__atomic_load_n(&vmResetRoutes, __ATOMIC_ACQUIRE) & resetBindings) == resetBindings &&
                (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & (1u << 14)) &&
                (originalSchedulerEnqueue ||
                 traceRoute(patcher, id, base, size, 0, enqueueSymbol, enqueueEntry,
                            enqueueScheduler, originalSchedulerEnqueue))) {
                replayEnqueueReturn = replayBuffers + 0x2ba;
                replayDirectReturn = replayBuffers + 0x315;
                RenoirDmaUnwire::bindReplayCompletion(checkReplayConsumersIdle, ringHead);
                RenoirDmaUnwire::setReplayBuffersEntry(replayBuffers);
                RenoirDmaUnwire::setTrialReplayEntry(replay);
            }
            __atomic_fetch_or(&vmResetRoutes, ReplayResetRoute, __ATOMIC_RELEASE);
        }
        constexpr unsigned fifoResetRoutes = ChannelResetRoute | HardwareResetRoute | ReplayResetRoute;
        const bool replayTracking = checkKernelArgument("-surfacepm-mode2") &&
            (__atomic_load_n(&vmResetRoutes, __ATOMIC_ACQUIRE) & fifoResetRoutes) == fifoResetRoutes;
        if (queueOwnershipRequested || replayTracking) {
            constexpr char FreeAccelChannelSymbol[] = "__ZN30AMDRadeonX5000_AMDAccelChannel4freeEv";
            constexpr UInt8 FreeAccelChannelEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0xbf, 0x40, 0x01, 0x00, 0x00, 0x48, 0x85, 0xff, 0x74
            };
            constexpr char AttachQueueSymbol[] = "__ZN30AMDRadeonX5000_AMDPM4HWChannel15attachUserQueueEP27AMDRadeonX5000_AMDUserQueue";
            constexpr char DetachQueueSymbol[] = "__ZN30AMDRadeonX5000_AMDPM4HWChannel15detachUserQueueEP27AMDRadeonX5000_AMDUserQueue";
            constexpr UInt8 AttachQueueEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x49, 0x89, 0xf6, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0xbf, 0x48, 0x01, 0x00, 0x00
            };
            constexpr UInt8 DetachQueueEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xf6, 0x48, 0x89, 0xfb, 0x48, 0x8b, 0xbf, 0x48, 0x01, 0x00, 0x00
            };
            constexpr char SchedulerTimestampSymbol[] =
                "__ZN29AMDRadeonX5000_AMDSWScheduler16timestampUpdatedEmPVKjPj";
            constexpr char ChannelTimestampSymbol[] = "__ZN27AMDRadeonX5000_AMDHWChannel16timestampUpdatedEv";
            patcher.clearError();
            const auto update = patcher.solveSymbol(id, SchedulerTimestampSymbol, base, size, true);
            patcher.clearError();
            const auto source = patcher.solveSymbol(id, ChannelTimestampSymbol, base, size, true);
            static constexpr UInt8 schedulerTimestampEntry[] = {
                0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
                0x53, 0x48, 0x81, 0xec, 0x28, 0x01, 0x00, 0x00,
            };
            static constexpr UInt8 schedulerTimestampRead[] = {
                0x4c, 0x8b, 0x6f, 0x58, 0x4c, 0x69, 0xfe, 0x98, 0x00, 0x00, 0x00, 0x4f,
                0x8d, 0x34, 0x2f, 0x48, 0x8d, 0xbd, 0xd0, 0xfe, 0xff, 0xff, 0xbe, 0x00,
                0x01, 0x00, 0x00, 0xe8, 0x7b, 0xdd, 0xc5, 0xfb, 0x4c, 0x8b, 0x63, 0x40,
                0x31, 0xff, 0xe8, 0xf2, 0xdf, 0xc5, 0xfb, 0x89, 0x85, 0xc4, 0xfe, 0xff,
                0xff, 0x4c, 0x89, 0xe7, 0xe8, 0xd0, 0xde, 0xc5, 0xfb, 0x48, 0x8b, 0x85,
                0xc8, 0xfe, 0xff, 0xff, 0x8b, 0x10, 0x43, 0x8b, 0x44, 0x3d, 0x68, 0x47,
                0x8b, 0x64, 0x3d, 0x6c, 0x45, 0x31, 0xed, 0x41, 0x29, 0xc4, 0x41, 0x89,
                0xd7, 0x41, 0x29, 0xc7, 0x0f, 0x94, 0xc0, 0x45, 0x39, 0xe7, 0x0f, 0x97,
                0xc1, 0x08, 0xc1, 0x0f, 0x85,
            };
            static constexpr UInt8 schedulerTimestampLedger[] = {
                0x49, 0x8b, 0x46, 0x60, 0x44, 0x89, 0xf9, 0x41, 0x8b, 0x76, 0x68, 0x31,
                0xd2, 0x83, 0xe6, 0x3f, 0x48, 0x8d, 0x34, 0xf6, 0x4c, 0x89, 0x6c, 0xf0,
                0x38, 0x8b, 0x7c, 0xf0, 0x08, 0x4c, 0x8b, 0x44, 0xf0, 0x10, 0x41, 0x89,
                0x38, 0x8b, 0x7c, 0xf0, 0x18, 0x4c, 0x8b, 0x44, 0xf0, 0x20, 0x41, 0x89,
                0x38, 0x8b, 0x34, 0xf0, 0x89, 0xb4, 0x95, 0xd0, 0xfe, 0xff, 0xff, 0x48,
                0xff, 0xc2, 0x41, 0x8b, 0x76, 0x68, 0xff, 0xc6, 0x41, 0x89, 0x76, 0x68,
                0x48, 0x39, 0xd1, 0x75, 0xc0,
            };
            static constexpr UInt8 schedulerTimestampSource[] = {
                0x48, 0x83, 0xbf, 0xe0, 0x00, 0x00, 0x00, 0xff, 0x74, 0x33, 0x48, 0x8b,
                0x7b, 0x20, 0x48, 0x8b, 0x07, 0xff, 0x90, 0xb8, 0x03, 0x00, 0x00, 0x48,
                0x8b, 0x93, 0xc0, 0x00, 0x00, 0x00, 0x48, 0x8b, 0xb3, 0xe0, 0x00, 0x00,
                0x00, 0x48, 0x81, 0xc3, 0x84, 0x00, 0x00, 0x00, 0x48, 0x89, 0xc7, 0x48,
                0x89, 0xd9, 0x48, 0x83, 0xc4, 0x08, 0x5b, 0x5d,
            };
            schedulerWritebackLock = IOSimpleLockAlloc();
            patcher.clearError();
            const auto attach = patcher.solveSymbol(id, AttachQueueSymbol, base, size, true);
            patcher.clearError();
            const auto detach = patcher.solveSymbol(id, DetachQueueSymbol, base, size, true);
            static constexpr UInt8 bind[] = {0x4c,0x89,0xb3,0x40,0x01,0,0};
            static constexpr UInt8 compare[] = {0x4c,0x39,0xb3,0x40,0x01,0,0,0x75,0x6e};
            static constexpr UInt8 clear[] = {0x48,0xc7,0x83,0x40,0x01,0,0,0,0,0,0};
            patcher.clearError();
            const auto sw=patcher.solveSymbol(id,"__ZN29AMDRadeonX5000_AMDSWScheduler15userQueueSwitchERNS_12HwChannelCtxEP27AMDRadeonX5000_AMDUserQueue",base,size,true);
            auto pinned=[&](mach_vm_address_t addr,size_t len,UInt64 digest) {
                if(addr<base || addr-base>=size || len>size-(addr-base)) return false;
                UInt64 h=14695981039346656037ULL;
                for(size_t j=0;j<len;++j) h=(h^reinterpret_cast<const UInt8 *>(addr)[j])*1099511628211ULL;
                return h==digest;
            };
            if (pinned(sw,0xf4,0xc328ba14bad3f1bfULL) && pinned(attach,0xb2,0x8b8c8eb30a508244ULL))
                queueAttachReturn=sw+0x27;
            // Observer-only symbol and index accessor. Failure disables
            // attribution, never the existing ownership or submission paths.
            patcher.clearError();
            const auto cv=patcher.solveSymbol(id,"__ZTV39AMDRadeonX5000_AMDGFX9PM4ComputeChannel",base,size,true);
            static constexpr UInt8 indexCode[]={0x55,0x48,0x89,0xe5,0x8b,0x47,0x0c,0x5d,0xc3};
            if (gateTrial && cv>=base && cv-base<size && size-(cv-base)>=0x138 && !(cv&7)) {
                const auto accessor=*reinterpret_cast<const mach_vm_address_t *>(cv+0x130);
                if (matches(accessor,base,size,0,indexCode,sizeof(indexCode)))
                    __atomic_store_n(&computeTable,cv+16,__ATOMIC_RELEASE);
            }
            patcher.clearError();
            const bool bindingLayout = (!gateTrial || queueAttachReturn) && matches(attach, base, size, 0x96, bind, sizeof(bind)) &&
                matches(detach, base, size, 0x1c, compare, sizeof(compare)) &&
                matches(detach, base, size, 0x88, clear, sizeof(clear));
            const bool ledgerLayout = (replayTracking || queueOwnershipRequested) &&
                matches(update, base, size, 0x33, schedulerTimestampRead, sizeof(schedulerTimestampRead)) &&
                matches(update, base, size, 0xcf, schedulerTimestampLedger, sizeof(schedulerTimestampLedger)) &&
                matches(source, base, size, 9, schedulerTimestampSource, sizeof(schedulerTimestampSource));
            if (schedulerWritebackLock && bindingLayout && ledgerLayout &&
                traceRoute(patcher, id, base, size, 0, AttachQueueSymbol, AttachQueueEntry,
                           changeSchedulerQueue<originalAttachSchedulerQueue>, originalAttachSchedulerQueue) &&
                traceRoute(patcher, id, base, size, 0, DetachQueueSymbol, DetachQueueEntry,
                           changeSchedulerQueue<originalDetachSchedulerQueue>, originalDetachSchedulerQueue)) {
                // The replay verifier needs the original prepare entry.
                // Keep the opt-in ordinary queue path separate from Mode2.
                if (traceRoute(patcher, id, base, size, 0, FreeAccelChannelSymbol, FreeAccelChannelEntry,
                               freeAccelChannel, originalFreeAccelChannel) &&
                    traceRoute(patcher, id, base, size, 0, SchedulerTimestampSymbol, schedulerTimestampEntry,
                               timestampObserved<false>, originalSchedulerTimestamp)) {
                    __atomic_store_n(&schedulerTimestampRouted, true, __ATOMIC_RELEASE);
                    if (queueOwnershipRequested && !checkKernelArgument("-surfacepm-mode2") &&
                        vmAckLock && originalSchedulerAdvance && originalSchedulerEnqueue &&
                        originalSchedulerRetry && originalSubmitBuffer && originalHardwareRing &&
                        (__atomic_load_n(&vmResetRoutes, __ATOMIC_ACQUIRE) & fifoResetRoutes) == fifoResetRoutes &&
                        routeQueueMapping(patcher, id, base, size))
                        __atomic_store_n(&queueOwnershipRouted, true, __ATOMIC_RELEASE);
                }
            }
        }
        traceRoute(patcher, id, base, size, 1u << 16,
                   "__ZN24AMDRadeonX5000_AMDRTRing9writeTailEv",
                   realtimeRingEntry, submitRealtimeRing, originalRealtimeRing);
        traceRoute(patcher, id, base, size, 1u << 19,
                   "__ZN24AMDRadeonX5000_AMDRTRing7getHeadEv",
                   realtimeHeadEntry, readRealtimeHead, originalRealtimeHead);
        static constexpr UInt8 gartVmCall[] = {
            0x48, 0x8b, 0x7b, 0x10, 0x48, 0x8b, 0x07, 0xff, 0x90, 0xe8, 0x02, 0x00,
            0x00, 0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7, 0x4c, 0x89, 0xf6, 0xff, 0x91,
            0x38, 0x02, 0x00, 0x00
        };
        static constexpr UInt8 maskedVmCall[] = {
            0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0x4c, 0x89, 0xe6, 0xff, 0x90, 0x38, 0x02, 0x00, 0x00
        };
        static constexpr UInt8 programVmEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x68, 0x49, 0x89, 0xf6, 0x48, 0x89, 0xfb
        };
        static constexpr char programVmSymbol[] =
            "__ZN25AMDRadeonX5000_AMDGFX9VMM22programAndInvalidateVMEPK22AMD_VM_INVALIDATE_INFO";
        static constexpr UInt8 prepareVmEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x50, 0x89, 0x4d, 0xd4, 0x49, 0x89, 0xd7, 0x48, 0x89, 0xf3
        };
        static constexpr UInt8 readVmEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb, 0x80, 0x7f, 0x44,
            0x01, 0x75, 0x1b, 0x44, 0x8d, 0x34, 0xb5, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 writeVmEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xfe,
            0x80, 0x7f, 0x44, 0x01, 0x75
        };
        static constexpr UInt8 prepareVmCall[] = {
            0x48, 0x8b, 0x07, 0x4c, 0x89, 0xf2, 0x31, 0xc9, 0xff, 0x90, 0x20, 0x02, 0x00, 0x00
        };
        static constexpr UInt8 writeVmCall[] = {
            0x42, 0x8b, 0x94, 0xf5, 0x7c, 0xff, 0xff, 0xff, 0x49, 0x8b, 0x07, 0x4c, 0x89,
            0xff, 0xff, 0x90, 0x20, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 orderVmCall[] = {
            0x8b, 0x75, 0xb8, 0x49, 0x8b, 0x07, 0x4c, 0x89, 0xff, 0xff, 0x90, 0x18, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 ackVmCall[] = {
            0x8b, 0x75, 0xc0, 0x49, 0x8b, 0x07, 0x4c, 0x89, 0xff, 0xff, 0x90, 0x18, 0x01, 0x00, 0x00
        };
        static constexpr UInt8 invalidateVmEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x41, 0x89,
            0xce, 0x49, 0x89, 0xd7, 0x49, 0x89, 0xf4, 0x48, 0x89, 0xfb, 0xc6
        };
        static constexpr UInt8 gfx9BatchCall[] = {
            0x4c, 0x8b, 0x00, 0x48, 0x89, 0xc7, 0x31, 0xd2, 0xb9, 0xff, 0xff, 0xff, 0xff,
            0x41, 0xff, 0x90, 0x30, 0x02, 0x00, 0x00
        };
        static constexpr UInt8 writeVmPacketEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x78, 0x48, 0x89, 0x55, 0xb8, 0x48, 0x85, 0xf6
        };
        static constexpr UInt8 endVmUpdateEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0xc6, 0x87, 0x40,
            0x01, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x7f, 0x30
        };
        patcher.clearError();
        const auto gartVm = patcher.solveSymbol(id,
            "__ZN24AMDRadeonX5000_AMDHWGart24flushAndInvalidateCachesEyy", base, size, true);
        patcher.clearError();
        const auto maskedVm = patcher.solveSymbol(id,
            "__ZN23AMDRadeonX5000_AMDHWVMM12invalidateVMEPK28AMD_VM_INVALIDATE_RANGE_INFOPKjj",
            base, size, true);
        if (matches(gartVm, base, size, 0x75, gartVmCall, sizeof(gartVmCall)) &&
            matches(maskedVm, base, size, 0x6b, maskedVmCall, sizeof(maskedVmCall))) {
            gartVmReturn = gartVm + 0x75 + sizeof(gartVmCall);
            maskedVmReturn = maskedVm + 0x6b + sizeof(maskedVmCall);
            patcher.clearError();
            const auto program = patcher.solveSymbol(id, programVmSymbol, base, size, true);
            if (matches(program, base, size, 0x4e, prepareVmCall, sizeof(prepareVmCall)) &&
                matches(program, base, size, 0xb9, writeVmCall, sizeof(writeVmCall)) &&
                matches(program, base, size, 0xdf, orderVmCall, sizeof(orderVmCall)) &&
                matches(program, base, size, 0xf4, ackVmCall, sizeof(ackVmCall))) {
                if (vmAckLock) {
                    prepareVmReturn = program + 0x4e + sizeof(prepareVmCall);
                    vmWriteReturn = program + 0xb9 + sizeof(writeVmCall);
                    vmOrderReadReturn = program + 0xdf + sizeof(orderVmCall);
                    vmAckReadReturn = program + 0xf4 + sizeof(ackVmCall);
                    traceRoute(patcher, id, base, size, 1u << 26,
                        "__ZN25AMDRadeonX5000_AMDGFX9VMM26prepareVMInvalidateRequestEP25AMD_VM_INVALIDATE_REQUESTPK22AMD_VM_INVALIDATE_INFOb",
                        prepareVmEntry, prepareVm, originalPrepareVm);
                    traceRoute(patcher, id, base, size, 1u << 27, "__ZN29AMDRadeonX5000_AMDHWRegisters4readEj",
                        readVmEntry, readVmRegister, originalReadVmRegister);
                    traceRoute(patcher, id, base, size, 1u << 28, "__ZN29AMDRadeonX5000_AMDHWRegisters5writeEjj",
                        writeVmEntry, writeVmRegister, originalWriteVmRegister);
                    patcher.clearError();
                    const auto flush = patcher.solveSymbol(id,
                        "__ZN28AMDRadeonX5000_AMDGFX9HWGart24flushAndInvalidateCachesEyy", base, size, true);
                    if (matches(flush, base, size, 0x57, gfx9BatchCall, sizeof(gfx9BatchCall))) {
                        gfx9GartBatchReturn = flush + 0x57 + sizeof(gfx9BatchCall);
                        traceRoute(patcher, id, base, size, GartAckRoute,
                            "__ZN25AMDRadeonX5000_AMDGFX9VMM12invalidateVMEPK28AMD_VM_INVALIDATE_RANGE_INFOPKjj",
                            invalidateVmEntry, invalidateVm, originalInvalidateVm);
                    }
                }
            }
            traceRoute(patcher, id, base, size, ProgramVmRoute, programVmSymbol, programVmEntry, programVm, originalProgramVm);
        }
        static constexpr UInt8 sdmaEmitCall[] = {
            0x48, 0x8b, 0x7b, 0x30, 0x48, 0x8b, 0x07, 0x48, 0x8d, 0x4d, 0xb0, 0x4c, 0x89, 0xe6,
            0x4c, 0x89, 0xf2, 0xff, 0x90, 0x38, 0x03, 0x00, 0x00,
        };
        patcher.clearError();
        const auto invalidateBase = patcher.solveSymbol(id,
            "__ZN23AMDRadeonX5000_AMDHWVMM12invalidateVMEPK28AMD_VM_INVALIDATE_RANGE_INFOPKjj", base, size, true);
        if (matches(invalidateBase, base, size, 0x10a, sdmaEmitCall, sizeof(sdmaEmitCall)))
            sdmaPacketReturn = invalidateBase + 0x10a + sizeof(sdmaEmitCall);
        const bool sdmaInvalidateRouted = traceRoute(patcher, id, base, size, 1u << 23,
                   "__ZN33AMDRadeonX5000_AMDGFX9SDMAChannel24writeVMInvalidateCommandEPjPK28AMD_VM_INVALIDATE_RANGE_INFOPKj",
                   writeVmPacketEntry, writeVmPacket, originalWriteVmPacket);
        static constexpr UInt8 writeSdmaVmProgramEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x58,
            0x49, 0x89, 0xd7, 0x49, 0x89, 0xfe,
        };
        const bool sdmaProgramRouted = traceRoute(patcher, id, base, size, 0,
                   "__ZN33AMDRadeonX5000_AMDGFX9SDMAChannel20writeVMProgramPacketEPjPK22AMD_VM_INVALIDATE_INFO",
                   writeSdmaVmProgramEntry, writeSdmaVmProgram, originalWriteSdmaVmProgram);
        if (sdmaPacketReturn && sdmaInvalidateRouted && sdmaProgramRouted)
            RenoirDmaUnwire::setSdmaPacketRoutesReady();
        traceRoute(patcher, id, base, size, 1u << 24,
                   "__ZN29AMDRadeonX5000_AMDHWVMContext19notifyVmptUpdateEndEv",
                   endVmUpdateEntry, endVmUpdate, originalEndVmUpdate);
        traceRoute(patcher, id, base, size, 1u << 17,
                   "__ZN27AMDRadeonX5000_AMDUserQueue14updateDoorbellEy",
                   userDoorbellEntry, updateUserDoorbell, originalUserDoorbell);
        traceRoute(patcher, id, base, size, 1u << 18,
                   "__ZN27AMDRadeonX5000_AMDUserQueue18initUQSharedMemoryEP27AMDRadeonX5000_AMDAccelTaskP37AMDRadeonX5000_AMDGraphicsAcceleratorRNS_13ContextMemoryE",
                   userQueueMemoryEntry, initUserQueueMemory, originalUserQueueMemory);
        if (gateTrial) {
            const bool hooked=[&]() -> bool {
                if (!timestampPinned) return false;
                __atomic_store_n(&hiqPinStage,1u,__ATOMIC_RELEASE);
                patcher.clearError();
                #include "HiqPins.inc"
                __atomic_store_n(&hiqPinStage,2u,__ATOMIC_RELEASE);
                if (!schedulerWritebackLock) return false;
                __atomic_store_n(&hiqPinStage,3u,__ATOMIC_RELEASE);
                unmapReturn=addrStop+0x2d;
                if (!traceRoute(patcher,id,base,size,0,
                    "__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel11submitFrameEb",
                    HiqEntry,submitHiqFrame,originalHiqFrame)) return false;
                return traceRoute(patcher,id,base,size,0,
                    "__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel24submitSetResourcesPacketEtj",
                    HiqSetup,submitHiqSetup,originalHiqSetup);
            }();
            __atomic_store_n(&hiqRouted,unsigned(hooked),__ATOMIC_RELEASE);
            patcher.clearError();
        }
        routeMappingWake(patcher, id, base, size);
    } else if (id == targets[1].loadIndex) {
        if (!bootRestoreOnly) routeRenoirDpm(patcher,id,base,size);
        patcher.clearError();
        if (!bootRestoreOnly) RenoirMode2::bindCailEngineStops(patcher, id, base, size);
        __atomic_fetch_or(&seen, 2, __ATOMIC_RELAXED);
        static constexpr UInt8 ttlInitEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x85, 0xff, 0x74, 0x1a, 0x48,
            0x89, 0xfb, 0x48, 0x8b, 0x3f, 0x48, 0x85, 0xff, 0x74, 0x2f
        };
        static constexpr UInt8 ttlDeviceGetter[] = {
            0x48, 0x85, 0xff, 0x74, 0x17, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x3f, 0x48,
            0x85, 0xff, 0x5d, 0x74, 0x0a, 0xbe, 0x03, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 ttlIpiGetter[] = {
            0x48, 0x85, 0xff, 0x74, 0x17, 0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x3f, 0x48,
            0x85, 0xff, 0x5d, 0x74, 0x0a, 0xbe, 0x04, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 ipiSmuGetter[] = {
            0x55, 0x48, 0x89, 0xe5, 0xbe, 0x08, 0x00, 0x00, 0x00, 0x5d, 0xe9, 0x45, 0x4d, 0xff, 0xff
        };
        static constexpr UInt8 resetDispatcherFields[] = {
            0x48, 0x83, 0xbb, 0xe8, 0x06, 0x00, 0x00, 0x00, 0x0f, 0x84
        };
        static constexpr UInt8 resetSlots[] = {
            0x48, 0x83, 0x7f, 0x28, 0x00, 0x74, 0x51, 0x49, 0x83, 0x7e, 0x40, 0x00
        };
        static constexpr UInt8 resetArgumentLoad[] = {
            0x48, 0x8d, 0x0d, 0x35, 0xc6, 0x4d, 0x00, 0x8b, 0x0c, 0x81, 0x48, 0x8d, 0x75,
            0xe8, 0x89, 0x4e, 0x04, 0x49, 0x8b, 0x7e, 0x28, 0x41, 0xff, 0x56, 0x40
        };
        static constexpr UInt8 resetArguments[] = {
            0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 mode2PolicyFields[] = {
            0x48, 0x8b, 0x80, 0xe8, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x0d, 0x48,
            0x8b, 0x40, 0x38, 0x8a, 0x00, 0x24, 0x40, 0xc0, 0xe8, 0x06
        };
        static constexpr UInt8 familyFields[] = {
            0x48, 0x8b, 0x80, 0xe8, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x0c, 0x48,
            0x81, 0x38, 0x8e, 0x00, 0x00, 0x00, 0x0f, 0x94, 0xc0
        };
        const auto solve = [&](const char *name) {
            patcher.clearError();
            return patcher.solveSymbol(id, name, base, size, true);
        };
        const auto deviceGetter = solve("_ttlGetDev");
        const auto ipiGetter = solve("_ttlGetIpi");
        const auto smuGetter = solve("_IpiGetSmuContext");
        const auto resetDispatcher = solve("_smu_perform_full_asic_reset");
        const auto ipiReset = solve("_ipiSmuPerformFullAsicReset");
        const auto mode2Policy = solve("_ttlUseSMUForMode2Reset");
        const auto family = solve("_ttlIsRavenDevice");
        if (!bootRestoreOnly && matches(deviceGetter, base, size, 0, ttlDeviceGetter, sizeof(ttlDeviceGetter)) &&
            matches(ipiGetter, base, size, 0, ttlIpiGetter, sizeof(ttlIpiGetter)) &&
            matches(smuGetter, base, size, 0, ipiSmuGetter, sizeof(ipiSmuGetter)) &&
            matches(ipiReset, base, size, 0x18, resetSlots, sizeof(resetSlots)) &&
            matches(mode2Policy, base, size, 0xe, mode2PolicyFields, sizeof(mode2PolicyFields)) &&
            matches(family, base, size, 0xe, familyFields, sizeof(familyFields)) &&
            matches(resetDispatcher, base, size, 0x40, resetDispatcherFields, sizeof(resetDispatcherFields))) {
            getTtlDevice = reinterpret_cast<GetTtlContext>(deviceGetter);
            getTtlIpi = reinterpret_cast<GetTtlContext>(ipiGetter);
            getIpiSmu = reinterpret_cast<GetTtlContext>(smuGetter);
            appleSmuResetDispatcher = resetDispatcher;
            hwLibsBase = base;
            hwLibsSize = size;
            nativeMode2ArgumentVerified =
                matches(ipiReset, base, size, 0x46, resetArgumentLoad, sizeof(resetArgumentLoad)) &&
                matches(ipiReset, base, size, 0x4dc682, resetArguments, sizeof(resetArguments));
            const auto mode2Installed = RenoirMode2::install(patcher, id, base, size,
                {getTtlDevice, getTtlIpi, getIpiSmu, appleSmuResetDispatcher, nativeMode2ArgumentVerified});
            __atomic_store_n(&nativeMode2RoutesInstalled, mode2Installed, __ATOMIC_RELEASE);
            traceRoute(patcher, id, base, size, 1u << 25, "_ttl_hw_init", ttlInitEntry,
                       initTtlHardware, originalInitTtlHardware);
        }
        static constexpr char symbol[] = "_Renoir_SendMsgToSmc";
        static constexpr UInt8 entry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41,
                                         0x54, 0x53, 0x41, 0x89, 0xf6, 0x48, 0x89, 0xfb};
        const auto address = patcher.solveSymbol(id, symbol, base, size, true);
        KernelPatcher::RouteRequest route{symbol, sendMessage, originalSend};
        if (matches(address, base, size, 0, entry, sizeof(entry)) &&
            patcher.routeMultiple(id, &route, 1, base, size))
            __atomic_fetch_or(&installed, 2, __ATOMIC_RELEASE);

        patcher.clearError();
        static constexpr char parameterSymbol[] = "_Renoir_SendMsgToSmcWithParameter";
        static constexpr UInt8 parameterEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x50, 0x41, 0x89, 0xd7, 0x41, 0x89, 0xf6, 0x48, 0x89, 0xfb
        };
        const auto parameterAddress = patcher.solveSymbol(id, parameterSymbol, base, size, true);
        patcher.clearError();
        static constexpr UInt8 startupCall[] = {
            0xbe, 0x2f, 0x00, 0x00, 0x00, 0x89, 0xc2, 0xe8, 0x87, 0x87, 0x00, 0x00
        };
        static constexpr UInt8 disallowCall[] = {
            0x49, 0x8b, 0xbe, 0x88, 0x00, 0x00, 0x00, 0xbe, 0x08, 0x00, 0x00, 0x00,
            0xe8, 0x47, 0x0d, 0x00, 0x00
        };
        static constexpr UInt8 powerUpCall[] = {
            0x49, 0x8b, 0xbe, 0x88, 0x00, 0x00, 0x00, 0xbe, 0x06, 0x00, 0x00, 0x00,
            0xe8, 0x98, 0x0d, 0x00, 0x00
        };
        static constexpr UInt8 controlOperations[] = {
            0x50, 0xfb, 0xff, 0xff, 0xd4, 0xfb, 0xff, 0xff, 0xe0, 0xfb, 0xff, 0xff,
            0x97, 0xfc, 0xff, 0xff, 0x43, 0xfd, 0xff, 0xff, 0x99, 0xfd, 0xff, 0xff
        };
        static constexpr UInt8 allowCall[] = {
            0x49, 0x8b, 0xbe, 0x88, 0x00, 0x00, 0x00, 0xbe, 0x07, 0x00, 0x00, 0x00,
            0xe8, 0xe2, 0x0c, 0x00, 0x00
        };
        patcher.clearError();
        const auto startup = patcher.solveSymbol(id, "_PhwRenoir_SetupASICTasks", base, size, true);
        if (matches(startup, base, size, 0x71, startupCall, sizeof(startupCall)))
            cgpgStartupReturn = startup + 0x71 + sizeof(startupCall);
        patcher.clearError();
        static constexpr char controlSymbol[] = "_PhwRenoir_GfxOffControl";
        const auto control = patcher.solveSymbol(id, controlSymbol, base, size, true);
        if (matches(control, base, size, 0x2a9, disallowCall, sizeof(disallowCall)))
            disallowReturn = control + 0x2ba;
        if (matches(control, base, size, 0x258, powerUpCall, sizeof(powerUpCall)) &&
            matches(control, base, size, 0x4e5, controlOperations, sizeof(controlOperations)))
            powerUpReturn = control + 0x258 + sizeof(powerUpCall);
        if (matches(control, base, size, 0x30e, allowCall, sizeof(allowCall)))
            allowReturn = control + 0x30e + sizeof(allowCall);
        static constexpr UInt8 controlEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x18, 0x49, 0x89, 0xfe
        };
        static constexpr UInt8 wakeAcquireUnlockCall[] = {
            0xff, 0xc0, 0x41, 0x89, 0x85, 0xe4, 0x03, 0x00, 0x00, 0x49, 0x8b, 0x3e, 0x8b,
            0x75, 0xd0, 0xe8, 0xd2, 0xc4, 0xec, 0xff
        };
        static constexpr UInt8 wakeAcquireLockCall[] = {
            0x49, 0x8b, 0x3e, 0x48, 0x8d, 0x75, 0xd0, 0xe8, 0x2e, 0xc4, 0xec, 0xff
        };
        static constexpr UInt8 unlockPowerPlayEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x89, 0xf2, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x5d, 0xe9,
            0x00, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 lockPowerPlayEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0xf2, 0xbe, 0x01, 0x00, 0x00, 0x00, 0x5d,
            0xe9, 0x00, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 releaseLockCall[] = {
            0x49, 0x8b, 0x3e, 0x48, 0x8d, 0x75, 0xd4, 0xe8, 0xd7, 0xc4, 0xec, 0xff
        };
        static constexpr UInt8 releaseDecrement[] = {
            0x41, 0x8b, 0x85, 0xe4, 0x03, 0x00, 0x00, 0x85, 0xc0, 0x74, 0x0b, 0xff, 0xc8,
            0x41, 0x89, 0x85, 0xe4, 0x03, 0x00, 0x00, 0x75, 0x26
        };
        static constexpr UInt8 releaseUnlockCall[] = {
            0x49, 0x8b, 0x3e, 0x8b, 0x75, 0xd4, 0xe8, 0x7d, 0xc4, 0xec, 0xff
        };
        static constexpr UInt8 releaseErrorUnlockCall[] = {
            0x8b, 0x75, 0xd4, 0xe8, 0xfb, 0xc2, 0xec, 0xff
        };
        static constexpr UInt8 serviceCall[] = {
            0x49, 0x8b, 0xbe, 0x78, 0x09, 0x00, 0x00, 0x41, 0x8b, 0x37, 0x48, 0x89,
            0xda, 0xe8, 0xff, 0x13, 0xea, 0xff
        };
        static constexpr UInt8 serviceEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48,
            0x89, 0xd3, 0x49, 0x89, 0xf7, 0x49, 0x89, 0xfe, 0x48, 0x8b, 0x7f, 0x08
        };
        static constexpr UInt8 nativeDispatch[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x85, 0xff, 0x74, 0x0f, 0x48, 0x8b, 0x87,
            0xc8, 0x18, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x74, 0x16, 0x5d, 0xff, 0xe0
        };
        patcher.clearError();
        static constexpr char serviceSymbol[] =
            "__ZN20AtiPowerPlayServices15ppGfxOffControlEP20PP_IRI_GfxOffRequestP19PP_IRI_GfxOffStatus";
        const auto service = patcher.solveSymbol(id, serviceSymbol, base, size, true);
        patcher.clearError();
        const auto dispatch = patcher.solveSymbol(id, "_PHM_GfxOffControl", base, size, true);
        if (disallowReturn && powerUpReturn &&
            matches(service, base, size, 0x6c, serviceCall, sizeof(serviceCall)) &&
            matches(dispatch, base, size, 0, nativeDispatch, sizeof(nativeDispatch))) {
            nativeControlReturn = service + 0x6c + sizeof(serviceCall);
            traceRoute(patcher, id, base, size, NativeWakeRoute, controlSymbol, controlEntry,
                       controlGfxOff, originalGfxOffControl);
            traceRoute(patcher, id, base, size, PowerPlayWakeRoute, serviceSymbol, serviceEntry,
                       controlPowerPlay, originalPowerPlayControl);
        }
        bool wakeUnlockInstalled = false;
        if ((__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & NativeWakeRoute) &&
            matches(control, base, size, 0x197, wakeAcquireLockCall, sizeof(wakeAcquireLockCall)) &&
            matches(control, base, size, 0x2d6, wakeAcquireUnlockCall, sizeof(wakeAcquireUnlockCall))) {
            wakeAcquireLockReturn = control + 0x197 + sizeof(wakeAcquireLockCall);
            wakeAcquireUnlockReturn = control + 0x2d6 + sizeof(wakeAcquireUnlockCall);
            static constexpr char unlockSymbol[] = "_PECI_UnlockPowerPlay";
            patcher.clearError();
            const auto unlock = patcher.solveSymbol(id, unlockSymbol, base, size, true);
            KernelPatcher::RouteRequest unlockRoute{unlockSymbol, unlockPowerPlay, originalUnlockPowerPlay};
            wakeUnlockInstalled = matches(unlock, base, size, 0, unlockPowerPlayEntry, sizeof(unlockPowerPlayEntry)) &&
                patcher.routeMultipleShort(id, &unlockRoute, 1, base, size);
        }
        if (wakeUnlockInstalled && (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & PowerPlayWakeRoute) &&
            matches(control, base, size, 0xee, releaseLockCall, sizeof(releaseLockCall)) &&
            matches(control, base, size, 0x2f8, releaseDecrement, sizeof(releaseDecrement)) &&
            matches(control, base, size, 0x334, releaseUnlockCall, sizeof(releaseUnlockCall)) &&
            matches(control, base, size, 0x4b9, releaseErrorUnlockCall, sizeof(releaseErrorUnlockCall))) {
            wakeReleaseLockReturn = control + 0xee + sizeof(releaseLockCall);
            wakeReleaseUnlockReturn = control + 0x334 + sizeof(releaseUnlockCall);
            wakeReleaseErrorUnlockReturn = control + 0x4b9 + sizeof(releaseErrorUnlockCall);
            static constexpr char lockSymbol[] = "_PECI_LockPowerPlay";
            patcher.clearError();
            const auto lock = patcher.solveSymbol(id, lockSymbol, base, size, true);
            KernelPatcher::RouteRequest lockRoute{lockSymbol, lockPowerPlay, originalLockPowerPlay};
            if (matches(lock, base, size, 0, lockPowerPlayEntry, sizeof(lockPowerPlayEntry)) &&
                patcher.routeMultipleShort(id, &lockRoute, 1, base, size)) {
                __atomic_store_n(&mappingReleaseReady, 1, __ATOMIC_RELEASE);
                __atomic_fetch_or(&installed, WakeAcquireRoute, __ATOMIC_RELEASE);
            }
        }
        patcher.clearError();
        KernelPatcher::RouteRequest parameterRoute{parameterSymbol, sendParameter, originalSendParameter};
        if (matches(parameterAddress, base, size, 0, parameterEntry, sizeof(parameterEntry)) &&
            patcher.routeMultiple(id, &parameterRoute, 1, base, size))
            __atomic_fetch_or(&installed, 4, __ATOMIC_RELEASE);
        if (!bootRestoreOnly) {
            routePowerPlayMailbox(patcher, id, base, size, address, parameterAddress);
            routeTtlMailbox(patcher, id, base, size);
        }

        static constexpr UInt8 linkEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xf3, 0x48, 0x89,
            0xf8, 0xc7, 0x45, 0xf4, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x7f, 0x08
        };
        traceRoute(patcher, id, base, size, 8,
                   "__Z21cailQueryPCIeLinkCapsP18PowerPlayCallbacksP18_CAIL_ADAPTER_INFO",
                   linkEntry, queryLinkCaps, originalQueryLinkCaps);

        static constexpr UInt8 pgEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89,
            0xfb, 0x31, 0xc0, 0x48, 0x8d, 0x75, 0xd0, 0x48, 0x89, 0x46, 0x20
        };
        static constexpr UInt8 pgFields[] = {
            0x81, 0xbb, 0x90, 0x01, 0x00, 0x00, 0x8d, 0x00, 0x00, 0x00,
            0x75, 0x2a, 0x8b, 0x83, 0x9c, 0x01, 0x00, 0x00
        };
        static constexpr char pgSymbol[] = "_greenland_init_power_gating";
        patcher.clearError();
        const auto pgAddress = patcher.solveSymbol(id, pgSymbol, base, size, true);
        if (matches(pgAddress, base, size, 0x49, pgFields, sizeof(pgFields)))
            traceRoute(patcher, id, base, size, 16, pgSymbol, pgEntry,
                       initPowerGating, originalInitPowerGating);

        static constexpr UInt8 gfxPgEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50,
            0x48, 0x89, 0xfb, 0x40, 0xf6, 0xc6, 0x04, 0x74, 0x4d
        };
        traceRoute(patcher, id, base, size, 128, "_gc_9_1_init_gfx_power_gating",
                   gfxPgEntry, initGfxPowerGating, originalInitGfxPowerGating);

        static constexpr UInt8 reserveEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x48, 0x48, 0x89, 0x55, 0xc0
        };
        static constexpr UInt8 reserveLayout[] = {
            0x48, 0xc7, 0x83, 0x60, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x44, 0x89, 0xe1, 0x48, 0x89, 0x8b, 0x58, 0x04, 0x00, 0x00
        };
        patcher.clearError();
        const auto reserve = patcher.solveSymbol(id, "_reserve_fb_for_rlc", base, size, true);
        if (matches(reserve, base, size, 0x1aa, reserveLayout, sizeof(reserveLayout)))
            traceRoute(patcher, id, base, size, 2048, "_reserve_fb_for_rlc",
                       reserveEntry, reserveRlc, originalReserveRlc);

        static constexpr UInt8 flagsEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53,
            0x48, 0x89, 0xfb, 0x48, 0x8b, 0x8f, 0x50, 0x03, 0x00, 0x00
        };
        static constexpr UInt8 reserveFlagsCall[] = {0xe8, 0xae, 0x5c, 0xff, 0xff, 0x41, 0x89, 0xc6};
        if (matches(reserve, base, size, 0x36, reserveFlagsCall, sizeof(reserveFlagsCall))) {
            reserveFlagsReturn = reserve + 0x3b;
            traceRoute(patcher, id, base, size, 4096, "_GetActualPowerGatingSupportFlags",
                       flagsEntry, getGatingFlags, originalGetGatingFlags);
        }

        static constexpr UInt8 blockOne[] = {
            0x48, 0x81, 0xc7, 0xd0, 0x05, 0x00, 0x00, 0xeb, 0x34
        };
        static constexpr UInt8 blockSix[] = {
            0x48, 0x81, 0xc7, 0xd8, 0x05, 0x00, 0x00, 0xeb, 0x07
        };
        static constexpr UInt8 blockDispatch[] = {
            0xad, 0xff, 0xff, 0xff, 0xbe, 0xff, 0xff, 0xff, 0xc7, 0xff, 0xff, 0xff,
            0xd0, 0xff, 0xff, 0xff, 0xd9, 0xff, 0xff, 0xff, 0xe2, 0xff, 0xff, 0xff,
            0xeb, 0xff, 0xff, 0xff, 0xf4, 0xff, 0xff, 0xff
        };
        patcher.clearError();
        const auto getBlock = patcher.solveSymbol(id, "_GetReservedBlockBaseOffset", base, size, true);
        if (matches(getBlock, base, size, 0x2c, blockOne, sizeof(blockOne)) &&
            matches(getBlock, base, size, 0x59, blockSix, sizeof(blockSix)) &&
            matches(getBlock, base, size, 0x6e, blockDispatch, sizeof(blockDispatch)))
            reservedBlockBase = reinterpret_cast<ReservedBlockBase>(getBlock);

        static constexpr UInt8 goldenEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0x50, 0x03, 0x00, 0x00, 0x48, 0x85,
            0xc0, 0x74, 0x06, 0x48, 0x8b, 0x40, 0x30, 0xeb, 0x02, 0x31, 0xc0, 0x5d, 0xc3
        };
        static constexpr UInt8 mcEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0xb8, 0x02, 0x00, 0x00, 0x00, 0x83, 0xfa, 0x08, 0x77, 0x4a,
            0x48, 0x81, 0xc7, 0xa8, 0x0a, 0x00, 0x00, 0x31, 0xc9, 0xb8, 0x7a, 0x00, 0x00, 0x00
        };
        static constexpr UInt8 mcOutput[] = {
            0x31, 0xc0, 0x48, 0x85, 0xf6, 0x74, 0x19, 0x48, 0x01, 0xcf,
            0x48, 0x8b, 0x4f, 0x10, 0x48, 0x89, 0x4e, 0x10, 0x48, 0x8b, 0x0f
        };
        patcher.clearError();
        const auto golden = patcher.solveSymbol(id, "_GetGpuGoldenSettings", base, size, true);
        patcher.clearError();
        const auto info = patcher.solveSymbol(id, "_Renoir_UcodeInfo", base, size, true);
        if (matches(golden, base, size, 0, goldenEntry, sizeof(goldenEntry)) &&
            info >= base && info - base < size && 8 * sizeof(void *) <= size - (info - base)) {
            goldenSettings = reinterpret_cast<GoldenSettings>(golden);
            nativeRenoirUcodeInfo = reinterpret_cast<const void *>(info);
        }
        patcher.clearError();
        const auto mc = patcher.solveSymbol(id, "_QueryMCAddressRange", base, size, true);
        if (matches(mc, base, size, 0, mcEntry, sizeof(mcEntry)) &&
            matches(mc, base, size, 0x38, mcOutput, sizeof(mcOutput)))
            queryMcRange = reinterpret_cast<QueryMcRange>(mc);

        static constexpr UInt8 fbWriteEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x10, 0x41,
            0x89, 0xf6, 0x48, 0x89, 0xfb, 0x89, 0x55, 0xec, 0x89, 0xce, 0xe8
        };
        static constexpr UInt8 fbReadEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x10, 0x41,
            0x89, 0xf6, 0x48, 0x89, 0xfb, 0x89, 0xd6, 0xe8, 0x42, 0xbd, 0x01, 0x00
        };
        patcher.clearError();
        const auto fbWrite = patcher.solveSymbol(id, "_CailWriteDataToFBBlock", base, size, true);
        patcher.clearError();
        const auto fbRead = patcher.solveSymbol(id, "_CailReadDataFromFBBlock", base, size, true);
        if (matches(fbWrite, base, size, 0, fbWriteEntry, sizeof(fbWriteEntry)) &&
            matches(fbRead, base, size, 0, fbReadEntry, sizeof(fbReadEntry))) {
            writeFbDword = reinterpret_cast<WriteFbDword>(fbWrite);
            readFbDword = reinterpret_cast<ReadFbDword>(fbRead);
        }

        // Pin the actual owner fields, register indices and range convention
        // before using them. A mismatch leaves native startup untouched.
        const bool pinnedGc = [&]() {
            struct Pin { const char *name; size_t length; UInt64 digest; };
            constexpr Pin pins[] = {
                {"_CailInitCSBCommandBuffer",0x4b3,0x9f402a0617704bfdULL},
                {"_CailSetCSBBufferMCAddress",0x123,0xa8198b86445a5905ULL},
                {"_greenland_init_csb_header",0x2a,0x85c95ae550f99c24ULL},
                {"_gc_9_0_init_csb_header",0x3d,0x0ad1247574b4e913ULL},
                {"_gc_9_0_set_cpg_door_bell",0x7b,0x4ebfc87059f7bdf1ULL}
            };
            for (const auto &pin : pins) {
                patcher.clearError();
                const auto addr = patcher.solveSymbol(id, pin.name, base, size, true);
                patcher.clearError();
                if (addr < base || addr-base >= size || pin.length > size-(addr-base)) return false;
                UInt64 hash = 14695981039346656037ULL;
                for (size_t i=0; i<pin.length; ++i)
                    hash = (hash ^ reinterpret_cast<const UInt8 *>(addr)[i]) * 1099511628211ULL;
                if (hash != pin.digest) return false;
            }
            return true;
        }();
        __atomic_store_n(&gc93PinsVerified, pinnedGc, __ATOMIC_RELEASE);
        static constexpr UInt8 gcReadEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53,
            0x4c, 0x8b, 0xbf, 0x28, 0x03, 0x00, 0x00
        };
        patcher.clearError();
        const auto gcRead = patcher.solveSymbol(id, "_ulReadMmRegisterUlong", base, size, true);
        if (matches(gcRead, base, size, 0, gcReadEntry, sizeof(gcReadEntry)))
            readGcRegister = reinterpret_cast<ReadGcRegister>(gcRead);

        static constexpr UInt8 jumpEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x53, 0x48, 0x83, 0xec, 0x28, 0x48, 0x89, 0xfb
        };
        traceRoute(patcher, id, base, size, 256, "_Cail_Raven_InitCPJumpTable",
                   jumpEntry, initJumpTable, originalInitJumpTable);
        static constexpr UInt8 writeEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x4c, 0x8b, 0xb7, 0x28,
            0x03, 0x00, 0x00, 0x4d, 0x85, 0xf6, 0x74, 0x51
        };
        traceRoute(patcher, id, base, size, 512, "_vWriteMmRegisterUlong",
                   writeEntry, writeRegister, originalWriteRegister);

        static constexpr UInt8 smumReadEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x48, 0x85, 0xff, 0x74, 0x17, 0x48, 0x8b, 0x3f,
            0xb8, 0xff, 0xff, 0xff, 0xff, 0x83, 0xbf, 0x08, 0x02, 0x00, 0x00, 0x00,
            0x75, 0x14, 0x5d, 0xe9, 0xa3, 0x0a, 0xf9, 0xff
        };
        patcher.clearError();
        const auto smumRead = patcher.solveSymbol(id, "_SMUM_ReadRegister", base, size, true);
        if (matches(smumRead, base, size, 0, smumReadEntry, sizeof(smumReadEntry)))
            readSmuRegister = reinterpret_cast<ReadRegister>(smumRead);

        static constexpr UInt8 timestampEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec, 0x50, 0x48, 0x89, 0xfb
        };
        static constexpr UInt8 timestampMode[] = {
            0x83, 0xbf, 0x80, 0x01, 0x00, 0x00, 0x00, 0x74, 0x66
        };
        static constexpr UInt8 elapsedEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x53, 0x48, 0x83, 0xec, 0x48, 0x48, 0x89, 0xcb, 0x31, 0xc9
        };
        static constexpr UInt8 waitBudgetField[] = {
            0x89, 0xd0, 0x48, 0x8b, 0x17, 0x44, 0x8b, 0x82, 0x14, 0x02, 0x00, 0x00
        };
        patcher.clearError();
        const auto timestamp = patcher.solveSymbol(id, "_PECI_GetSystemTimeStamp", base, size, true);
        patcher.clearError();
        const auto elapsed = patcher.solveSymbol(id, "_PECI_GetElapsedTime", base, size, true);
        patcher.clearError();
        const auto nativeWait = patcher.solveSymbol(id, "_SMUM_WaitForRegisterUnequal", base, size, true);
        if (matches(timestamp, base, size, 0, timestampEntry, sizeof(timestampEntry)) &&
            matches(timestamp, base, size, 0x30, timestampMode, sizeof(timestampMode)) &&
            matches(elapsed, base, size, 0, elapsedEntry, sizeof(elapsedEntry)) &&
            matches(nativeWait, base, size, 0xd, waitBudgetField, sizeof(waitBudgetField))) {
            powerPlayTimestamp = reinterpret_cast<PowerPlayTimestamp>(timestamp);
            powerPlayElapsed = reinterpret_cast<PowerPlayElapsed>(elapsed);
        }

        static constexpr UInt8 readEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xec,
            0x48, 0x41, 0x89, 0xf7, 0x49, 0x89, 0xfe
        };
        static constexpr UInt8 statusCall[] = {
            0x48, 0x8b, 0x3b, 0xbe, 0xc8, 0x68, 0x01, 0x00, 0xe8, 0x1a, 0xf8, 0xec, 0xff
        };
        patcher.clearError();
        const auto status = patcher.solveSymbol(id, "_Renoir_IsGfxPoweredOff", base, size, true);
        if (matches(status, base, size, 0x49, statusCall, sizeof(statusCall))) {
            statusReadReturn = status + 0x49 + sizeof(statusCall);
            traceRoute(patcher, id, base, size, 1024, "_PECI_ReadRegister",
                       readEntry, readRegister, originalReadRegister);
        }

        static constexpr UInt8 srmEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x89, 0xf3, 0x49, 0x89,
            0xfe, 0xbe, 0x80, 0xec, 0x00, 0x00
        };
        traceRoute(patcher, id, base, size, 32, "_gc_9_0_enable_srm", srmEntry,
                   enableSaveRestore9_0, originalEnableSaveRestore9_0);
        traceRoute(patcher, id, base, size, 64, "_gc_9_2_1_enable_srm", srmEntry,
                   enableSaveRestore9_2_1, originalEnableSaveRestore9_2_1);
    }
    patcher.clearError();
}

const char *mode2NativeBlocker() {
    if (!__atomic_load_n(&nativeGfx9HardwareVtable, __ATOMIC_ACQUIRE))
        return "gfx9_hardware";
    if (!__atomic_load_n(&nativeTtlServicesReady, __ATOMIC_ACQUIRE))
        return "ttl_service_layout";
    if (!__atomic_load_n(&nativeMode2RoutesInstalled, __ATOMIC_ACQUIRE))
        return "ttl_reset_routes";
    if (!__atomic_load_n(&powerPlayMailboxReady, __ATOMIC_ACQUIRE))
        return "powerplay_routes";
    if (!__atomic_load_n(&ttlMailboxRoutesReady, __ATOMIC_ACQUIRE))
        return "ttl_mailbox_routes";
    if (!RenoirMode2::nativeRecoveryBindingsReady())
        return "reset_engine_bindings";
    if (const auto *writer = __atomic_load_n(&unsupportedMailboxWriter, __ATOMIC_ACQUIRE))
        return writer;
    if (!verifiedTtlReplyBinding())
        return "ttl_reply_bindings";
    if (!__atomic_load_n(&ttlMailboxContext, __ATOMIC_ACQUIRE))
        return "mailbox_context";
    constexpr auto required = ProgramVmRoute | VmAckRoutes | GartAckRoute | WakeAcquireRoute | (1u << 31);
    if ((__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & required) != required ||
        !__atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&mappingReleaseReady, __ATOMIC_ACQUIRE))
        return "awake_control";
    return nullptr;
}

bool mode2RecoveryAvailable() {
    return mode2NativeBlocker() == nullptr;
}

bool canEnterMode2Recovery(const void *accelerator) {
    const auto *hardware = ttlField<const void *>(accelerator, 0x1a38);
    const auto check = isNativeGfx9Hardware(hardware)
        ? RenoirMode2::checkNativeRecovery(ttlField<const void *>(hardware, 0x338), hardware)
        : RenoirMode2::OwnershipCheck{RenoirMode2::OwnershipCheck::Hardware};
    const auto irq = IOSimpleLockLockDisableInterrupt(vmAckLock);
    nativeMode2Ownership = check;
    nativeMode2OwnerCheck = check.ready() ? 1u : 2u;
    IOSimpleLockUnlockEnableInterrupt(vmAckLock, irq);
    return check.ready();
}

RenoirDmaUnwire::NativeResetResult recoverNativeMode2(const RenoirDmaUnwire::LockedWorkloop &scope, const RenoirVm::ScopedReset &reset,
                        RenoirDmaUnwire::NativeChannelReset channels) {
    using RenoirDmaUnwire::NativeResetResult;
    auto *accelerator = scope.accelerator();
    const auto *hardware = ttlField<const void *>(accelerator, 0x1a38);
    if (!mode2RecoveryAvailable() || !isNativeGfx9Hardware(hardware))
        return NativeResetResult::Rejected;
    const RenoirDmaUnwire::ScopedWakeHold wake{const_cast<void *>(hardware)};
    if (wake.retirementReadiness() != RenoirWake::Result::Ready)
        return NativeResetResult::Rejected;
    const auto *services = ttlField<const void *>(hardware, 0x338);
    struct WorkloopOwner {
        const RenoirDmaUnwire::LockedWorkloop &scope;
        const RenoirVm::ScopedReset &reset;
        RenoirDmaUnwire::NativeChannelReset channels;
        void *smu;
        bool committed = false;
    } owner{scope, reset, channels, __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE)};

    const auto stopped = [](void *context) {
        auto &owner = *static_cast<WorkloopOwner *>(context);
        // Mode 2 invokes this callback after sealing the hardware epoch
        // and immediately before its first possible engine mutation.
        owner.committed = true;
        return owner.reset.ownsExclusiveEpoch() &&
            RenoirDmaUnwire::nativeReplayRecovery(owner.scope.accelerator()) == &owner.reset;
    };
    const auto awake = [](void *context) {
        return sampleWakeState(static_cast<WorkloopOwner *>(context)->smu) == RenoirWake::State::Awake;
    };
    const auto restore = [](void *, const void *gvm, const RenoirMode2::ClientTranslations &clients) {
        return RenoirMode2::restoreCapturedClients(gvm, clients);
    };
    const auto deadline = [](void *) -> UInt64 {
        UInt64 until = 0;
        clock_interval_to_deadline(10, NSEC_PER_MSEC, &until);
        return until;
    };
    const auto retire = [](void *context, uint64_t generation) {
        return RenoirDmaUnwire::reconcileMode2Retirements(static_cast<WorkloopOwner *>(context)->scope, generation);
    };
    const auto complete = [](void *context) {
        const auto channels = static_cast<WorkloopOwner *>(context)->channels;
        return channels.complete(channels.owner);
    };
    __atomic_fetch_add(&nativeMode2Attempts, 1, __ATOMIC_RELAXED);
    const auto result = RenoirMode2::run(reset, services, hardware, &owner, stopped, awake,
                                        restore, deadline, {}, retire, complete);
    __atomic_store_n(&nativeMode2Result, static_cast<unsigned>(result), __ATOMIC_RELEASE);
    if (result == RenoirMode2::Result::Complete)
        return NativeResetResult::Reconciled;
    return owner.committed ? NativeResetResult::Failed : NativeResetResult::Rejected;
}

void startTrace() {
    // The OS build string is set by userspace after early kext bootstrap.
    static constexpr char target[] = "Darwin Kernel Version 24.6.0: Sun Oct 11 23:36:58 PDT 2026; "
                                     "root:xnu-11417.140.69.713.47~2/RELEASE_X86_64";
    if (strcmp(version, target) != 0) {
        __atomic_store_n(&registration, -2, __ATOMIC_RELAXED);
        return;
    }
    if (gateTrial) GateTrial::barLock=IOSimpleLockAlloc();
    queueOwnershipRequested = gateTrial || (!bootRestoreOnly && checkKernelArgument("-surfacepm-uq"));
    vmAckLock = IOSimpleLockAlloc();
#ifdef SURFACE_MAP_LIFETIME_TRACE
    mappingTraceLock = IOSimpleLockAlloc();
#endif
    videoFenceLock = IOSimpleLockAlloc();
    RenoirDmaUnwire::setWakeControl(nativeWakeControl);
    RenoirDmaUnwire::setSdmaRegisterReader(sampleSdmaAck);
    RenoirDmaUnwire::setSdmaIdleCheck(sampleSdmaIdle);
    if (!bootRestoreOnly && vmAckLock && checkKernelArgument("-surfacepm-mode2"))
        RenoirDmaUnwire::setRetirementRecovery(recoverNativeMode2, mode2RecoveryAvailable, canEnterMode2Recovery);
    const auto result = lilu.onKextLoad(targets, arrsize(targets), loadTarget);
    __atomic_store_n(&registration, static_cast<int>(result), __ATOMIC_RELAXED);
}
}

void bindGateStatus(const volatile UInt32 *address) {
    using namespace GateTrial;
    if (!gateTrial || !barLock) return;
    const auto irq=IOSimpleLockLockDisableInterrupt(barLock);
    put(statusWord,address);
    IOSimpleLockUnlockEnableInterrupt(barLock,irq);
}
IOReturn armGateTrial() {
    using namespace GateTrial;
    if (!gateTrial || !gpuTrialOptIn("SurfaceRenoirEntryTrial") || blocker() || gfxWakeRequired())
        return kIOReturnNotReady;
    const auto epoch=RenoirVm::hardwareResetEpoch.available();
    if (!epoch) return kIOReturnNotReady;
    if (!move(GateTrial::Idle,Busy)) return kIOReturnBusy;
    put(generation,epoch);
    put(phase,CycleArmed);
    return kIOReturnSuccess;
}
void sampleGateTrial() {
    if (gateTrial) GateTrial::observeStatus();
}
// Closed is terminal. Release/acquire publishes records after the
// mailbox owner has excluded doorbells and completed the last wake.
OSData *computeSnapshot() {
    if (!gateTrial || !schedulerWritebackLock) return nullptr;
    struct Report : RenoirCompute::Report { RenoirStartup::Snapshot startup; UInt64 passive[5]; };
    static_assert(sizeof(Report)==5160+680+40);
    auto *r=static_cast<Report *>(IOMalloc(sizeof(Report)));
    if (!r) return nullptr;
    startupEvidence.snapshot(r->startup);
    for (unsigned i=0;i<5;++i) r->passive[i]=__atomic_load_n(&passiveStates[i],__ATOMIC_RELAXED);
    r->pinned=__atomic_load_n(&computeTable,__ATOMIC_ACQUIRE)!=0;
    r->startupSeen=__atomic_load_n(&originalCgpgSeen,__ATOMIC_ACQUIRE);
    r->startupArgument=__atomic_load_n(&originalCgpgArgument,__ATOMIC_RELAXED);
    const auto irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    r->currentEpoch=RenoirVm::hardwareResetEpoch.available();
    r->currentLifetime=RenoirDmaUnwire::schedulerObservationLifetime();
    memcpy(r->rows,computeEvidence.rows,sizeof(r->rows));
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
    auto *data=OSData::withBytes(r,sizeof(Report));
    IOFree(r,sizeof(Report));
    return data;
}
const void *closedRtWindows(unsigned &length) {
    using namespace GateTrial;
    length=0;
    if (!gateTrial || get(phase)!=Closed || !get(submitReturn)) return nullptr;
    const auto n=get(windows);
    if (!n || n>64) return nullptr;
    length=n*sizeof(RtWindow);
    return rtWindows;
}
OSString *gateSnapshot() {
    using namespace GateTrial;
    char info[1152];
    const auto reason=blocker();
    snprintf(info,sizeof(info),"phase=%u blocker=%s windows=%u admission=%u epoch=%llu enable=%u disable=%u restored=%u prior=%u post=%u off_samples=%u first_off=%llu last_off=%llu allow=%llu wake=%llu rt_pre=%llu rt_post=%llu context=%u db_off=%llu db_awake=%llu sw_start=%llu blit=%u dispatch=%u queue=%u unresolved=%u concurrent_drains=%u deny_state=%u qualified=%u retirements=%u detached=%u switch=%u vts=%u vdrain=%u unstable=%u cause=%u vjoin=%u vmiss=%u pg_on=0x%x cntl_on=0x%x safe_on=0x%x step=%u mapped=%u fa_busy=%u auto_pg=0x%x hiq_route=%u hiq_pin=%u hiq_first=%llu uq_first=%llu tail_first=%llu hiq_pair=0x%llx hiq_owned=%u unmap=%llu stamp=%u drain=%llu quiet=%llu map_first=%llu map_starts=%llu map_ends=%llu quiet_windows=%u mapped_windows=%u remapped_windows=%u allowed_ticks=%llu max_ticks=%llu early_n=%u early_awake=%u early_off=%u early_drained=%u early_max=%llu setup_enter=%u setup_done=%u setup_stamp=%u early_free=%u early_nohiq=%u fa_owners=%u",
        get(phase),reason?reason:"none",get(windows),get(RenoirAdmission::state),get(generation),get(enabledReply),
        get(disabledReply),get(restored),get(prior),get(post),get(offSamples),get(firstOff),get(lastOff),
        get(allowTick),get(wakeTick),get(ringBefore),get(ringAfter),get(contextValid),get(dbOff),get(dbAwake),get(swStart),
        get(RenoirAdmission::outstanding[RenoirAdmission::Resource]),get(RenoirAdmission::outstanding[RenoirAdmission::Dispatch]),
        get(RenoirAdmission::outstanding[RenoirAdmission::Queue]),get(RenoirAdmission::outstanding[RenoirAdmission::Unresolved]),
        get(schedulerConcurrentDrains),get(admissionAtRequest),get(policyChecks),get(RenoirAdmission::outstanding[RenoirAdmission::Retirement]),get(dispatchOwners.detached),get(queueHandoffs),get(videoCallbacks),get(videoDispatches),get(unstableDispatches),get(dispatchOwners.cause),get(videoJoined),get(videoJoinMiss),get(enabledPg),get(enabledControl),get(enabledSafe),get(enabledContextStep),
        get(RenoirAdmission::outstanding[RenoirAdmission::MappedDoorbell]),get(firstAdmission),get(firstAutoPg),
        get(hiqRouted),get(hiqPinStage),get(firstHiq),get(firstUq),get(firstTail),get(hiqBefore),
        get(RenoirAdmission::outstanding[RenoirAdmission::Hiq]),get(lastUnmap),get(unmapStamp),
        hiqLifetime.proof(RenoirVm::hardwareResetEpoch.available()),get(quietTicket),
        get(firstMapping),get(mappingStarts),get(mappingEnds),get(quietWindows),
        get(mappedWindows),get(changedWindows),get(totalAllowed),get(longestAllowed),
        get(earlySamples),get(earlyAwake),get(earlyOff),get(earlyDrained),get(earlyMax),
        get(setupEntered),get(setupDone),get(setupStamp),get(earlyFree),get(earlyNoHiq),get(firstOwners));
    return OSString::withCString(info);
}

IOReturn armGfxQueueTest() {
    if (!gpuTrialOptIn("SurfaceRenoirEntryTrial") ||
        !(__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & 8192) ||
        __atomic_load_n(&wakeCheckResult, __ATOMIC_ACQUIRE) !=
            static_cast<unsigned>(RenoirWake::Result::Ready))
        return kIOReturnNotReady;
    unsigned expected = QueueTestPhase::Idle;
    return __atomic_compare_exchange_n(&queueTest, &expected, QueueTestPhase::Armed, false,
                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED)
        ? kIOReturnSuccess : kIOReturnBusy;
}

IOReturn armGfxPowerUpDiagnostic() {
    constexpr auto required = NativeWakeRoute | PowerPlayWakeRoute;
    if ((__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & required) != required ||
        !gpuTrialOptIn("SurfaceRenoirEntryTrial") ||
        !__atomic_load_n(&eligibleWakeCallbacks, __ATOMIC_RELAXED) ||
        __atomic_load_n(&cgpgDisabled, __ATOMIC_RELAXED) != 1 ||
        __atomic_load_n(&cgpgEnabled, __ATOMIC_RELAXED) ||
        __atomic_load_n(&wakeCheckResult, __ATOMIC_ACQUIRE) !=
            static_cast<unsigned>(RenoirWake::Result::Ready))
        return kIOReturnNotReady;
    unsigned expected = WakeIdle;
    return __atomic_compare_exchange_n(&wakeRequestPhase, &expected, WakeArmed, false,
                                       __ATOMIC_RELEASE, __ATOMIC_RELAXED)
        ? kIOReturnSuccess : kIOReturnBusy;
}

IOReturn armGfxMode2Trial() {
    if (!checkKernelArgument("-surfacepm-mode2") || !mode2RecoveryAvailable())
        return kIOReturnNotReady;
    return RenoirDmaUnwire::armRecoveryTrial();
}

OSString *gfxOffTraceSnapshot() {
    char report[512];
    auto read = [](const UInt64 &field) { return __atomic_load_n(&field, __ATOMIC_RELAXED); };
    const auto reply = read(lastCgpgReply);
    const auto realtimeRingPublishes = read(realtimeTailWrites[NoRegister]) +
        read(realtimeTailWrites[Mapped]) + read(realtimeTailWrites[Register]) +
        read(realtimeTailWrites[PciDoorbell]);
    snprintf(report, sizeof(report),
             "routes=%u timer=%llu changed_access=%llu pending_before=%llu pending_after=%llu "
             "power_up_ok=%llu power_up_failed=%llu allow_ok=%llu allow_failed=%llu "
             "disallow_ok=%llu disallow_failed=%llu callbacks_seen=%u registration=%d "
             "lilu_access=%d eligibility=%d cgpg_enable_ok=%llu cgpg_disable_ok=%llu "
             "cgpg_failed=%llu cgpg_last_arg=0x%x cgpg_last_reply=0x%x qt=%u qr=0x%x pu=%u "
             "sw=%llu hb=%llu hr=%llu rr=%llu ud=%llu um=%llu",
             __atomic_load_n(&installed, __ATOMIC_ACQUIRE), read(timerCalls), read(accessChanges),
             read(pendingAtEntry), read(pendingAfterCall), read(messages[0].accepted), read(messages[0].rejected),
             read(messages[1].accepted), read(messages[1].rejected), read(messages[2].accepted),
             read(messages[2].rejected), __atomic_load_n(&seen, __ATOMIC_RELAXED),
             __atomic_load_n(&registration, __ATOMIC_RELAXED), __atomic_load_n(&accessStatus, __ATOMIC_RELAXED),
             __atomic_load_n(&eligibility, __ATOMIC_RELAXED), read(cgpgEnabled), read(cgpgDisabled),
             read(cgpgRejected), static_cast<unsigned>(reply >> 16), static_cast<unsigned>(reply & UINT16_MAX),
             __atomic_load_n(&queueTest, __ATOMIC_ACQUIRE),
             static_cast<unsigned>(__atomic_load_n(&queueRetryStatus, __ATOMIC_RELAXED)),
             __atomic_load_n(&recoveryState, __ATOMIC_RELAXED), read(softwareDispatches),
             read(hardwareBuffers), read(hardwareRingPublishes), realtimeRingPublishes,
             read(userDoorbellWrites), read(userQueueMemoryInits));
    return OSString::withCString(report);
}

OSString *gfxRingTraceSnapshot() {
    char report[512];
    UInt64 encode=0, decode=0, issued=0, completed=0, invalidated=0;
    unsigned pending=0, faults=0, reject=0;
    UInt64 scheduled=0;
    if (videoFenceLock) {
        VideoLock lock;
        scheduled=scheduledVideo; reject=videoReject;
        encode=videoCommits[0]; decode=videoCommits[1];
        issued=videoLedger.issued; completed=videoLedger.completed;
        invalidated=videoLedger.invalidated; pending=videoLedger.pending; faults=videoLedger.faults;
    }
    const auto read = [](const UInt64 &field) { return __atomic_load_n(&field, __ATOMIC_RELAXED); };
    snprintf(report, sizeof(report),
             "rt_head_writeback=%llu rt_head_register=%llu rt_head_absent=%llu "
             "rt_tail_doorbell=%llu rt_tail_other_mapped=%llu rt_tail_register=%llu rt_tail_absent=%llu "
             "vcn_bound=%u enc=%llu dec=%llu issued=%llu completed=%llu invalidated=%llu pending=%u faults=%u "
             "vcn_sched=%llu vcn_reject=0x%x live_cntl=0x%x live_safe=0x%x live_pg=0x%x",
             read(realtimeHeadReads[Mapped]), read(realtimeHeadReads[Register]),
             read(realtimeHeadReads[NoRegister]), read(realtimeTailWrites[PciDoorbell]),
             read(realtimeTailWrites[Mapped]),
             read(realtimeTailWrites[Register]), read(realtimeTailWrites[NoRegister]),
             unsigned(__atomic_load_n(&videoFenceRouted,__ATOMIC_ACQUIRE)),encode,decode,issued,
             completed,invalidated,pending,faults,scheduled,reject,
             __atomic_load_n(&liveRlcControl,__ATOMIC_ACQUIRE),
             __atomic_load_n(&liveRlcSafe,__ATOMIC_ACQUIRE),
             __atomic_load_n(&liveRlcPg,__ATOMIC_ACQUIRE));
    return OSString::withCString(report);
}

OSString *gfxWakeRequestSnapshot() {
    char report[192];
    const auto phase = __atomic_load_n(&wakeRequestPhase, __ATOMIC_ACQUIRE);
    snprintf(report, sizeof(report), "phase=%u eligible=%llu native_status=%u native_output=%u",
             phase, __atomic_load_n(&eligibleWakeCallbacks, __ATOMIC_RELAXED),
             __atomic_load_n(&wakeRequestStatus, __ATOMIC_RELAXED),
             __atomic_load_n(&wakeRequestOutput, __ATOMIC_RELAXED));
    return OSString::withCString(report);
}

OSString *gfxVmTraceSnapshot() {
    char report[2048];
    const auto read = [](const UInt64 &field) { return __atomic_load_n(&field, __ATOMIC_RELAXED); };
    const auto released = [&](InhibitRelease result) { return read(mappingReleaseResults[static_cast<unsigned>(result)]); };
    const auto gart = [&](GartOperation op, GartCompletion result) {
        return read(gartResults[static_cast<unsigned>(op)][static_cast<unsigned>(result)]);
    };
    const auto reset = __atomic_load_n(&ttlResetObservation, __ATOMIC_RELAXED);
    const auto trial = RenoirDmaUnwire::recoveryTrialReport();
    auto *blocker = RenoirDmaUnwire::retirementRecoveryBlocker();
    if (!blocker && !trial.ownerAvailable)
        blocker = "workloop_owner";
    const auto *nativeBlocker = blocker && strcmp(blocker, "native_bindings") == 0 ? mode2NativeBlocker() : nullptr;
    const auto *writer = __atomic_load_n(&unsupportedMailboxWriter, __ATOMIC_ACQUIRE);
    unsigned ownerCheck = 0;
    RenoirMode2::OwnershipCheck ownership{};
    if (vmAckLock) {
        const auto irq = IOSimpleLockLockDisableInterrupt(vmAckLock);
        ownership = nativeMode2Ownership;
        ownerCheck = nativeMode2OwnerCheck;
        IOSimpleLockUnlockEnableInterrupt(vmAckLock, irq);
    }
    snprintf(report, sizeof(report),
             "gart_program=%llu masked_program=%llu other_program=%llu dma_emit=%llu update_notify=%llu "
             "ttl_reset_policy=%#x ttl_smu_reset=%u ttl_mode2_routes=%u gfxhub_ack=%llu mmhub_ack=%llu "
             "gfxhub_unconfirmed=%llu mmhub_unconfirmed=%llu gart_confirmed=%llu gart_unconfirmed=%llu "
             "allow_route=%u allow_released=%llu allow_fw_error=%llu allow_held=%llu allow_unconfirmed=%llu "
             "mapping_wake_ok=%llu mapping_wake_failed=%llu "
             "gart_map_ack=%llu gart_map_unconfirmed=%llu gart_map_no_flush=%llu "
             "gart_release_ack=%llu gart_release_unconfirmed=%llu gart_release_no_flush=%llu "
             "vm_hw_epoch=%llu vm_resets_active=%u vm_reset_routes=%u "
             "mode2_ready=%u mode2_owner_check=%u mode2_attempts=%llu mode2_result=%u "
             "mode2_trial=%u mode2_scheduler_hw_route=%u mode2_scheduler_hw_late=%llu replay_submitted=%u replay_mappings_retired=%u "
             "mode2_blocker=%s mode2_native_blocker=%s mode2_mailbox_command=%#x "
             "mode2_mailbox_prebind=%u mode2_mailbox_callback=%s+%#llx mode2_ttl_reply_reads=%llu "
              "mode2_desc_pm4=%#llx/%#llx mode2_desc_sdma=%#llx/%#llx mode2_desc_compute=%#llx/%#llx mode2_compute_unassigned=%#x "
             "mode2_trial_blocker=%s mode2_attach=%s mode2_idle_blocker=%s mode2_sdma_binding=%#llx "
             "mode2_owner_failures=%#x mode2_engine_failures=%#x mode2_pm4_failures=%#x "
             "mode2_prior_mode=%u mode2_selected_mode=%u mode2_uq_processes=%u "
             "mode2_vcn=%s/%#x/%#x/%#x mode2_jpeg=%s/%#x/%#x mode2_uq=%s/%u/%u/%u/%u mode2_uq_transport=%s",
             read(gartVmCalls), read(maskedVmCalls), read(otherVmCalls), read(vmDmaPackets), read(vmUpdateEnds),
             reset & 0xffff, reset >> 16, static_cast<unsigned>(__atomic_load_n(&nativeMode2RoutesInstalled, __ATOMIC_ACQUIRE)),
             read(vmAcknowledged[0]), read(vmAcknowledged[1]),
             read(vmAckUnconfirmed[0]), read(vmAckUnconfirmed[1]), read(gartConfirmed), read(gartUnconfirmed),
             __atomic_load_n(&mappingReleaseReady, __ATOMIC_ACQUIRE), released(InhibitRelease::Released),
             released(InhibitRelease::ReleasedWithError), released(InhibitRelease::Held),
             released(InhibitRelease::Unconfirmed), read(mappingWakeAccepted), read(mappingWakeFailed),
             gart(GartOperation::Commit, GartCompletion::Confirmed),
             gart(GartOperation::Commit, GartCompletion::Unconfirmed),
             gart(GartOperation::Commit, GartCompletion::NoFlush),
             gart(GartOperation::Release, GartCompletion::Confirmed),
             gart(GartOperation::Release, GartCompletion::Unconfirmed),
             gart(GartOperation::Release, GartCompletion::NoFlush),
             RenoirVm::hardwareResetEpoch.generation(), RenoirVm::hardwareResetEpoch.active(),
             __atomic_load_n(&vmResetRoutes, __ATOMIC_ACQUIRE),
             static_cast<unsigned>(!blocker),
             ownerCheck, read(nativeMode2Attempts),
             __atomic_load_n(&nativeMode2Result, __ATOMIC_ACQUIRE),
             trial.phase, __atomic_load_n(&schedulerTimestampRouted, __ATOMIC_ACQUIRE),
             read(schedulerLateHardwareRecords), trial.submitted, trial.retiredMappings, blocker ? blocker : "none",
             nativeBlocker ? nativeBlocker : "none",
             writer ? __atomic_load_n(&unsupportedMailboxCommand, __ATOMIC_RELAXED) : 0,
             writer ? static_cast<unsigned>(__atomic_load_n(&unsupportedMailboxBeforeBinding, __ATOMIC_RELAXED)) : 0,
             writer ? __atomic_load_n(&unsupportedMailboxCallbackImage, __ATOMIC_RELAXED) : "none",
             writer ? __atomic_load_n(&unsupportedMailboxCallbackOffset, __ATOMIC_RELAXED) : 0ull, read(ttlReplyReads),
             trial.descriptors[0].failed, trial.descriptors[0].skipped,
             trial.descriptors[1].failed, trial.descriptors[1].skipped,
             trial.descriptors[2].failed, trial.descriptors[2].skipped, trial.descriptors[2].unassignedVmids,
             trial.blocker ? trial.blocker : "none", trial.attachStatus ? trial.attachStatus : "none",
             __atomic_load_n(&replayIdleBlocker, __ATOMIC_ACQUIRE) ?: "none", read(replaySdmaBinding),
             ownership.failures, ownership.engines, ownership.pm4, ownership.priorMode,
             RenoirMode2::nativeSelectedResetMode(), ownership.userQueueProcesses,
             ownership.vcnBlocker ? ownership.vcnBlocker : "none",
             ownership.vcnSample.power, ownership.vcnSample.fsm, ownership.vcnSample.status,
             ownership.jpegBlocker ? ownership.jpegBlocker : "none",
             ownership.jpegSample.power, ownership.jpegSample.fsm,
             ownership.userQueueEvidence.blocker ? ownership.userQueueEvidence.blocker : "none",
             ownership.userQueueEvidence.registered, ownership.userQueueEvidence.resident,
             ownership.userQueueEvidence.pending, ownership.userQueueEvidence.mapped,
             ownership.userQueueEvidence.transportBlocker ? ownership.userQueueEvidence.transportBlocker : "none");
    return OSString::withCString(report);
}

#ifdef SURFACE_MAP_LIFETIME_TRACE
OSString *gfxMappingTraceSnapshot() {
    constexpr size_t EventLimit = 64;
    constexpr size_t TextBytes = 24576;
    auto *records = static_cast<RenoirMappingTrace::Event *>(IOMalloc(sizeof(RenoirMappingTrace::Event) * EventLimit));
    auto *text = static_cast<char *>(IOMalloc(TextBytes));
    if (!records || !text) {
        if (records) IOFree(records, sizeof(RenoirMappingTrace::Event) * EventLimit);
        if (text) IOFree(text, TextBytes);
        return nullptr;
    }
    RenoirMappingTrace::SnapshotStats stats{};
    size_t count = 0;
    if (mappingTraceLock) {
        const auto irq = IOSimpleLockLockDisableInterrupt(mappingTraceLock);
        count = mappingTrace.copyRecent(records, EventLimit, stats);
        IOSimpleLockUnlockEnableInterrupt(mappingTraceLock, irq);
    }
    int used = snprintf(text, TextBytes,
        "S first=%llu last=%llu overwritten=%llu untracked=%llu active=%u map_route=%u vmid_route=%u fence_route=%u\n",
        static_cast<unsigned long long>(stats.firstSequence),
        static_cast<unsigned long long>(stats.lastSequence),
        static_cast<unsigned long long>(stats.overwritten),
        static_cast<unsigned long long>(stats.untrackedAllocations), stats.activeMappings,
        (__atomic_load_n(&installed, __ATOMIC_ACQUIRE) & (1u << 31)) ? 1u : 0u,
        unsigned(__atomic_load_n(&mappingTraceVmidRouted, __ATOMIC_ACQUIRE)),
        unsigned(__atomic_load_n(&mappingTraceTimestampRouted, __ATOMIC_ACQUIRE)));
    for (size_t i = 0; used > 0 && i < count && static_cast<size_t>(used) < TextBytes; ++i) {
        const auto &e = records[i];
        const int n = snprintf(text + used, TextBytes - static_cast<size_t>(used),
            "E %llu %llu %u %llu %llx %llx %llx %llx %llx %llx %llx %u %u %u %u %u %llu %llu %llu\n",
            static_cast<unsigned long long>(e.sequence), static_cast<unsigned long long>(e.tick), e.kind,
            static_cast<unsigned long long>(e.allocation), static_cast<unsigned long long>(e.context),
            static_cast<unsigned long long>(e.backing), static_cast<unsigned long long>(e.mapping),
            static_cast<unsigned long long>(e.channel), static_cast<unsigned long long>(e.gpuVa),
            static_cast<unsigned long long>(e.size), static_cast<unsigned long long>(e.offset),
            e.vmid0, e.vmid1, e.flags, e.result, e.aux,
            static_cast<unsigned long long>(e.submitted), static_cast<unsigned long long>(e.completed),
            static_cast<unsigned long long>(e.consumer));
        if (n < 0)
            break;
        used += n;
    }
    auto *result = OSString::withCString(text);
    IOFree(records, sizeof(RenoirMappingTrace::Event) * EventLimit);
    IOFree(text, TextBytes);
    return result;
}
#endif

OSString *gfxInitTraceSnapshot() {
    char report[512];
    auto read = [](const UInt64 &field) { return __atomic_load_n(&field, __ATOMIC_RELAXED); };
    const auto adapter = read(lastAdapterQuery);
    const auto init = read(lastPowerGatingInit);
    snprintf(report, sizeof(report),
             "adapter_queries=%llu adapter_family=0x%x pg_mask=0x%x "
             "pg_inits=%llu cail_family=0x%x cail_revision=0x%x pg_result=0x%x "
             "srm90_enabled=%llu srm90_disabled=%llu srm921_enabled=%llu srm921_disabled=%llu "
             "gfx_pg_calls=%llu gfx_pg_flags=0x%x",
             read(adapterQueries), static_cast<UInt32>(adapter >> 32), static_cast<UInt32>(adapter),
             read(powerGatingInits), static_cast<UInt16>(init >> 16), static_cast<UInt16>(init),
             static_cast<UInt32>(init >> 32),
             read(saveRestoreEnabled[0]), read(saveRestoreDisabled[0]),
             read(saveRestoreEnabled[1]), read(saveRestoreDisabled[1]),
             read(gfxPowerGatingCalls), __atomic_load_n(&gfxPowerGatingFlags, __ATOMIC_RELAXED));
    return OSString::withCString(report);
}

OSString *gfxWakeTraceSnapshot() {
    char report[1536];
    auto read = [](const UInt64 &field) { return __atomic_load_n(&field, __ATOMIC_RELAXED); };
    const auto doorbellSampled = __atomic_load_n(&mecDoorbellSampled, __ATOMIC_ACQUIRE);
    snprintf(report, sizeof(report),
             "reserve_enter=%llu reserve_return=%llu reserve_result=0x%x reserve_cp_span=%llu "
             "reserve_flags_reads=%u reserve_flags=0x%x reserve_applied=%u mapping_checks=0x%x "
             "descriptor_dwords=%u native_desc_mask=0x%x mc_type=%u mc_rc=0x%x mc_checks=0x%x "
             "copy_checks=0x%x copy_started=%u copy_dwords=%u copy_mismatches=%u "
             "publish_checks=0x%x publish_started=%u publish_verified=%u "
             "gc_enter=%llu gc_return=%llu jump_enter=%llu jump_return=%llu "
             "jump_writes=%llu jump_class=%u jump_write_tick=%llu rlc_writes=%llu rlc_bits=0x%x "
             "cgpg_issue=%llu cgpg_reply=%llu up_issue=%llu up_reply=%llu "
             "allow_issue=%llu allow_reply=%llu disallow_issue=%llu disallow_reply=%llu "
             "native_reads=%llu,%llu,%llu,%llu first_state_ticks=%llu,%llu,%llu,%llu "
             "last_state_ticks=%llu,%llu,%llu,%llu "
             "eg=0x%x rlc_rb=0x%x rlc_e=0x%x rlc_rt=%llu rlc_wt=%llu fa=0x%x fat=%llu wc=%u wb=%llu "
             "gc93_pinned=%u gc93_checks=0x%x mec_db_rd=%u mec_db_lo=0x%x mec_db_hi=0x%x mec_db_writes=%u,%u cp_changed=%u "
             "first_image=%u startup_writes=%u first_verified=%u epoch=%llu gc_regs=%x,%x,%x,%x,%x,%x "
             "sources=%u checked=%u passed=%u rejected=%u pre_state=%u,%u,%u,%u,%u off_restore=%u video=%llu vcn_route=%u",
             read(reserveEntered), __atomic_load_n(&reserveReturned, __ATOMIC_ACQUIRE),
             __atomic_load_n(&reserveResult, __ATOMIC_RELAXED), read(reserveCpSpan),
             __atomic_load_n(&reserveFlagsReads, __ATOMIC_ACQUIRE),
             __atomic_load_n(&reserveFlags, __ATOMIC_RELAXED),
             __atomic_load_n(&reserveApplied, __ATOMIC_RELAXED),
             __atomic_load_n(&mappingChecks, __ATOMIC_RELAXED),
             __atomic_load_n(&descriptorDwords, __ATOMIC_RELAXED),
             __atomic_load_n(&nativeDescriptors, __ATOMIC_RELAXED),
             __atomic_load_n(&mcType, __ATOMIC_RELAXED), __atomic_load_n(&mcResult, __ATOMIC_RELAXED),
             __atomic_load_n(&mcChecks, __ATOMIC_RELAXED),
             __atomic_load_n(&copyChecks, __ATOMIC_RELAXED),
             __atomic_load_n(&copyStarted, __ATOMIC_RELAXED),
             __atomic_load_n(&copyDwords, __ATOMIC_ACQUIRE),
             __atomic_load_n(&copyMismatches, __ATOMIC_RELAXED),
             __atomic_load_n(&publishChecks, __ATOMIC_RELAXED),
             __atomic_load_n(&publishStarted, __ATOMIC_RELAXED),
             __atomic_load_n(&publishVerified, __ATOMIC_ACQUIRE),
             read(gcEntered), read(gcReturned), read(jumpEntered), read(jumpReturned),
             read(jumpRegisterWrites), __atomic_load_n(&jumpAddressClass, __ATOMIC_RELAXED),
             read(lastJumpRegisterWrite), read(rlcControlWrites), __atomic_load_n(&rlcPowerFlags, __ATOMIC_RELAXED),
             read(cgpgIssued), read(cgpgReplied), read(smuIssued[0]), read(smuReplied[0]),
             read(smuIssued[1]), read(smuReplied[1]), read(smuIssued[2]), read(smuReplied[2]),
             read(nativeSamples[0]), read(nativeSamples[1]), read(nativeSamples[2]), read(nativeSamples[3]),
             read(firstNativeState[0]), read(firstNativeState[1]), read(firstNativeState[2]), read(firstNativeState[3]),
             read(lastNativeState[0]), read(lastNativeState[1]), read(lastNativeState[2]), read(lastNativeState[3]),
             __atomic_load_n(&enableGate, __ATOMIC_RELAXED),
             __atomic_load_n(&rlcReadback, __ATOMIC_RELAXED), __atomic_load_n(&rlcAtEnable, __ATOMIC_RELAXED),
             read(rlcReadTick), read(rlcWriteTick),
             __atomic_load_n(&firstAllowChecks, __ATOMIC_ACQUIRE), read(firstAllowTick),
             __atomic_load_n(&wakeCheckResult, __ATOMIC_ACQUIRE), read(wakeCheckBudget),
             unsigned(gc93Pinned()), __atomic_load_n(&gc93Checks, __ATOMIC_ACQUIRE),
             doorbellSampled, __atomic_load_n(&mecDoorbellReadback[0], __ATOMIC_RELAXED),
             __atomic_load_n(&mecDoorbellReadback[1], __ATOMIC_RELAXED),
             __atomic_load_n(&mecDoorbellWrites[0], __ATOMIC_RELAXED),
             __atomic_load_n(&mecDoorbellWrites[1], __ATOMIC_RELAXED),
             __atomic_load_n(&postInitDifferences, __ATOMIC_ACQUIRE),
             __atomic_load_n(&firstImage, __ATOMIC_ACQUIRE), __atomic_load_n(&startupWrites, __ATOMIC_ACQUIRE),
             __atomic_load_n(&firstVerified, __ATOMIC_ACQUIRE), read(firstEpoch),
             __atomic_load_n(&gcSnapshot[0], __ATOMIC_ACQUIRE), __atomic_load_n(&gcSnapshot[1], __ATOMIC_ACQUIRE), __atomic_load_n(&gcSnapshot[2], __ATOMIC_ACQUIRE), __atomic_load_n(&gcSnapshot[3], __ATOMIC_ACQUIRE), __atomic_load_n(&gcSnapshot[4], __ATOMIC_ACQUIRE), __atomic_load_n(&gcSnapshot[5], __ATOMIC_ACQUIRE),
             __atomic_load_n(&wakeSources, __ATOMIC_ACQUIRE),
             __atomic_load_n(&wakeChecked, __ATOMIC_ACQUIRE),
             __atomic_load_n(&wakePassed, __ATOMIC_ACQUIRE),
             __atomic_load_n(&wakeRejected, __ATOMIC_ACQUIRE),
             __atomic_load_n(&observedStates[0], __ATOMIC_ACQUIRE),
             __atomic_load_n(&observedStates[1], __ATOMIC_ACQUIRE),
             __atomic_load_n(&observedStates[2], __ATOMIC_ACQUIRE),
             __atomic_load_n(&observedStates[3], __ATOMIC_ACQUIRE),
             __atomic_load_n(&observedStates[4], __ATOMIC_ACQUIRE),
             __atomic_load_n(&restoredFromOff, __ATOMIC_ACQUIRE),
             read(videoSubmissions), unsigned(__atomic_load_n(&videoSubmitRouted, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&videoContextTable, __ATOMIC_ACQUIRE)));
    return OSString::withCString(report);
}

#ifdef RENOIR_SHARED_MAP
extern "C" kern_return_t AllocStart(kmod_info_t *,void *);
#endif
extern "C" kern_return_t SurfaceRenoirGfxProbe_kern_start(kmod_info_t *, void *) {
#ifdef RENOIR_SHARED_MAP
    AllocStart(nullptr,nullptr);
#endif
    const auto access = lilu.requestAccess();
    __atomic_store_n(&accessStatus, static_cast<int>(access), __ATOMIC_RELAXED);
    if (access != LiluAPI::Error::NoError)
        return KERN_SUCCESS;

    bool debug = false;
    const auto allowed = lilu.shouldLoad("SurfaceRenoirGfxProbe", parseModuleVersion("1.0.27"), LiluAPI::AllowNormal,
                                         nullptr, 0, nullptr, 0, nullptr, 0,
                                         KernelVersion::Sequoia, KernelVersion::Sequoia, debug);
    __atomic_store_n(&eligibility, static_cast<int>(allowed), __ATOMIC_RELAXED);
    if (allowed == LiluAPI::Error::NoError)
        startTrace();
    lilu.releaseAccess();
    return KERN_SUCCESS;
}

extern "C" kern_return_t SurfaceRenoirGfxProbe_kern_stop(kmod_info_t *, void *) {
    // Registration may leave callbacks installed even when it returns an error.
    const auto state = __atomic_load_n(&registration, __ATOMIC_RELAXED);
    return state >= 0 ? KERN_FAILURE : KERN_SUCCESS;
}
