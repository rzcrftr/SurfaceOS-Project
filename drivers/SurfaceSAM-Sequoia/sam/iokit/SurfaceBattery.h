#ifndef SURFACE_BATTERY_H
#define SURFACE_BATTERY_H

#include "../battery_delay.h"
#include "../battery_sample.h"
#include "../ssh_transport.h"
#include <IOKit/IOService.h>

class SurfaceBattery;

// Owns the battery requests and native power source. All calls run under
// the SurfaceSAM gate. The transport and its work loop remain controller-owned.
class SurfaceBatteryMonitor {
public:
    static constexpr uint32_t batteryToken = 0x42415400;
    void poll(IOService &owner, ssh_transport &transport, uint64_t now);
    void reset(IOService &owner);
    uint32_t delay(uint64_t now) const {
        const uint32_t remaining = nextPoll.remaining(now);
        return remaining ? remaining : (nextPoll.interval ? 1 : 0);
    }

private:
    SurfaceBattery *battery = nullptr;
    BatteryDelay nextPoll, infoRefresh;
    uint8_t batteryRead = 0;
    bool batteryPending = false, batteryPresent = false;
    SurfaceGauge::Info info{};
    SurfaceGauge::Status status{};
};

#endif
