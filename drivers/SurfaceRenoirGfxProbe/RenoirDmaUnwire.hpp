#pragma once
#include "GfxAdmission.hpp"
#include "DispatchOwnership.hpp"

#include <Headers/kern_api.hpp>

#include "RenoirSdma.hpp"
#include "RenoirVmResources.hpp"
#include "RenoirResetEpoch.hpp"

class OSString;
class SurfaceRenoirRetirementEvent;

namespace RenoirDmaUnwire {

// The accelerator owner must close backing and mapping admission before
// accepting this handoff, and keep the backing and its map list alive. The
// DMA command stays attached to IOAccelSysMemory throughout the handoff.
struct Pending {
    void *memory;
    void *accelerator;
    void *dmaCommand;
    bool finishing = false;
    bool finished = false;
};

enum class Handoff { Native, RetirePtes, InProgress };

// Allocate these records before permitting native teardown. Start every
// mapping transaction before its first PTE mutation, under the accelerator
// mutex. Hardware evidence and reset reconciliation use the original ticket.
struct MappingRetirement {
    ~MappingRetirement();
    RenoirVm::NativeResources resources;
    RenoirVm::Ticket ticket{};
    RenoirVm::Path path = RenoirVm::Path::Gart;
    RenoirVm::Invalidation<MappingRetirement> invalidation{*this};
    RenoirSdma::PendingInvalidate sdmaInvalidate;
    enum SdmaProof : unsigned { ProofPending, ProofDisturbed, ProofConfirmed };
    unsigned sdmaProof = ProofPending;
    bool sdmaDispatchSelected = false;
    bool gartDispatched = false;
    bool settled = false;
    const void *nativeMapping = nullptr;
    struct {
        const void *vmm = nullptr;
        const void *context = nullptr;
        UInt32 masks[2]{};
    } vmidLease;
    struct {
        void *task = nullptr;
        UInt32 zone = 0;
        RenoirVm::GpuVaRange unmapRange{};
    } sdmaAddress;
    RenoirVm::ContextReservation reservation{};

    bool reserveBlocks(size_t count);
    bool hold(RenoirVm::Operation operation) const;
    bool settle(RenoirVm::Operation operation, RenoirVm::Outcome outcome);

private:
    RenoirVm::DeferredBlock *blockStorage = nullptr;
    size_t blockStorageBytes = 0;
};

class SdmaReleaseScope {
public:
    SdmaReleaseScope(const void *accelerator, const void *mapping, void *context);
    ~SdmaReleaseScope();
    SdmaReleaseScope(const SdmaReleaseScope &) = delete;
    SdmaReleaseScope &operator=(const SdmaReleaseScope &) = delete;

    struct Call {
        thread_t thread = nullptr;
        void *context = nullptr;
        void *vmm = nullptr;
        MappingRetirement *mapping = nullptr;
        Call *next = nullptr;
    };

private:
    Call call;
};

struct BackingRetirement {
    Pending pending{};
    MappingRetirement *mappings = nullptr;
    size_t count = 0;
    void *standaloneMapping = nullptr;
    // Frees all preallocated storage after the workloop removes this record.
    void (*releaseStorage)(BackingRetirement *) = nullptr;

private:
    friend class ::SurfaceRenoirRetirementEvent;
    BackingRetirement *next = nullptr;
    thread_t walkingThread = nullptr;
    bool protectsClientVmid = false;
    bool wakePending = false;
    enum class Phase { Idle, Armed, WalkingPtes, AwaitingEvidence, Settling } phase = Phase::Idle;
};

namespace Detail {
void restart(void *eventMachine);
}
class LockedWorkloop {
public:
    LockedWorkloop(const LockedWorkloop &) = delete;
    LockedWorkloop &operator=(const LockedWorkloop &) = delete;
    void *accelerator() const { return nativeAccelerator; }

private:
    friend void Detail::restart(void *);
    friend class ::SurfaceRenoirRetirementEvent;
    explicit LockedWorkloop(void *accelerator) : nativeAccelerator(accelerator) {}
    void *nativeAccelerator;
};

struct Owner {
    Handoff (*begin)(Pending);
    void (*endPteRelease)(Pending);
    // Entered with the accelerator lock and busy reference held. The owner
    // still needs physical quiescence and translation evidence to settle.
    void (*beforeNativeRestart)(const LockedWorkloop &);
    void (*settleReady)(const LockedWorkloop &);
    // The caller holds the accelerator mutex. Certify the invalidate-engine
    // lease before admission and keep it until completion or reconciliation.
    bool (*ownsSdmaInvalidate)(const void *accelerator, const void *vmm, RenoirVm::Ticket) = nullptr;
};

// Called by the native owner once its admission, notification and
// reconciliation paths are ready. The owner outlives the routes.
bool bind(const Owner &owner);
// A native reference and its owners, captured by the PowerPlay inhibit
// route. Its scope is a sleepable native operation, never a spinlocked path.
struct NativeWakeReference {
    void *hardware = nullptr;
    void *smu = nullptr;
    void *powerPlayOwner = nullptr;
    unsigned *shares = nullptr;
};
enum class DirectParent { None, Denied, Held };
struct WakeControl {
    bool (*required)();
    bool (*acquire)(void *hardware, NativeWakeReference &);
    bool (*ready)(const NativeWakeReference &);
    void (*release)(const NativeWakeReference &);
    RenoirWake::Result (*disabledReady)();
    DirectParent (*directParent)(void *, NativeWakeReference &);
};
void setWakeControl(const WakeControl &control);
bool nativeWakeRequired();
void releaseWakeReference(const NativeWakeReference &reference);
class ScopedWakeHold {
public:
    explicit ScopedWakeHold(void *hardware, bool synchronousDirect = false);
    ~ScopedWakeHold();
    ScopedWakeHold(const ScopedWakeHold &) = delete;
    ScopedWakeHold &operator=(const ScopedWakeHold &) = delete;
    bool ready() const;
    const void *heldHardware() const { return acquired ? reference.hardware : nullptr; }
    NativeWakeReference ownerSnapshot() const { return acquired ? reference : NativeWakeReference{}; }
    NativeWakeReference takeReference();
    NativeWakeReference retainBatchReference(void *hardware) const;
    RenoirWake::Result retirementReadiness() const;

private:
    RenoirAdmission::Producer producer;
    const WakeControl *control;
    NativeWakeReference reference{};
    bool needsReference;
    bool acquired;
    bool borrowed = false;
    unsigned long long holdGeneration = 0;
};
using ReadSdmaRegisters = bool (*)(const LockedWorkloop &, const void *vmm, const void *channel, RenoirVm::Ticket,
                                  UInt32 hub, const RenoirSdma::HubRequest &, RenoirSdma::OrderedAck &);
void setSdmaRegisterReader(ReadSdmaRegisters read);
using CheckSdmaIdle = bool (*)(const void *accelerator, const ScopedWakeHold &wake);
void setSdmaIdleCheck(CheckSdmaIdle check);
// Runs on the verified native error workloop with the accelerator locked.
// Keep native replay closed through failed or interrupted recovery.
struct NativeChannelReset {
    void *owner;
    bool (*complete)(void *owner);
};
enum class NativeResetResult { Rejected, Failed, Reconciled };
using RecoverRetirements = NativeResetResult (*)(const LockedWorkloop &, const RenoirVm::ScopedReset &, NativeChannelReset);
using RecoveryBindingsReady = bool (*)();
using CanEnterRecovery = bool (*)(const void *accelerator);
void setRetirementRecovery(RecoverRetirements recover, RecoveryBindingsReady ready, CanEnterRecovery canEnter);
bool retirementRecoveryReady();
const char *retirementRecoveryBlocker();
struct UserQueueMapping {
    const void *object;
    RenoirVm::GpuVaRange range;
    bool operator==(const UserQueueMapping &other) const { return object == other.object && range == other.range; }
};
struct UserQueueResources {
    UserQueueMapping ring, writeback, shared;
};
using VisitUserQueue = bool (*)(void *owner, const void *queue, const void *context,
                                 const UserQueueResources &resources, UInt64 writePosition);
using CaptureReplayUserQueues = bool (*)(const void *accelerator, void *owner, VisitUserQueue visit);
void setReplayUserQueueCapture(CaptureReplayUserQueues capture);
enum class ComputeQueueState { Invalid, Detached, AwaitingRunlist, Resident };
using InspectComputeQueue = ComputeQueueState (*)(const void *accelerator, const void *queue, const void *context);
void setComputeQueueInspection(InspectComputeQueue inspect);
bool matchReplayUserQueue(const void *accelerator, const void *queue, const void *context,
                          const UserQueueResources &resources, UInt64 writePosition);
const char *userQueueMappingBlocker(const void *accelerator, const void *hardware, const void *context,
                                    const UserQueueResources &resources);
const RenoirVm::ScopedReset *nativeReplayRecovery(const void *accelerator);
NativeResetResult recoverAtNativeReset(const void *accelerator, const RenoirVm::ScopedReset &reset, NativeChannelReset channels);
bool publishNativeReplay(const void *accelerator, const RenoirVm::ScopedReset &reset);
void beginReplayEnqueue(const void *hardware, UInt64 queue, const void *info);
void endReplayEnqueue(const void *hardware, bool accepted);
bool allowReplayDispatch(const void *channel, const void *info);
enum class ReplayHardwareSubmit { Native, Owned, Rejected };
ReplayHardwareSubmit beginReplayHardwareSubmit(const void *channel, const void *info, bool direct);
void endReplayHardwareSubmit(const void *channel, const void *info, UInt32 result);
void notifyReplayHardwareProgress(const void *channel);
using CheckReplayIdle = bool (*)(const void *hardware);
void bindReplayCompletion(CheckReplayIdle check, mach_vm_address_t ringHead);
void setReplayBuffersEntry(mach_vm_address_t entry);
void noteNativeReplayRejection(const void *accelerator, const char *reason);
void setTrialReplayEntry(mach_vm_address_t entry);
IOReturn armRecoveryTrial();
struct DescriptorChecks {
    UInt64 failed;
    UInt64 skipped;
    UInt32 unassignedVmids;
};
struct RecoveryTrialReport {
    unsigned phase;
    UInt32 submitted;
    UInt32 retiredMappings;
    const char *blocker;
    bool ownerAvailable;
    const char *attachStatus;
    DescriptorChecks descriptors[3];
};
RecoveryTrialReport recoveryTrialReport();
OSString *fifoTraceSnapshot();
using SchedulerCompletion = RenoirAdmission::CompletionIdentity;
UInt64 schedulerObservationLifetime();
void invalidateSchedulerObservations();
void observeSchedulerCompletions(const SchedulerCompletion *records, size_t count, UInt32 hardwareStamp,
                                 UInt64 generation, UInt64 lifetime, RenoirAdmission::BindingWitness source);
void setSdmaPacketRoutesReady();
void setGartReleaseTarget(mach_vm_address_t target);
using VerifyRecoveredGart = bool (*)(const void *accelerator, const void *mapping, RenoirVm::GpuVaRange);
void setRecoveredGartVerifier(VerifyRecoveredGart verify);
bool finish(Pending &pending, const LockedWorkloop &workloop);
// The caller owns the native accelerator mutex and has closed admission for
// this backing and all its mappings. The record takes a backing reference
// and remains owned until native unwire completes or recovery discharges it.
bool arm(BackingRetirement &retirement, const LockedWorkloop &workloop);
// Called while the physical engines remain stopped. Each certificate names
// an original ticket and the hubs and consumers actually reconciled for it.
// Shutdown closes admission even if one or more certificates are missing.
bool reconcile(const LockedWorkloop &workloop, const RenoirVm::ReconciledReset *proofs, size_t count,
               uint64_t generation, bool shutdown);
bool reconcileMode2Retirements(const LockedWorkloop &workloop, uint64_t generation);
bool blocksBacking(const void *backing);
bool blocksContextMap(const void *context, const void *backing, UInt64 address, UInt64 size);
bool blocksMapping(const void *mapping);
bool hasPendingRetirements(const void *accelerator);
RenoirVm::Ticket beginGartRelease(const void *accelerator, const void *mapping, uint64_t epoch);
void endGartRelease(const void *accelerator, const void *mapping, RenoirVm::Ticket ticket,
                    RenoirVm::GpuVaRange flushed, bool acknowledged);
void beginSdmaPacket(const void *channel, const void *range, bool retirementPacket);
void recordSdmaEmission(const void *channel, const UInt32 *packet, const void *range,
                        const UInt32 *masks, UInt32 dwords);
bool requestSettlement(const void *accelerator);
bool ready();
bool route(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size);
bool gateResourcesReady();
bool clientWakeBindingsReady();
bool matchesClientQueue(void *queue);
void *clientAccelerator(void *queue);
bool routeClientAdmission(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size);
bool routeGartAddress(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size);
bool routeDirectAdmission(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size);
bool routeSdmaResources(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size);

} // namespace RenoirDmaUnwire
