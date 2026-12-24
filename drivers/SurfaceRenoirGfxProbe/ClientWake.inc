// The checked IOAccel external method has validated its arguments here.
// The native queue takes the accelerator mutex and busy reference *inside*
// submit_command_buffers. Never enter PowerPlay from prepareQueue itself.
struct ClientWakeInvocation {
    thread_t thread;
    void *accelerator;
    const RenoirDmaUnwire::ScopedWakeHold &hold;
    UInt64 generation;
    ClientWakeInvocation *next = nullptr;
};
ClientWakeInvocation *clientWakeHead;

bool clientWakeValid(const ClientWakeInvocation &scope, void *accelerator, void *hardware) {
    if (ml_at_interrupt_context() || inPowerTransition() || !scope.generation || scope.accelerator != accelerator || !hardware ||
        scope.generation != RenoirVm::hardwareResetEpoch.available() ||
        !schedulerOwnsWake(scope.hold.ownerSnapshot(), hardware) ||
        schedulerField<void *>(accelerator, 0x1a38) != hardware)
        return false;
    return scope.hold.ready() && schedulerOwnsWake(scope.hold.ownerSnapshot(), hardware) &&
        schedulerField<void *>(accelerator, 0x1a38) == hardware &&
        scope.generation == RenoirVm::hardwareResetEpoch.available();
}

template<class Run>
IOReturn withClientWake(void *accelerator, Run run) {
    const RenoirAdmission::Producer producer;
    if (!producer.ready()) return kIOReturnNotReady;
    if (!gfxWakeRequired()) {
        if (vmAckLock && (activeVmInvocation(clientWakeHead) || activeVmInvocation(schedulerWakeHead)))
            return kIOReturnNotReady;
        return run();
    }
    if (ml_at_interrupt_context() || inPowerTransition()) return kIOReturnNotReady;
    if (!vmAckLock || !accelerator) return kIOReturnNotReady;
    auto *hardware = schedulerField<void *>(accelerator, 0x1a38);
    if (!isNativeGfx9Hardware(hardware)) return kIOReturnNotReady;
    const auto *parent = activeVmInvocation(clientWakeHead);
    if (parent)
        return clientWakeValid(*parent, accelerator, hardware) ? run() : kIOReturnNotReady;
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    if (!epoch) return kIOReturnNotReady;
    const RenoirDmaUnwire::ScopedWakeHold hold{hardware, true};
    ClientWakeInvocation scope{current_thread(), accelerator, hold, epoch};
    if (!clientWakeValid(scope, accelerator, hardware)) return kIOReturnNotReady;
    const ScopedVmInvocation publication{clientWakeHead, scope};
    return run();
}
