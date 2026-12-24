// The SL4 firmware exposes _LID but Recovery has no driver for the AMDI0031
// GPIO edge interrupt. The optional SSDT gives AppleACPILid the same notify
// on a sampled edge. This work loop is independent of the UART and HID gates.
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pwr_mgt/IOPM.h>

class SurfaceLidPoller : public IOService {
    OSDeclareDefaultStructors(SurfaceLidPoller)
public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    IOReturn setPowerState(unsigned long ordinal, IOService *device) override;
    void systemWillShutdown(IOOptionBits specifier) override;
private:
    static void sample(OSObject *, IOTimerEventSource *);
    static IOReturn schedule(OSObject *, void *, void *, void *, void *);
    void cleanup();
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *timer = nullptr;
    IOACPIPlatformDevice *acpi = nullptr;
    bool added = false, pm = false, running = false, shuttingDown = false;
    UInt32 lastState = 0xff, changes = 0;
};
OSDefineMetaClassAndStructors(SurfaceLidPoller, IOService)

bool SurfaceLidPoller::start(IOService *provider) {
    acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!acpi || acpi->validateObject("LSMP") != kIOReturnSuccess || !IOService::start(provider))
        return false;
    loop = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, sample);
    if (loop && timer)
        added = loop->addEventSource(timer) == kIOReturnSuccess;
    if (!added) { cleanup(); IOService::stop(provider); return false; }
    static IOPMPowerState states[2] = {
        {1,0,0,0,0,0,0,0,0,0,0,0},
        {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}
    };
    PMinit();
    pm = true;
    provider->joinPMtree(this);
    if (registerPowerDriver(this, states, 2) != kIOReturnSuccess) {
        cleanup(); IOService::stop(provider); return false;
    }
    registerService();
    return true;
}

IOReturn SurfaceLidPoller::schedule(OSObject *owner, void *on, void *shutdown, void *, void *) {
    auto self = static_cast<SurfaceLidPoller *>(owner);
    if (shutdown) self->shuttingDown = true;
    self->running = on && !self->shuttingDown;
    if (self->running) self->timer->setTimeoutMS(1);
    else self->timer->cancelTimeout();
    return kIOReturnSuccess;
}

void SurfaceLidPoller::sample(OSObject *owner, IOTimerEventSource *timer) {
    auto self = static_cast<SurfaceLidPoller *>(owner);
    if (!self->running) return;
    UInt32 result = 0xff;
    IOReturn status = self->acpi->evaluateInteger("LSMP", &result);
    if (status == kIOReturnSuccess && result <= 3) {
        UInt32 state = result & 1;
        if (self->lastState != state) {
            self->setProperty("FirmwareLidOpen", state != 0);
            self->lastState = state;
        }
        if (result & 2)
            self->setProperty("LidNotifications", static_cast<unsigned long long>(++self->changes), 32);
    } else {
        self->setProperty("LidReadStatus", static_cast<unsigned long long>(
            status == kIOReturnSuccess ? kIOReturnBadArgument : status), 32);
    }
    if (self->running) timer->setTimeoutMS(status == kIOReturnSuccess && result <= 3 ? 750 : 5000);
}

IOReturn SurfaceLidPoller::setPowerState(unsigned long ordinal, IOService *device) {
    if (device == this && loop) loop->runAction(schedule, this, ordinal ? this : nullptr);
    return kIOPMAckImplied;
}
void SurfaceLidPoller::systemWillShutdown(IOOptionBits specifier) {
    if (added) loop->runAction(schedule, this, nullptr, this);
    IOService::systemWillShutdown(specifier);
}
void SurfaceLidPoller::cleanup() {
    if (added) loop->runAction(schedule, this, nullptr, this);
    if (pm) { PMstop(); pm = false; }
    if (added) { loop->removeEventSource(timer); added = false; }
    if (timer) { timer->release(); timer = nullptr; }
    if (loop) { loop->release(); loop = nullptr; }
    acpi = nullptr;
}
void SurfaceLidPoller::stop(IOService *provider) {
    cleanup();
    IOService::stop(provider);
}
