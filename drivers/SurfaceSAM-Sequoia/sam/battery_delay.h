#ifndef SURFACE_BATTERY_DELAY_H
#define SURFACE_BATTERY_DELAY_H

#include <stdint.h>

struct BatteryDelay {
    uint64_t started = 0;
    uint32_t interval = 0;

    uint32_t remaining(uint64_t now) const {
        const uint64_t elapsed = now - started;
        return elapsed < interval ? static_cast<uint32_t>(interval - elapsed) : 0;
    }
};

#endif
