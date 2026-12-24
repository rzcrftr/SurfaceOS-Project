void endBlitBatch(void *manager, UInt64 stamp) {
    if (!__atomic_load_n(&directAdmissionReady, __ATOMIC_ACQUIRE) || !ready()) {
        originalEndBlitBatch(manager, stamp);
        return;
    }

    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    auto *event = field<UInt8>(manager, 0x28) ? findEvent(field<void *>(manager, 0x10)) : nullptr;
    // Keep the outgoing reference on this stack. Native publication can
    // reopen the same manager, even with the same stamp, before returning.
    NativeWakeReference wake{};
    if (event) {
        event->retain();
        ++event->blitPublication;
        if (event->blitWakeManager == manager) {
            wake = event->blitWake;
            event->blitWake = {};
            event->blitWakeGeneration = 0;
            event->blitWakeManager = nullptr;
            event->blitWakeReleases += wake.hardware != nullptr;
        }
    }
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    originalEndBlitBatch(manager, stamp);
    if (event) {
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        const bool counted = event->endBlitBatch();
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        releaseWakeReference(wake);
        irq = IOSimpleLockLockDisableInterrupt(eventsLock);
        event->blitWakeReleases -= wake.hardware != nullptr;
        event->notifyCloseProgress();
        const bool unlinked = unlinkDetachedEvent(event);
        IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
        if (unlinked)
            event->release();
        event->release();
        if (counted)
            RenoirAdmission::releaseOutstanding();
    }
}
