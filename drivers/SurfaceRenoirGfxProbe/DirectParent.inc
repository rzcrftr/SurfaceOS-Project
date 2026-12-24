// Called only on a sleepable synchronous entry after the controller has
// excluded interrupts and PowerPlay callbacks. Only this thread can remove
// the selected stack frame. Never sample the hardware under eventsLock.
static DirectParent retainDirectParent(void *hardware, NativeWakeReference &result) {
    using namespace Detail;
    if (!__atomic_load_n(&directAdmissionReady, __ATOMIC_ACQUIRE) || !ready())
        return DirectParent::None;
    const auto generation = RenoirVm::hardwareResetEpoch.available();
    const auto thread = current_thread();
    auto irq = IOSimpleLockLockDisableInterrupt(eventsLock);
    const auto *entry = directProducers;
    while (entry && entry->thread != thread) entry = entry->next;
    const auto *hold = entry && !entry->blocked && entry->heldHardware == hardware &&
        generation && entry->wakeGeneration == generation ? entry->hold : nullptr;
    IOSimpleLockUnlockEnableInterrupt(eventsLock, irq);
    if (!entry) return DirectParent::None;
    if (!hold) return DirectParent::Denied;
    auto share = hold->retainBatchReference(hardware);
    if (!share.hardware) return DirectParent::Denied;
    if (generation != RenoirVm::hardwareResetEpoch.available()) {
        releaseWakeReference(share);
        return DirectParent::Denied;
    }
    result = share;
    return DirectParent::Held;
}
