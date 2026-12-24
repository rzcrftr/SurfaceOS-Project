#pragma once
#include "RenoirResetEpoch.hpp"

namespace RenoirRlc {
// The native boot reservation and reference copy are single-use. Later
// callbacks cannot certify them again merely by reading the same address.
class RestoreOwnership {
public:
    enum Stage : unsigned { Empty, Reserving, Reserved, Initializing, Published, Programming, Checking, Verified, Revoked };
private:
    unsigned stage = Empty;
    const void *owner = nullptr;
    uint64_t epoch = 0;

    bool advance(unsigned from, unsigned to) {
        return __atomic_compare_exchange_n(&stage, &from, to, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
public:
    void revoke() { __atomic_store_n(&stage, Revoked, __ATOMIC_RELEASE); }

    void reserve(const void *cail) {
        const auto generation = RenoirVm::hardwareResetEpoch.available();
        if (!cail || !generation || !advance(Empty, Reserving)) {
            revoke();
            return;
        }
        owner = cail;
        epoch = generation;
    }

    bool current(const void *cail, Stage expected) const {
        if (expected < Reserved || expected > Verified ||
            __atomic_load_n(&stage, __ATOMIC_ACQUIRE) != expected) return false;
        return cail && owner == cail && epoch == RenoirVm::hardwareResetEpoch.available() &&
            __atomic_load_n(&stage, __ATOMIC_ACQUIRE) == expected;
    }

    void reserved(bool valid) {
        if (!valid || !advance(Reserving, Reserved)) revoke();
    }

    bool begin(const void *cail) {
        if (current(cail, Reserved) && advance(Reserved, Initializing)) return true;
        revoke();
        return false;
    }

    void published(const void *cail, bool valid) {
        if (!valid || !current(cail, Initializing) || !advance(Initializing, Published)) revoke();
    }

    // Native RLC initialization continues after CP publication. No write
    // can overlap the first-Allow snapshot or revive a revoked reservation.
    bool exposed() const {
        const auto state=__atomic_load_n(&stage, __ATOMIC_ACQUIRE);
        return state>=Published && state<=Verified;
    }
    bool program(const void *cail) {
        return current(cail, Published) && advance(Published, Programming);
    }
    void programmed(const void *cail, bool valid) {
        if (!valid || !current(cail, Programming) || !advance(Programming, Published)) revoke();
    }
    bool check(const void *cail) {
        return current(cail, Published) && advance(Published, Checking);
    }
    void verify(const void *cail, bool valid) {
        if (!valid || !current(cail, Checking) || !advance(Checking, Verified)) revoke();
    }
};
}
