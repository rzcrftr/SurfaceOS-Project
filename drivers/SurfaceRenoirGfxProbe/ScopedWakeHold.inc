// Synchronous borrows never decrement a reference. An admitted batch
// increments the owning counter while its producer is still on this thread.
// Only the last holder calls PowerPlay, always outside eventsLock.
static unsigned wakeShares[128];
static void dropWakeShare(const WakeControl *control, const NativeWakeReference &reference) {
    if (reference.shares && __atomic_fetch_sub(reference.shares, 1u, __ATOMIC_ACQ_REL) != 1) return;
    control->release(reference);
}

void releaseWakeReference(const NativeWakeReference &reference) {
    if (reference.hardware)
        dropWakeShare(__atomic_load_n(&Detail::wakeControl, __ATOMIC_ACQUIRE), reference);
}

ScopedWakeHold::ScopedWakeHold(void *hardware, bool synchronousDirect)
    : control(__atomic_load_n(&Detail::wakeControl, __ATOMIC_ACQUIRE)),
      needsReference(producer.ready() && control && control->required()),
      acquired(false) {
    if (!needsReference || !hardware) return;
    // A reset can replace a queue while native Disallow or wake readback
    // runs. Bind every inhibit before entering PowerPlay. A failed acquire
    // may still own a reference, which the destructor must balance.
    holdGeneration = RenoirVm::hardwareResetEpoch.available();
    if (!holdGeneration) return;
    if (synchronousDirect) {
        NativeWakeReference parent{};
        const auto result = control->directParent(hardware, parent);
        if (result == DirectParent::Denied) return;
        if (result == DirectParent::Held) {
            reference = parent;
            borrowed = true;
            acquired = parent.hardware == hardware;
            return;
        }
        // Direct copy/page-in can nest without a client or scheduler frame.
        // The retained count is independent and drops on this scope's exit.
        const auto direct = retainDirectParent(hardware, reference);
        if (direct != DirectParent::None) {
            acquired = direct == DirectParent::Held;
            return;
        }
    }
    acquired = control->acquire(hardware, reference);
    if (acquired && reference.hardware) {
        // Reserve a counter for the lifetime of the inhibit. Exhaustion
        // leaves ordinary acquisition intact but denies asynchronous reuse.
        for (auto &slot : wakeShares) {
            unsigned empty = 0;
            if (__atomic_compare_exchange_n(&slot, &empty, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                reference.shares = &slot;
                break;
            }
        }
    }
}

ScopedWakeHold::~ScopedWakeHold() {
    // A failed transition may still have incremented the inhibit count.
    if (!borrowed && reference.hardware)
        dropWakeShare(control, reference);
}

bool ScopedWakeHold::ready() const {
    // A disabled snapshot cannot authorize work after policy publication.
    if (!producer.ready() || control != __atomic_load_n(&Detail::wakeControl, __ATOMIC_ACQUIRE))
        return false;
    if (!needsReference)
        return !control || !control->required();
    if (!acquired || !reference.hardware) return false;
    if (!holdGeneration || holdGeneration != RenoirVm::hardwareResetEpoch.available()) return false;
    if (!borrowed) return control->ready(reference) &&
        holdGeneration == RenoirVm::hardwareResetEpoch.available();
    NativeWakeReference parent{};
    return control->required() &&
        control->directParent(reference.hardware, parent) == DirectParent::Held &&
        parent.hardware == reference.hardware && parent.smu == reference.smu &&
        parent.powerPlayOwner == reference.powerPlayOwner && parent.shares == reference.shares &&
        holdGeneration == RenoirVm::hardwareResetEpoch.available();
}

NativeWakeReference ScopedWakeHold::retainBatchReference(void *hardware) const {
    if (!hardware || reference.hardware != hardware || !reference.shares || !ready()) return {};
    // The synchronous parent's count cannot reach zero during this call.
    auto count = __atomic_load_n(reference.shares, __ATOMIC_ACQUIRE);
    while (count && count != ~0u) {
        if (__atomic_compare_exchange_n(reference.shares, &count, count + 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (holdGeneration == RenoirVm::hardwareResetEpoch.available())
                return reference;
            dropWakeShare(control, reference);
            return {};
        }
    }
    return {};
}

NativeWakeReference ScopedWakeHold::takeReference() {
    // Borrowed holds can never outlive the native parent or be released
    // by a nested producer. A batch must retain its own counted share.
    const auto taken = borrowed ? NativeWakeReference{} : reference;
    reference = {};
    acquired = false;
    return taken;
}

RenoirWake::Result ScopedWakeHold::retirementReadiness() const {
    if (needsReference)
        return ready() ? RenoirWake::Result::Ready : RenoirWake::Result::Unchecked;
    if (!control || !ready())
        return RenoirWake::Result::Unchecked;
    const auto result = control->disabledReady();
    return ready() ? result : RenoirWake::Result::Unchecked;
}
