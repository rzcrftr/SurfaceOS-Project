// PowerPlay can invoke the graphics stack before publishing an inhibit
// or while dropping it. Neither interval authorizes a nested acquire.
struct PowerTransition {
    thread_t thread;
    PowerTransition *next = nullptr;
};
PowerTransition *powerTransitionHead;

template<class Run>
auto withPowerTransition(Run run) {
    if (!vmAckLock) return run();
    PowerTransition transition{current_thread()};
    const ScopedVmInvocation publication{powerTransitionHead, transition};
    return run();
}

bool inPowerTransition() {
    return vmAckLock && activeVmInvocation(powerTransitionHead);
}

struct SchedulerWakeInvocation {
    thread_t thread;
    const void *scheduler;
    RenoirDmaUnwire::NativeWakeReference owner; // Borrowed until the outer hold exits.
    UInt64 generation;
    SchedulerWakeInvocation *next = nullptr;
};

SchedulerWakeInvocation *schedulerWakeHead;
constexpr size_t SchedulerHardware = 0x18;
bool gfxWakeRequired();

enum class SchedulerAdmission { Run, Acquire, Defer };

bool schedulerOwnsWake(const RenoirDmaUnwire::NativeWakeReference &owner, void *hardware) {
    return hardware && owner.hardware == hardware && owner.smu && owner.powerPlayOwner &&
        confirmedWakeOwner(owner.smu) &&
        owner.powerPlayOwner == callbackOwner(owner.smu);
}

#include "ClientWake.inc"

// A synchronous blit, paging or engine copy can re-enter from a client
// submission or scheduler callback with native locks already held.
RenoirDmaUnwire::DirectParent directParentWake(void *hardware,
                                              RenoirDmaUnwire::NativeWakeReference &out) {
    using Result = RenoirDmaUnwire::DirectParent;
    if (ml_at_interrupt_context() || !vmAckLock || !hardware || inPowerTransition()) return Result::Denied;
    const auto *client = activeVmInvocation(clientWakeHead);
    const auto *scheduler = activeVmInvocation(schedulerWakeHead);
    if (!client && !scheduler) return Result::None;
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    if (!epoch) return Result::Denied;
    if (client) {
        // The outer client already checked awake state before taking the
        // accelerator mutex. Recheck identity without register I/O here.
        out = client->hold.ownerSnapshot();
        if (client->generation != epoch || !schedulerOwnsWake(out, hardware) ||
            schedulerField<void *>(client->accelerator, 0x1a38) != hardware) return Result::Denied;
    }
    if (scheduler) {
        if (scheduler->generation != epoch || !schedulerOwnsWake(scheduler->owner, hardware) ||
            schedulerField<void *>(scheduler->scheduler, SchedulerHardware) != hardware ||
            (client && (scheduler->owner.smu != out.smu ||
                        scheduler->owner.shares != out.shares || scheduler->owner.powerPlayOwner != out.powerPlayOwner))) return Result::Denied;
        out = scheduler->owner;
    }
    return epoch == RenoirVm::hardwareResetEpoch.available() ? Result::Held : Result::Denied;
}

// prepareQueue can also run inside a scheduler publication with no
// client frame. Never acquire PowerPlay under that scheduler lock.
bool mappedQueueReady(void *queue) {
    if (!queue) return false;
    if (!gfxWakeRequired()) return true;
    if (!vmAckLock || ml_at_interrupt_context() || inPowerTransition()) return false;
    auto *accelerator = schedulerField<void *>(queue, 0x128);
    auto *manager = schedulerField<void *>(queue, 0x120);
    if (!accelerator || !manager) return false;
    auto *hardware = schedulerField<void *>(manager, 0x10);
    const auto *client = activeVmInvocation(clientWakeHead);
    if (!hardware || (client && client->accelerator != accelerator) ||
        schedulerField<void *>(accelerator, 0x1a38) != hardware) return false;
    RenoirDmaUnwire::NativeWakeReference owner{};
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    return epoch && directParentWake(hardware, owner) == RenoirDmaUnwire::DirectParent::Held &&
        schedulerField<void *>(queue, 0x128) == accelerator &&
        schedulerField<void *>(queue, 0x120) == manager &&
        schedulerField<void *>(manager, 0x10) == hardware &&
        schedulerField<void *>(accelerator, 0x1a38) == hardware &&
        epoch == RenoirVm::hardwareResetEpoch.available();
}

SchedulerAdmission schedulerAdmission(void *scheduler, void *&hardware) {
    const auto *scope = vmAckLock ? activeVmInvocation(schedulerWakeHead) : nullptr;
    const auto *client = vmAckLock ? activeVmInvocation(clientWakeHead) : nullptr;
    if (!scope && !client && !gfxWakeRequired())
        return SchedulerAdmission::Run;
    // An interrupted thread is not a synchronous child. A replacement
    // scheduler must not enter PowerPlay under the previous scheduler's locks.
    if (!scheduler || ml_at_interrupt_context() || inPowerTransition() || (scope && scope->scheduler != scheduler))
        return SchedulerAdmission::Defer;
    hardware = schedulerField<void *>(scheduler, SchedulerHardware);
    if (!hardware)
        return SchedulerAdmission::Defer;
    // Revalidate the borrowed inhibit without sampling sleeping hardware.
    if (scope) {
        if (client) {
            RenoirDmaUnwire::NativeWakeReference parent{};
            return directParentWake(hardware, parent) == RenoirDmaUnwire::DirectParent::Held
                ? SchedulerAdmission::Run : SchedulerAdmission::Defer;
        }
        return schedulerOwnsWake(scope->owner, hardware) &&
            scope->generation == RenoirVm::hardwareResetEpoch.generation()
            ? SchedulerAdmission::Run : SchedulerAdmission::Defer;
    }
    // A client submission can call the scheduler under the accelerator
    // mutex. Borrow its live reference instead of entering PowerPlay again.
    if (client)
        return clientWakeValid(*client, client->accelerator, hardware)
            ? SchedulerAdmission::Run : SchedulerAdmission::Defer;
    if (!isNativeGfx9Hardware(hardware))
        return SchedulerAdmission::Run;
    return vmAckLock ? SchedulerAdmission::Acquire : SchedulerAdmission::Defer;
}

bool schedulerWakeReady(void *scheduler) {
    void *hardware = nullptr;
    return schedulerAdmission(scheduler, hardware) == SchedulerAdmission::Run;
}

template <typename Run>
bool withSchedulerWake(void *scheduler, Run run) {
    void *hardware = nullptr;
    const RenoirAdmission::Producer producer;
    if (!producer.ready())
        return false;
    const auto admission = schedulerAdmission(scheduler, hardware);
    if (admission == SchedulerAdmission::Run) {
        // Preserve scheduler identity when borrowing a client inhibit.
        // The client alone cannot distinguish two schedulers on one GPU.
        if (!hardware || !vmAckLock || activeVmInvocation(schedulerWakeHead))
            return run();
        const auto *client = activeVmInvocation(clientWakeHead);
        if (!client) return run();
        SchedulerWakeInvocation scope{current_thread(), scheduler, client->hold.ownerSnapshot(), client->generation};
        const ScopedVmInvocation invocation{schedulerWakeHead, scope};
        return schedulerWakeReady(scheduler) && run();
    }
    if (admission != SchedulerAdmission::Acquire)
        return false;
    const auto generation = RenoirVm::hardwareResetEpoch.generation();
    const RenoirDmaUnwire::ScopedWakeHold wake{hardware};
    if (!wake.ready() || schedulerField<void *>(scheduler, SchedulerHardware) != hardware)
        return false;
    const auto owner = wake.ownerSnapshot();
    if (!schedulerOwnsWake(owner, hardware))
        return false;
    // Replay owns a separate active epoch. Never carry a borrowed power
    // reference from before a reset into a replacement scheduler queue.
    if (generation != RenoirVm::hardwareResetEpoch.generation()) return false;
    SchedulerWakeInvocation scope{current_thread(), scheduler, owner, generation};
    const ScopedVmInvocation invocation{schedulerWakeHead, scope};
    return run();
}

void retryScheduler(void *scheduler) {
    if (!withSchedulerWake(scheduler, [scheduler] {
            // Consume only this scheduler's prior request. A callback may
            // defer again, so never clear the marker after native returns.
            void *expected = scheduler;
            __atomic_compare_exchange_n(&schedulerWakeDeferred, &expected, nullptr, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            originalSchedulerRetry(scheduler);
            return true;
        }))
        __atomic_store_n(&schedulerWakeDeferred, scheduler, __ATOMIC_RELEASE);
}

// Only for fallible GART and context admissions before native publication.
// Reuse an outer reference while native locks may be held. Do not reacquire
// through PowerPlay from a stale or mismatched parent.
template <typename Current, typename Run>
bool withMappingWake(void *hardware, Current current, Run run) {
    const auto generation = RenoirVm::hardwareResetEpoch.available();
    if (!generation || !vmAckLock || ml_at_interrupt_context() || inPowerTransition() || !hardware || !isNativeGfx9Hardware(hardware))
        return false;
    const auto publish = [&] {
        return current() && generation == RenoirVm::hardwareResetEpoch.available() && run();
    };
    if (activeVmInvocation(clientWakeHead) || activeVmInvocation(schedulerWakeHead)) {
        RenoirDmaUnwire::NativeWakeReference parent{};
        const auto *client = activeVmInvocation(clientWakeHead);
        if (client && !clientWakeValid(*client, client->accelerator, hardware)) return false;
        return current() && directParentWake(hardware, parent) == RenoirDmaUnwire::DirectParent::Held &&
            generation == RenoirVm::hardwareResetEpoch.available() && run();
    }
    RenoirDmaUnwire::ScopedWakeHold inhibit{hardware};
    return inhibit.ready() && schedulerOwnsWake(inhibit.ownerSnapshot(), hardware) && publish();
}
