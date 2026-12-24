#pragma once

namespace RenoirWake {

enum class State : unsigned {
    Off,
    Waking,
    Awake,
    Entering,
    Unavailable,
};

constexpr State decode(unsigned raw) {
    return raw == ~0u ? State::Unavailable : static_cast<State>((raw >> 1) & 3);
}

enum class Result : unsigned {
    Unchecked,
    Ready,
    RegisterUnavailable,
    DeadlineUnavailable,
    TimedOut,
};

// The caller owns the native GFXOFF inhibit for the duration of the wait
// and for any submission it admits. The deadline uses the owner's clock.
template <typename ReadState, typename DeadlineExpired>
Result waitUntilAwake(State state, ReadState readState, DeadlineExpired deadlineExpired) {
    for (;;) {
        if (state == State::Awake)
            return Result::Ready;
        if (state == State::Unavailable)
            return Result::RegisterUnavailable;
        bool expired = false;
        if (!deadlineExpired(expired))
            return Result::DeadlineUnavailable;
        if (expired)
            return Result::TimedOut;
        __builtin_ia32_pause();
        state = readState();
    }
}

} // namespace RenoirWake
