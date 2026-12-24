#pragma once

#include <stdint.h>

namespace RenoirVm {

// Native engine/channel resets can nest. Keep their depth and generation
// in one atomic value so a completion cannot sample a partially entered
// reset. A failed adapter reset keeps the epoch closed after its stack unwinds.
class ResetEpoch {
public:
    ResetEpoch() = default;
    ResetEpoch(const ResetEpoch &) = delete;
    ResetEpoch &operator=(const ResetEpoch &) = delete;

    uint64_t enter() {
        return __atomic_add_fetch(&state, GenerationStep + 1, __ATOMIC_ACQ_REL) >> GenerationShift;
    }

    // The fallible engine-reset route and RLC operations arbitrate in
    // the same word. Native channel bookkeeping can still invalidate the
    // generation. It must never wait on a PowerPlay or CAIL callback.
    uint64_t tryEnterEngine() {
        auto value = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        while (!(value & (Sealed | Exclusive | Rlc))) {
            const auto next = value + GenerationStep + 1;
            if (__atomic_compare_exchange_n(&state, &value, next, false,
                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return next >> GenerationShift;
        }
        return 0;
    }

    bool claimRlc(uint64_t generation) {
        if (!generation) return false;
        auto expected = generation << GenerationShift;
        return __atomic_compare_exchange_n(&state, &expected, expected | Rlc, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }

    void releaseRlc() { __atomic_fetch_and(&state, ~Rlc, __ATOMIC_RELEASE); }

    uint64_t tryEnterExclusive() {
        auto value = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        if (value & (DepthMask | Rlc))
            return 0;
        const auto entered = (value + GenerationStep + 1) | Exclusive;
        return __atomic_compare_exchange_n(&state, &value, entered, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)
            ? entered >> GenerationShift : 0;
    }

    uint64_t tryEnterReplayCompletion(uint64_t generation) {
        if (!generation)
            return 0;
        auto value = (generation << GenerationShift) | Sealed;
        return __atomic_compare_exchange_n(&state, &value, value | Exclusive | 1, false,
                                           __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? generation : 0;
    }

    void leave() { __atomic_fetch_sub(&state, 1, __ATOMIC_RELEASE); }

    void leaveExclusive() { __atomic_fetch_sub(&state, Exclusive + 1, __ATOMIC_RELEASE); }

    void seal() { __atomic_fetch_or(&state, Sealed, __ATOMIC_RELEASE); }

    bool sealed() const { return __atomic_load_n(&state, __ATOMIC_ACQUIRE) & Sealed; }

    bool blocksRecoveryPublication() const {
        return __atomic_load_n(&state, __ATOMIC_ACQUIRE) & (Sealed | Exclusive);
    }

    bool reconcile(uint64_t generation) {
        auto value = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        if ((value >> GenerationShift) != generation || !(value & DepthMask))
            return false;
        return __atomic_compare_exchange_n(&state, &value, value & ~Sealed, false,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }

    uint64_t available() const {
        const auto value = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        return (value & (Sealed | DepthMask)) ? 0 : value >> GenerationShift;
    }

    uint64_t generation() const { return __atomic_load_n(&state, __ATOMIC_ACQUIRE) >> GenerationShift; }
    uint64_t activeGeneration() const {
        const auto value = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
        return value & DepthMask ? value >> GenerationShift : 0;
    }
    unsigned active() const { return static_cast<unsigned>(__atomic_load_n(&state, __ATOMIC_ACQUIRE) & DepthMask); }

private:
    // The low bits contain native reset depth and publication state.
    static constexpr unsigned GenerationShift = 17;
    static constexpr uint64_t GenerationStep = uint64_t{1} << GenerationShift;
    static constexpr uint64_t Sealed = GenerationStep >> 1;
    static constexpr uint64_t Exclusive = Sealed >> 1;
    static constexpr uint64_t Rlc = Exclusive >> 1;
    static constexpr uint64_t DepthMask = Rlc - 1;
    uint64_t state = GenerationStep;
};

inline ResetEpoch hardwareResetEpoch;

class RlcAccess {
public:
    explicit RlcAccess(uint64_t generation) : held(hardwareResetEpoch.claimRlc(generation)) {}
    ~RlcAccess() { if (held) hardwareResetEpoch.releaseRlc(); }
    RlcAccess(const RlcAccess &) = delete;
    RlcAccess &operator=(const RlcAccess &) = delete;
    const bool held;
};

class ScopedReset {
public:
    enum class Entry { Native, Engine, Exclusive, ReplayCompletion };
    explicit ScopedReset(Entry entry = Entry::Native, uint64_t replayGeneration = 0)
        : generation(entry == Entry::ReplayCompletion ? hardwareResetEpoch.tryEnterReplayCompletion(replayGeneration) :
                     entry == Entry::Engine ? hardwareResetEpoch.tryEnterEngine() :
                     entry == Entry::Exclusive ? hardwareResetEpoch.tryEnterExclusive() : hardwareResetEpoch.enter()),
          exclusive(entry == Entry::Exclusive || entry == Entry::ReplayCompletion) {}
    ~ScopedReset() {
        if (!generation)
            return;
        if (exclusive)
            hardwareResetEpoch.leaveExclusive();
        else
            hardwareResetEpoch.leave();
    }
    ScopedReset(const ScopedReset &) = delete;
    ScopedReset &operator=(const ScopedReset &) = delete;

    bool ownsExclusiveEpoch() const {
        return exclusive && generation && hardwareResetEpoch.activeGeneration() == generation &&
            hardwareResetEpoch.active() == 1;
    }

    const uint64_t generation;

private:
    const bool exclusive;
};

} // namespace RenoirVm
