// Called with eventsLock held. Do not call PowerPlay under this lock.
static bool batchAdmissible(const RetirementEvent *event, void *manager,
                            void *accelerator, void *hardware, UInt64 stamp) {
    return event && !event->stopping && !event->hasVmidRetirements() &&
        !RenoirVm::hardwareResetEpoch.blocksRecoveryPublication() &&
        field<void *>(manager, 0x10) == accelerator && hardware &&
        field<void *>(accelerator, 0x1a38) == hardware &&
        field<UInt8>(manager, 0x28) && field<UInt64>(manager, 0x20) == stamp;
}

bool holdBlitBatchWake(void *manager, void *accelerator, UInt64 stamp, const ScopedWakeHold *producer) {
    const auto generation = RenoirVm::hardwareResetEpoch.available();
    if (!generation || !producer || ml_at_interrupt_context()) return false;
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = findEvent(accelerator);
    auto *hardware = field<void *>(accelerator, 0x1a38);
    if (!batchAdmissible(event, manager, accelerator, hardware, stamp)) {
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        return false;
    }
    const auto publication = event->blitPublication;
    const bool reuse = event->blitWake.hardware && event->blitWakeStamp == stamp;
    // Keep this event alive across the unlocked readiness check. A newly
    // registered event can have the same accelerator and publication count.
    event->retain();
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    NativeWakeReference share{};
    if (!reuse) share = producer->retainBatchReference(hardware);
    const bool checked = reuse ? producer->ready() : share.hardware == hardware;
    const auto parent = producer->ownerSnapshot();
    irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    bool heldByBatch = false;
    if (checked && parent.hardware == hardware && findEvent(accelerator) == event &&
        batchAdmissible(event, manager, accelerator, hardware, stamp) &&
        publication == event->blitPublication &&
        generation == RenoirVm::hardwareResetEpoch.available()) {
        if (!event->blitWake.hardware && share.hardware) {
            event->blitWake = share;
            share = {};
            event->blitWakeGeneration = generation;
            event->blitWakeManager = manager;
        }
        heldByBatch = event->blitWakeGeneration == generation &&
            event->blitWake.hardware == hardware && event->blitWakeManager == manager &&
            event->blitWake.smu == parent.smu &&
            event->blitWake.powerPlayOwner == parent.powerPlayOwner &&
            (!reuse || event->blitWakeStamp == stamp);
        if (heldByBatch) event->blitWakeStamp = stamp;
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    releaseWakeReference(share);
    event->release();
    return heldByBatch;
}

bool getBlitBuffer(void *manager, void *info, UInt32 engine, const void *options) {
    const RenoirAdmission::Producer claim;
    if (!claim.ready())
        return false;
    const bool wakeRequired = nativeWakeRequired();
    if (__atomic_load_n(&directAdmissionReady, __ATOMIC_ACQUIRE) && ready()) {
        const auto thread = current_thread();
        auto *accelerator = field<void *>(manager, 0x10);
        const auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const auto *event = findEvent(accelerator);
        const bool inBatch = field<UInt8>(manager, 0x28);
        const auto stamp = field<UInt64>(manager, 0x20);
        bool blocked = RenoirVm::hardwareResetEpoch.blocksRecoveryPublication() ||
            (event && (event->stopping || event->hasVmidRetirements()));
        UInt64 generation = 0;
        bool producerHeld = false;
        const ScopedWakeHold *hold = nullptr;
        for (auto *producer = directProducers; producer; producer = producer->next) {
            if (producer->thread == thread && producer->manager == manager) {
                blocked = blocked || producer->blocked || producer->accelerator != accelerator;
                generation = producer->wakeGeneration;
                hold = producer->hold;
                producerHeld = generation && !blocked && accelerator && producer->heldHardware &&
                    producer->heldHardware == field<void *>(accelerator, 0x1a38);
                break;
            }
        }
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        // Native reports buffer-claim failure before encoding. A batch can
        // publish later than its last producer, so it owns a separate hold.
        if (blocked || wakeRequired != nativeWakeRequired() || (wakeRequired && (!accelerator || !producerHeld || !hold || ml_at_interrupt_context() ||
            generation != RenoirVm::hardwareResetEpoch.available() ||
            (inBatch ? !holdBlitBatchWake(manager, accelerator, stamp, hold) : !hold->ready()) ||
            generation != RenoirVm::hardwareResetEpoch.available())))
            return false;
    } else if (wakeRequired) {
        return false;
    }
    return originalGetBlitBuffer(manager, info, engine, options);
}
