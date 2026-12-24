#ifndef SURFACE_INPUT_H
#define SURFACE_INPUT_H
#include <IOKit/hid/IOHIDDevice.h>
#include <libkern/c++/OSData.h>
#include <IOKit/IOCommandGate.h>
#include <kern/thread_call.h>
class SurfaceLEDSource;
class SurfaceInput : public IOHIDDevice {
    OSDeclareDefaultStructors(SurfaceInput)
public:
    bool configure(const uint8_t *, size_t, uint16_t, uint16_t, uint8_t, IOCommandGate *, SurfaceLEDSource *);
    IOReturn getReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) override;
    IOReturn setReport(IOMemoryDescriptor *, IOHIDReportType, IOOptionBits) override;
    IOReturn newReportDescriptor(IOMemoryDescriptor **) const override;
    OSString *newTransportString() const override;
    OSString *newProductString() const override;
    OSNumber *newVendorIDNumber() const override;
    OSNumber *newProductIDNumber() const override;
    void free() override;
    // Called only while the SAM work loop is gated.
    bool routeBrightness(uint16_t usage, uint64_t now);
    uint32_t brightnessRepeatDelay(uint64_t now);
    void cancelBrightness();
private:
    void queueBrightness();
    static void adjustPanel(thread_call_param_t, thread_call_param_t);
    thread_call_t panelCall = nullptr;
    int32_t panelSteps = 0;
    uint16_t previousConsumer = 0;
    uint64_t nextPanelRepeat = 0;
    unsigned panelRepeatsLeft = 0;
    IOReturn transfer(IOMemoryDescriptor *, uint8_t command, IOOptionBits);
    IOCommandGate *reportGate = nullptr;
    OSData *descriptor = nullptr;
    SurfaceLEDSource *ledSource = nullptr;
    uint16_t vendor = 0, product = 0;
    uint8_t instance = 0;
};
#endif
