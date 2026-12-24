#pragma once

#include <stdint.h>

namespace RenoirVm {

// Keep exact observations through gaps in a bounded serial-number window.
struct FifoHistory {
    static constexpr uint32_t Capacity = 4096;
    uint64_t observed[Capacity / 64]{};
    uint32_t newest = 0;
    bool ready = false;

    bool contains(uint32_t stamp) const {
        return ready && newest - stamp < Capacity && (observed[word(stamp)] & bit(stamp));
    }

    void record(uint32_t stamp) {
        if (!ready) {
            ready = true;
            newest = stamp;
        }
        const auto advance = static_cast<int32_t>(stamp - newest);
        if (advance > 0) {
            if (static_cast<uint32_t>(advance) >= Capacity) {
                for (auto &value : observed)
                    value = 0;
            } else {
                while (newest != stamp) {
                    ++newest;
                    observed[word(newest)] &= ~bit(newest);
                }
            }
            newest = stamp;
        }
        if (newest - stamp < Capacity)
            observed[word(stamp)] |= bit(stamp);
    }

private:
    static uint32_t word(uint32_t stamp) { return (stamp & (Capacity - 1)) / 64; }
    static uint64_t bit(uint32_t stamp) { return uint64_t{1} << (stamp % 64); }
};

} // namespace RenoirVm
