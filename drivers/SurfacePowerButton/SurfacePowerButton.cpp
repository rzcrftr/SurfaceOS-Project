#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <libkern/c++/OSSymbol.h>
#include "acpi_crs.h"

namespace {
constexpr char ButtonStateResource[] = "IOPlatformPowerButtonState";
constexpr UInt32 GpioBase = 0xfed81500;
constexpr UInt32 GpioSpan = 0x300;
constexpr UInt32 PowerPin = 11;
constexpr UInt32 PinLevel = 1U << 16;
constexpr UInt32 PinOutputEnable = 1U << 23;
constexpr UInt32 PollMilliseconds = 25;
// AMD pinctrl definitions for the physically verified GPIO 11 interrupt path.
constexpr UInt32 EdgeAndPolarity = 7U << 8, BothEdges = 2U << 9;
constexpr UInt32 IrqEnabled = 1U << 11, IrqUnmasked = 1U << 12;
constexpr UInt32 RouteBits = EdgeAndPolarity | IrqEnabled | IrqUnmasked;
constexpr UInt32 IrqPending = 1U << 28, WakePending = 1U << 29;
constexpr UInt32 StatusBits = IrqPending | WakePending;
constexpr unsigned MasterIndex = 0xfc / 4, GroupStatusIndex = 0x2f8 / 4;
constexpr UInt32 MasterEoi = 1U << 29;

bool matchesParentInterrupt(IOService *gpio) {
    const auto specs = OSDynamicCast(OSArray, gpio->getProperty("IOInterruptSpecifiers"));
    const auto spec = specs && specs->getCount() == 1 ?
        OSDynamicCast(OSData, specs->getObject(0)) : nullptr;
    const UInt32 irq7[] = {7, 7};
    return spec && spec->getLength() == sizeof(irq7) &&
        !memcmp(spec->getBytesNoCopy(), irq7, sizeof(irq7));
}
static IOPMPowerState States[2] = {
    {1,0,0,0,0,0,0,0,0,0,0,0},
    {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0},
};

bool sameGpio(const char *source) {
    return strcmp(source, "\\_SB.GPIO") == 0 || strcmp(source, "\\_SB_.GPIO") == 0;
}

bool matchesButton(IOACPIPlatformDevice *button) {
    OSObject *object = nullptr;
    const auto result = button->evaluateObject("_CRS", &object);
    const auto data = OSDynamicCast(OSData, object);
    surface_crs resources{};
    const bool valid = result == kIOReturnSuccess && data &&
        surface_crs_parse(static_cast<const UInt8 *>(data->getBytesNoCopy()),
                          data->getLength(), &resources) == SURFACE_CRS_OK;
    if (object) object->release();
    if (!valid || resources.gpio_count < 2) return false;
    const auto &interrupt = resources.gpio[0];
    const auto &input = resources.gpio[1];
    return interrupt.type == 0 && (interrupt.flags & 7) == 5 &&
        input.type == 1 && (input.flags & 3) == 1 &&
        interrupt.pin_count == 1 && input.pin_count == 1 &&
        interrupt.pins[0] == PowerPin && input.pins[0] == PowerPin &&
        sameGpio(interrupt.source) && sameGpio(input.source);
}
}

class SurfacePowerButton : public IOService {
    OSDeclareDefaultStructors(SurfacePowerButton)
public:
    bool start(IOService *provider) override;
    using IOService::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait,
                                 void *output, void *p2, void *p3, void *p4) override;
    void stop(IOService *provider) override;
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    void systemWillShutdown(IOOptionBits specifier) override;
private:
    static void poll(OSObject *owner, IOTimerEventSource *timer);
    static IOReturn updatePolling(OSObject *owner, void *on, void *shutdown, void *, void *);
    static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *);
    static void interruptAction(OSObject *owner, IOInterruptEventSource *, int);
    bool armInterrupt();
    void disarmInterrupt();
    bool failStart(IOService *provider, const char *reason);
    void cleanup();
    IOACPIPlatformDevice *button = nullptr;
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *timer = nullptr;
    IOMemoryMap *mapping = nullptr;
    volatile const UInt32 *pin = nullptr;
    IOACPIPlatformDevice *gpio = nullptr;
    IOMemoryMap *interruptMapping = nullptr;
    volatile UInt32 *regs = nullptr;
    IOFilterInterruptEventSource *irq = nullptr;
    UInt32 savedRoute = 0, irqCount = 0;
    bool gpioOpened = false, irqAdded = false, irqArmed = false, routeChanged = false;
    bool timerAdded = false, powerRegistered = false, polling = false, shuttingDown = false;
    bool candidateDown = false, armed = false, samplePending = false;
    UInt8 consecutive = 0;
    UInt32 notifications = 0;
    UInt32 pressed = 0;
};
OSDefineMetaClassAndStructors(SurfacePowerButton, IOService)

bool SurfacePowerButton::start(IOService *provider) {
    if (!IOService::start(provider)) return false;
    button = OSDynamicCast(IOACPIPlatformDevice, provider);
    auto expected = IORegistryEntry::fromPath("IOACPIPlane:/_SB/MSBT");
    const bool target = button && expected == provider;
    if (expected) expected->release();
    if (!target || !matchesButton(button))
        return failStart(provider, "MSBT resource mismatch");
    if (button->validateObject("SLPB") != kIOReturnSuccess)
        return failStart(provider, "SSDT power button method missing");

    auto gpioEntry = IORegistryEntry::fromPath("IOACPIPlane:/_SB/GPIO");
    gpio = OSDynamicCast(IOACPIPlatformDevice, gpioEntry);
    if (!gpio && gpioEntry) gpioEntry->release();
    auto region = gpio ? gpio->getDeviceMemoryWithIndex(0) : nullptr;
    if (region && region->getPhysicalAddress() == GpioBase && region->getLength() == GpioSpan)
        mapping = gpio->mapDeviceMemoryWithIndex(0, kIOMapReadOnly | kIOMapInhibitCache);
    if (!mapping || !mapping->getVirtualAddress() || mapping->getLength() != GpioSpan)
        return failStart(provider, "GPIO mapping failed");
    pin = reinterpret_cast<volatile const UInt32 *>(mapping->getVirtualAddress()) + PowerPin;

    loop = IOWorkLoop::workLoop();
    timer = IOTimerEventSource::timerEventSource(this, poll);
    if (!loop || !timer || loop->addEventSource(timer) != kIOReturnSuccess)
        return failStart(provider, "Timer setup failed");
    timerAdded = true;
    if (matchesParentInterrupt(gpio) && gpio->open(this)) {
        gpioOpened = true;
        interruptMapping = gpio->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
        if (interruptMapping && interruptMapping->getLength() == GpioSpan)
            regs = reinterpret_cast<volatile UInt32 *>(interruptMapping->getVirtualAddress());
        if (regs)
            irq = IOFilterInterruptEventSource::filterInterruptEventSource(
                this, interruptAction, interruptFilter, gpio, 0);
        if (irq)
            irqAdded = loop->addEventSource(irq) == kIOReturnSuccess;
    }
    PMinit();
    powerRegistered = true;
    provider->joinPMtree(this);
    if (registerPowerDriver(this, States, 2) != kIOReturnSuccess)
        return failStart(provider, "Power state registration failed");

    setProperty("NativePowerButtonNotifications", 0ULL, 32);
    setProperty("NativePowerButtonInterrupts", 0ULL, 32);
    provider->setProperty("SurfacePowerButtonStatus", "GPIO 11 to ACPI PWRB");
    publishResource(ButtonStateResource, this);
    registerService();
    loop->runAction(updatePolling, this, this);
    return true;
}

bool SurfacePowerButton::failStart(IOService *provider, const char *reason) {
    provider->setProperty("SurfacePowerButtonStatus", reason);
    cleanup();
    IOService::stop(provider);
    return false;
}

// AppleACPIButton queries this resource until the physical button is released.
IOReturn SurfacePowerButton::callPlatformFunction(const OSSymbol *name, bool wait,
                                                  void *output, void *p2, void *p3, void *p4) {
    if (name && name->isEqualTo(ButtonStateResource)) {
        if (!output) return kIOReturnBadArgument;
        *static_cast<UInt32 *>(output) = __atomic_load_n(&pressed, __ATOMIC_ACQUIRE);
        return kIOReturnSuccess;
    }
    return IOService::callPlatformFunction(name, wait, output, p2, p3, p4);
}

IOReturn SurfacePowerButton::updatePolling(OSObject *owner, void *on, void *shutdown, void *, void *) {
    auto self = static_cast<SurfacePowerButton *>(owner);
    if (shutdown) self->shuttingDown = true;
    const bool enabled = on && !self->shuttingDown;
    if (enabled == self->polling) return kIOReturnSuccess;
    self->polling = enabled;
    __atomic_store_n(&self->pressed, 0, __ATOMIC_RELEASE);
    self->consecutive = 0;
    self->armed = false;
    if (enabled) {
        self->irqArmed = self->armInterrupt();
        self->setProperty("NativePowerButtonEventMode", self->irqArmed ? "Interrupt" : "Polling");
        const auto status = self->timer->setTimeoutMS(PollMilliseconds);
        self->samplePending = status == kIOReturnSuccess;
        return status;
    }
    self->disarmInterrupt();
    self->timer->cancelTimeout();
    self->samplePending = false;
    return kIOReturnSuccess;
}

void SurfacePowerButton::poll(OSObject *owner, IOTimerEventSource *timer) {
    auto self = static_cast<SurfacePowerButton *>(owner);
    self->samplePending = false;
    if (!self->polling) return;
    const UInt32 raw = *self->pin;
    if (raw == UINT32_MAX || (raw & PinOutputEnable)) {
        if (self->irqArmed) {
            self->disarmInterrupt();
            self->setProperty("NativePowerButtonEventMode", "Polling");
        }
        __atomic_store_n(&self->pressed, 0, __ATOMIC_RELEASE);
        self->consecutive = 0;
        self->armed = false;
    } else {
        const bool down = !(raw & PinLevel);
        if (!self->consecutive || down != self->candidateDown) {
            self->candidateDown = down;
            self->consecutive = 1;
        } else if (self->consecutive == 1) {
            self->consecutive = 2;
            if (!down) {
                __atomic_store_n(&self->pressed, 0, __ATOMIC_RELEASE);
                self->armed = true;
            } else if (self->armed) {
                self->armed = false;
                __atomic_store_n(&self->pressed, 1, __ATOMIC_RELEASE);
                UInt32 notified = 0;
                const auto result = self->button->evaluateInteger("SLPB", &notified);
                self->setProperty("NativePowerButtonStatus", static_cast<unsigned long long>(result), 32);
                if (result == kIOReturnSuccess && notified == 1)
                    self->setProperty("NativePowerButtonNotifications",
                                      static_cast<unsigned long long>(++self->notifications), 32);
            }
        }
    }
    // Establish two consistent samples, and keep checking a held button for release.
    if (!self->irqArmed || self->consecutive < 2 || self->candidateDown)
        self->samplePending = timer->setTimeoutMS(PollMilliseconds) == kIOReturnSuccess;
}

bool SurfacePowerButton::armInterrupt() {
    if (!irqAdded) return false;
    // Keep the parent interrupt free for another GPIO owner if any line is armed.
    for (unsigned index = 0; index < 184; ++index) {
        if (index == PowerPin || index == MasterIndex) continue;
        const UInt32 raw = regs[index];
        if (raw != UINT32_MAX && (raw & (IrqEnabled | IrqUnmasked)) == (IrqEnabled | IrqUnmasked))
            return false;
    }
    const auto raw = regs[PowerPin];
    if (raw == UINT32_MAX || (raw & (PinOutputEnable | IrqUnmasked)))
        return false;
    savedRoute = raw & RouteBits;
    routeChanged = true;
    const auto masked = (raw & ~(RouteBits | StatusBits)) | BothEdges | IrqEnabled;
    regs[PowerPin] = masked | (raw & IrqPending);
    if ((regs[PowerPin] & RouteBits) == (masked & RouteBits)) {
        irq->enable();
        regs[PowerPin] = masked | IrqUnmasked;
        if ((regs[PowerPin] & RouteBits) == (BothEdges | IrqEnabled | IrqUnmasked))
            return true;
    }
    disarmInterrupt();
    return false;
}

void SurfacePowerButton::disarmInterrupt() {
    if (!routeChanged) return;
    const auto raw = regs[PowerPin];
    if (raw != UINT32_MAX) {
        regs[PowerPin] = (raw & ~(RouteBits | StatusBits)) | savedRoute | (raw & IrqPending);
        (void)regs[PowerPin];
        const auto master = regs[MasterIndex];
        if ((raw & IrqPending) && master != UINT32_MAX)
            regs[MasterIndex] = master | MasterEoi;
    }
    irq->disable();
    irqArmed = false;
    routeChanged = false;
}

bool SurfacePowerButton::interruptFilter(OSObject *owner, IOFilterInterruptEventSource *) {
    const auto self = static_cast<SurfacePowerButton *>(owner);
    const auto group = self->regs[GroupStatusIndex];
    if (group == UINT32_MAX || !(group & (1U << (PowerPin / 4)))) return false;
    const auto raw = self->regs[PowerPin];
    return raw != UINT32_MAX && (raw & IrqUnmasked) && (raw & IrqPending);
}

void SurfacePowerButton::interruptAction(OSObject *owner, IOInterruptEventSource *, int) {
    const auto self = static_cast<SurfacePowerButton *>(owner);
    const auto raw = self->regs[PowerPin];
    const auto master = self->regs[MasterIndex];
    if (!self->irqArmed || raw == UINT32_MAX || master == UINT32_MAX || !(raw & IrqPending))
        return;
    self->regs[PowerPin] = raw & ~WakePending;
    (void)self->regs[PowerPin];
    self->regs[MasterIndex] = master | MasterEoi;
    self->setProperty("NativePowerButtonInterrupts", static_cast<UInt64>(++self->irqCount), 32);
    if (!self->samplePending)
        poll(self, self->timer);
}

IOReturn SurfacePowerButton::setPowerState(unsigned long state, IOService *device) {
    if (device == this && timerAdded) loop->runAction(updatePolling, this, state ? this : nullptr);
    return kIOPMAckImplied;
}

void SurfacePowerButton::systemWillShutdown(IOOptionBits specifier) {
    if (timerAdded) loop->runAction(updatePolling, this, nullptr, this);
    IOService::systemWillShutdown(specifier);
}

void SurfacePowerButton::cleanup() {
    if (timerAdded) loop->runAction(updatePolling, this, nullptr, this);
    auto *resources = getResourceService();
    auto *owner = resources->copyProperty(ButtonStateResource);
    if (owner == this)
        resources->removeProperty(ButtonStateResource);
    if (owner)
        owner->release();
    if (powerRegistered) { PMstop(); powerRegistered = false; }
    if (irqAdded) { loop->removeEventSource(irq); irqAdded = false; }
    if (irq) { irq->release(); irq = nullptr; }
    if (interruptMapping) { interruptMapping->release(); interruptMapping = nullptr; }
    if (gpioOpened) { gpio->close(this); gpioOpened = false; }
    if (gpio) { gpio->release(); gpio = nullptr; }
    if (timerAdded) { loop->removeEventSource(timer); timerAdded = false; }
    if (timer) { timer->release(); timer = nullptr; }
    if (loop) { loop->release(); loop = nullptr; }
    if (mapping) { mapping->release(); mapping = nullptr; }
    pin = nullptr;
    button = nullptr;
}

void SurfacePowerButton::stop(IOService *provider) {
    cleanup();
    IOService::stop(provider);
}
