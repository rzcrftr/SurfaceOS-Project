#pragma once
#include "GfxAdmission.hpp"

namespace RenoirAdmission {
// Serialized by schedulerWritebackLock, never held across a native method.
// Only a binding mutation owns an admission count. Keep the idle identity
// for overlap detection. DispatchOwnership separately accounts for work.
// This table cannot establish that direct doorbell wake is supported.
class QueueOwnership {
    struct Binding { const void *channel; unsigned changing; bool retired; unsigned long long epoch; };
    Binding slots[128]{};
    bool unknown = false;
    void invalidate() {
        if (!unknown) {
            unknown = true;
            // Ownership cannot be disproved for the rest of this boot.
            retainOutstanding(Unresolved);
        }
    }
public:
    void begin(const void *channel, unsigned long long epoch=0) {
        beginObserved(channel, epoch, [] { return true; });
    }

    // Inspect native fields only for a new slot. Existing callbacks may
    // be mutating them outside the lock. Reuse never renews provenance.
    template <typename Fresh>
    void beginObserved(const void *channel, unsigned long long epoch, Fresh fresh) {
        if (!channel) return invalidate();
        Binding *empty = nullptr;
        for (auto &slot : slots) {
            if (slot.channel == channel) {
                if (slot.retired) return;
                if (!slot.changing) retainOutstanding(Queue);
                // An idempotent prepare cannot renew a surviving mapping.
                if (slot.epoch!=epoch) slot.epoch=0;
                ++slot.changing;
                return;
            }
            if (!slot.channel && !empty) empty = &slot;
        }
        if (!empty) return invalidate();
        retainOutstanding(Queue);
        *empty = {channel, 1, false, fresh() ? epoch : 0};
    }

    // Called under the binding lock. Zero vetoes transition. An empty
    // table imposes no epoch constraint on the separate hardware proof.
    static constexpr unsigned long long Empty = ~0ULL;
    unsigned long long mappingEpoch() const {
        if (unknown) return 0;
        auto result=Empty;
        for (const auto &slot:slots) {
            if (!slot.channel) continue;
            if (slot.retired || slot.changing || !slot.epoch ||
                (result!=Empty && result!=slot.epoch)) return 0;
            result=slot.epoch;
        }
        return result;
    }

    // A channel may disappear without a final detach. An overlapping
    // mutation can no longer safely read the channel, even if the address
    // gets reused. In that exceptional case keep a permanent veto.
    void destroying(const void *channel) {
        if (!channel) return invalidate();
        for (auto &slot : slots) {
            if (slot.channel != channel) continue;
            if (slot.retired) return;
            if (slot.changing) {
                invalidate();
                slot = {channel, 0, true, 0};
                releaseOutstanding(Queue);
                return;
            }
            slot = {};
            return;
        }
    }

    template <typename Read>
    void finish(const void *channel, Read current) {
        if (!channel) return invalidate();
        for (auto &slot : slots) {
            if (slot.channel != channel) continue;
            if (slot.retired) return;
            if (!slot.changing) return invalidate();
            if (--slot.changing) return;
            if (!current()) slot = {};
            releaseOutstanding(Queue);
            return;
        }
        invalidate();
    }
};
}
