#include "SurfaceInput.h"
#include "SurfaceSAM.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <pexpert/pexpert.h>
OSDefineMetaClassAndStructors(SurfaceInput, IOHIDDevice)
bool SurfaceInput::configure(const uint8_t *bytes, size_t len, uint16_t vid, uint16_t pid, uint8_t iid,
                             IOCommandGate *gate, SurfaceLEDSource *led) {
    if (!init()) return false;
    vendor=vid; product=pid; instance=iid;
    gate->retain();
    reportGate=gate;
    if (led && iid == 1 && vid == 0x045e && pid == 0x09ae) {
        led->retain();
        ledSource = led;
    }
    setProperty("Built-In", true);
    descriptor=OSData::withBytes(bytes, static_cast<unsigned>(len));
    int panelMode = 0;
    if (iid == 1 && vid == 0x045e && pid == 0x09ae &&
        PE_parse_boot_argn("sl4panelkeys", &panelMode, sizeof(panelMode)) && panelMode == 1)
        panelCall = thread_call_allocate_with_options(adjustPanel, this,
            THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
    setProperty("SurfaceSAM-Instance", static_cast<unsigned long long>(iid), 8);
    return descriptor != nullptr;
}
bool SurfaceInput::routeBrightness(uint16_t usage, uint64_t now) {
    bool pressed = usage != previousConsumer;
    previousConsumer = usage;
    if (!panelCall || (usage != 0x6f && usage != 0x70)) {
        nextPanelRepeat = 0;
        return false;
    }
    if (pressed) {
        queueBrightness();
        nextPanelRepeat = now + 400;
        // A full range fits in 16 steps. Bound repeats if an EC release is lost.
        panelRepeatsLeft = 16;
    }
    return true;
}

void SurfaceInput::queueBrightness() {
    __atomic_fetch_add(&panelSteps, previousConsumer == 0x6f ? 1 : -1, __ATOMIC_RELAXED);
    thread_call_enter(panelCall);
}

uint32_t SurfaceInput::brightnessRepeatDelay(uint64_t now) {
    if (!nextPanelRepeat) return 0;
    if (now >= nextPanelRepeat) {
        queueBrightness();
        nextPanelRepeat = --panelRepeatsLeft ? now + 90 : 0;
    }
    return nextPanelRepeat ? static_cast<uint32_t>(nextPanelRepeat - now) : 0;
}

void SurfaceInput::cancelBrightness() {
    previousConsumer = 0;
    nextPanelRepeat = 0;
    __atomic_store_n(&panelSteps, 0, __ATOMIC_RELAXED);
}

static IOReturn stepBrightness(IOService *panel, int32_t steps) {
    OSObject *property = panel->copyProperty("IODisplayParameters");
    auto params = OSDynamicCast(OSDictionary, property);
    auto range = params ? OSDynamicCast(OSDictionary, params->getObject("brightness")) : nullptr;
    auto low = range ? OSDynamicCast(OSNumber, range->getObject("min")) : nullptr;
    auto high = range ? OSDynamicCast(OSNumber, range->getObject("max")) : nullptr;
    auto current = range ? OSDynamicCast(OSNumber, range->getObject("value")) : nullptr;
    if (!low || !high || !current || low->unsigned32BitValue() >= high->unsigned32BitValue()) {
        if (property) property->release();
        return kIOReturnUnsupported;
    }
    int64_t min = low->unsigned32BitValue(), max = high->unsigned32BitValue();
    int64_t target = current->unsigned32BitValue() + steps * ((max-min+15)/16);
    // Leave one visible step at the bottom of the range in Recovery.
    int64_t floor = min + (max-min+15)/16;
    if (target < floor) target = floor;
    if (target > max) target = max;
    property->release();
    auto value = OSNumber::withNumber(static_cast<unsigned long long>(target), 32);
    auto update = OSDictionary::withCapacity(1);
    IOReturn result = kIOReturnNoMemory;
    if (value && update && update->setObject("brightness", value))
        result = panel->setProperties(update);
    if (update) update->release();
    if (value) value->release();
    return result;
}
void SurfaceInput::adjustPanel(thread_call_param_t arg, thread_call_param_t) {
    auto self = static_cast<SurfaceInput *>(arg);
    int32_t steps = __atomic_exchange_n(&self->panelSteps, 0, __ATOMIC_RELAXED);
    if (!steps || self->isInactive()) return;
    auto matching = IOService::serviceMatching("AppleBacklightDisplay");
    IOService *panel = matching ? IOService::copyMatchingService(matching) : nullptr;
    if (matching) matching->release();
    IOReturn result = kIOReturnNoDevice;
    if (panel) {
        OSObject *vendorProperty = panel->copyProperty("DisplayVendorID");
        OSObject *productProperty = panel->copyProperty("DisplayProductID");
        auto vendor = OSDynamicCast(OSNumber, vendorProperty);
        auto product = OSDynamicCast(OSNumber, productProperty);
        if (vendor && product && vendor->unsigned32BitValue() == 19728 &&
            product->unsigned32BitValue() == 5300)
            result = stepBrightness(panel, steps);
        if (productProperty) productProperty->release();
        if (vendorProperty) vendorProperty->release();
        panel->release();
    }
    self->setProperty("PanelKeyStatus", static_cast<unsigned long long>(static_cast<uint32_t>(result)), 32);
}
IOReturn SurfaceInput::newReportDescriptor(IOMemoryDescriptor **out) const {
    if (!out || !descriptor) return kIOReturnBadArgument;
    *out=IOBufferMemoryDescriptor::withBytes(descriptor->getBytesNoCopy(), descriptor->getLength(), kIODirectionNone);
    return *out ? kIOReturnSuccess : kIOReturnNoMemory;
}
OSString *SurfaceInput::newTransportString() const { return OSString::withCString("Serial"); }
OSString *SurfaceInput::newProductString() const { return OSString::withCString(instance==1 ? "Surface Keyboard" : "Surface Touchpad"); }
OSNumber *SurfaceInput::newVendorIDNumber() const { return OSNumber::withNumber(static_cast<unsigned long long>(vendor), 32); }
OSNumber *SurfaceInput::newProductIDNumber() const { return OSNumber::withNumber(static_cast<unsigned long long>(product), 32); }
IOReturn SurfaceInput::getReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) {
    return type == kIOHIDReportTypeFeature ? transfer(report, 2, options) : kIOReturnUnsupported;
}
IOReturn SurfaceInput::setReport(IOMemoryDescriptor *report, IOHIDReportType type, IOOptionBits options) {
    if (type == kIOHIDReportTypeFeature) return transfer(report, 3, options);
    if (type != kIOHIDReportTypeOutput || !ledSource) return kIOReturnUnsupported;
    const uint8_t id = static_cast<uint8_t>(options);
    uint8_t bytes[2] = {};
    if (!report || (id && id != 1)) return kIOReturnBadArgument;
    if (id == 1 && report->getLength() == 1) {
        if (report->readBytes(0, bytes + 1, 1) != 1) return kIOReturnBadArgument;
    } else if (report->getLength() != sizeof(bytes) ||
        report->readBytes(0, bytes, sizeof(bytes)) != sizeof(bytes) || bytes[0] != 1) {
        return kIOReturnBadArgument;
    }
    // Queue the latest bitmap while HID is handling a keyboard event.
    return ledSource->publish(bytes[1] & 7) ? kIOReturnSuccess : kIOReturnOffline;
}
IOReturn SurfaceInput::transfer(IOMemoryDescriptor *report, uint8_t command, IOOptionBits options) {
    if (!report || !reportGate) return kIOReturnBadArgument;
    IORegistryEntry *parent = copyParentEntry(gIOServicePlane);
    if (!parent) return kIOReturnOffline;
    SurfaceSAM::HIDTransfer request = {this, instance, command, static_cast<uint8_t>(options), report};
    IOReturn status = reportGate->runAction(SurfaceSAM::reportAction, &request);
    parent->release();
    return status;
}
void SurfaceInput::free() {
    if (panelCall) {
        thread_call_cancel_wait(panelCall);
        thread_call_free(panelCall);
    }
    if (reportGate) reportGate->release();
    if (ledSource) ledSource->release();
    if (descriptor) descriptor->release();
    IOHIDDevice::free();
}
