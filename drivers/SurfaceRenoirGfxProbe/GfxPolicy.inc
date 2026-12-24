// The startup route is opt-in and only publishes a confirmed disable.
// A later native enable must revoke the disabled fast path before dispatch.
// Neither a pending transaction nor an ambiguous response authorizes access.
bool startupPolicyUnconfirmed;
UInt32 cgpgTransitionCount;
// Owner addresses may survive a reset after a successful mailbox reply.
uint64_t cgpgReplyEpoch;
bool currentCgpgReply() {
    const auto epoch = __atomic_load_n(&cgpgReplyEpoch, __ATOMIC_ACQUIRE);
    return epoch && epoch == RenoirVm::hardwareResetEpoch.available();
}
// Startup may run before live mailbox serialization is available. Prevent
// overlapping sends from publishing an older acknowledgment over a newer one.
struct PolicyTransaction {
    static inline bool busy = false;
    const bool entered = !__atomic_exchange_n(&busy, true, __ATOMIC_ACQ_REL);
    ~PolicyTransaction() {
        if (entered) __atomic_store_n(&busy, false, __ATOMIC_RELEASE);
    }
};

// A disable -> enable -> disable sequence can restore the same pointers
// while a retirement status read is in flight. Discard that sample too.
template <typename Sample>
bool sampleDisabledOwner(void *smu, Sample sample) {
    const auto generation = __atomic_load_n(&cgpgTransitionCount, __ATOMIC_ACQUIRE);
    const auto valid = [smu] {
        return smu && !__atomic_load_n(&startupPolicyUnconfirmed, __ATOMIC_ACQUIRE) &&
            smu == __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE) &&
            smu == __atomic_load_n(&disabledCgpgSmuOwner, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&cgpgSmuOwner, __ATOMIC_ACQUIRE) && currentCgpgReply();
    };
    return valid() && sample() && valid() &&
        generation == __atomic_load_n(&cgpgTransitionCount, __ATOMIC_ACQUIRE);
}

bool gfxWakeRequired() {
    if (__atomic_load_n(&startupPolicyUnconfirmed, __ATOMIC_ACQUIRE))
        return true;
    auto *startup = __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE);
    return startup && (startup != __atomic_load_n(&disabledCgpgSmuOwner, __ATOMIC_ACQUIRE) ||
                       !currentCgpgReply());
}

bool confirmedWakeOwner(const void *smu) {
    return smu && !__atomic_load_n(&startupPolicyUnconfirmed, __ATOMIC_ACQUIRE) &&
        smu == __atomic_load_n(&cgpgSmuOwner, __ATOMIC_ACQUIRE) &&
        smu == __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE) && currentCgpgReply();
}

template <typename Send, typename Qualified>
UInt16 observeNativeCgpg(void *self, UInt32 parameter, bool startup, bool serialized, Send send, Qualified qualified) {
    const bool bound = self && self == __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE);
    if (!self || (!startup && !bound))
        return send();
    const PolicyTransaction transaction{};
    if (!transaction.entered ||
        (!startup && self != __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE)))
        return 0xff;
    // Bound live enables must not invalidate the disabled fast path
    // between its last readiness check and native dispatch. Use the same
    // failure reply as mailbox contention. Never claim an unsent enable.
    const auto epoch = RenoirVm::hardwareResetEpoch.available();
    const bool enabling = parameter == 1;
    const RenoirAdmission::Enable transition{enabling};
    // Keep the live readback, native send and owner publication inside
    // one engine-reset exclusion interval. Disable remains available.
    const RenoirVm::RlcAccess access{enabling && transition.ready() && serialized ? epoch : 0};
    if (enabling && (!access.held || !qualified() ||
                     epoch != RenoirVm::hardwareResetEpoch.available()))
        return 0xff;
    __atomic_store_n(&cgpgReplyEpoch, 0, __ATOMIC_RELEASE);
    if (startup)
        __atomic_store_n(&startupPolicyUnconfirmed, true, __ATOMIC_RELEASE);
    __atomic_store_n(&disabledCgpgSmuOwner, nullptr, __ATOMIC_RELEASE);
    __atomic_store_n(&cgpgSmuOwner, nullptr, __ATOMIC_RELEASE);
    __atomic_fetch_add(&cgpgTransitionCount, 1u, __ATOMIC_ACQ_REL);
    const auto reply = send();
    // A successful reply from a prior generation proves neither state.
    // Preserve the native response while withholding both fast paths.
    if (!epoch || epoch != RenoirVm::hardwareResetEpoch.available() ||
        reply != 1 || parameter > 1)
        return reply;
    if (!startup && (!serialized || self != __atomic_load_n(&startupSmuOwner, __ATOMIC_ACQUIRE)))
        return reply;
    if (startup)
        __atomic_store_n(&startupSmuOwner, self, __ATOMIC_RELEASE);
    if (parameter == 0) {
        __atomic_store_n(&cgpgSmuOwner, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&disabledCgpgSmuOwner, self, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&disabledCgpgSmuOwner, nullptr, __ATOMIC_RELEASE);
        __atomic_store_n(&cgpgSmuOwner, self, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&cgpgReplyEpoch, epoch, __ATOMIC_RELEASE);
    if (startup)
        __atomic_store_n(&startupPolicyUnconfirmed, false, __ATOMIC_RELEASE);
    return reply;
}
