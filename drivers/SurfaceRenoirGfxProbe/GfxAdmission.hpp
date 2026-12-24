#pragma once

// One shared word for the probe's single Renoir adapter. No wait under
// scheduler, mapping, or PowerPlay locks. The high bit reserves an enable
// transaction. Lower bits count scopes, including nested callbacks.
namespace RenoirAdmission {
extern unsigned state;
// Diagnostic subdivisions only. The admission word remains authoritative.
enum Owner { Resource, Dispatch, Queue, Unresolved, Retirement, MappedDoorbell, Hiq, OwnerCount };
inline unsigned outstanding[OwnerCount]{};
constexpr unsigned enabling = 1u << 31;

// A native list entry outlives the submitting thread. The caller serializes
// its insertion/removal under eventsLock. Account before publishing and
// release only after the native owner and backing have been dropped.
// This count excludes future enables. It never authorizes GPU access.
inline void retainOutstanding(Owner owner=Resource) {
    __atomic_fetch_add(&outstanding[owner],1u,__ATOMIC_RELAXED);
    __atomic_fetch_add(&state, 1u, __ATOMIC_ACQ_REL);
}
inline void releaseOutstanding(Owner owner=Resource) {
    __atomic_fetch_sub(&outstanding[owner],1u,__ATOMIC_RELAXED);
    __atomic_fetch_sub(&state, 1u, __ATOMIC_RELEASE);
}

class Producer {
    const bool admitted;
public:
    Producer() : admitted((__atomic_fetch_add(&state, 1u, __ATOMIC_ACQ_REL) & enabling) == 0) {}
    ~Producer() { __atomic_fetch_sub(&state, 1u, __ATOMIC_RELEASE); }
    Producer(const Producer &) = delete;
    Producer &operator=(const Producer &) = delete;
    bool ready() const { return admitted; }
};

class Enable {
    bool held = false;
public:
    explicit Enable(bool requested) {
        if (requested) {
            unsigned expected = 0;
            held = __atomic_compare_exchange_n(&state, &expected, enabling, false,
                                               __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        }
    }
    ~Enable() {
        // A refused producer can still be unwinding. Keep its count.
        if (held) __atomic_fetch_and(&state, ~enabling, __ATOMIC_RELEASE);
    }
    Enable(const Enable &) = delete;
    Enable &operator=(const Enable &) = delete;
    bool ready() const { return held; }
};
}
