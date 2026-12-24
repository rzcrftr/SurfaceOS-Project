#include "battery_delay.h"
#include <cassert>
#include <cstdio>

int main() {
    const uint64_t boundaries[] = {0, 1ull << 31, 1ull << 32, 1ull << 63, UINT64_MAX};
    const uint32_t intervals[] = {100, 5000, 300000};
    for (uint64_t boundary : boundaries) {
        for (uint32_t interval : intervals) {
            const uint64_t start = boundary - 1;
            const BatteryDelay delay{start, interval};
            assert(delay.remaining(start) == interval);
            assert(delay.remaining(start + interval - 1) == 1);
            assert(delay.remaining(start + interval) == 0);
            assert(delay.remaining(start + interval + 1) == 0);
        }
    }
    assert(BatteryDelay{}.remaining(0) == 0);
    std::puts("PASS: battery polling deadlines across 32-bit and 64-bit rollover");
}
