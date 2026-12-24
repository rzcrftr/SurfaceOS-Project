/* Original native IOKit controller. The UART adapter must own and validate
 * its real hardware before supplying callbacks; no userspace MMIO API exists. */
#ifndef SURFACE_SAM_IOKIT_H
#define SURFACE_SAM_IOKIT_H
#include "../ssh_transport.h"
#include "../dw_uart_hw.h"
#include <IOKit/IOService.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include "SurfaceInput.h"
#include "SurfaceBattery.h"
class SurfaceLEDSource : public IOEventSource {
    OSDeclareDefaultStructors(SurfaceLEDSource)
public:
    bool init(OSObject *, Action = nullptr) override;
    bool checkForWork() override;
    void free() override;
    bool publish(uint8_t);
    int desired();
    void disconnect();
private:
    IOSimpleLock *lock = nullptr;
    int latest = -1;
    bool accepting = true, wake = false;
};
class SurfaceSAM : public IOService {
    OSDeclareDefaultStructors(SurfaceSAM)
public:
    IOService *probe(IOService *, SInt32 *) override;
    bool start(IOService *) override;
    void stop(IOService *) override;
    void free() override;
    IOReturn setPowerState(unsigned long, IOService *) override;
    void systemWillShutdown(IOOptionBits) override;
    IOReturn message(UInt32, IOService *, void *) override;
    IOWorkLoop *getWorkLoop() const override;
    /* Kernel-client APIs; retain/open the controller for the call lifetime.
     * All protocol operations run through commandGate in a sleepable context.
     * No stack/request pointer is retained. Hardware callbacks are private. */
    IOReturn submit(const ssh_request_spec *);
    IOReturn takeResult(ssh_result *);
    IOReturn takeEvent(ssh_event *);
private:
    friend class SurfaceInput;
    friend class SurfaceLEDSource;
    struct HIDTransfer {
        SurfaceInput *device;
        uint8_t instance, command, id;
        IOMemoryDescriptor *buffer;
    };
    static IOReturn reportAction(OSObject *, void *, void *, void *, void *);
    IOReturn exchange(const ssh_request_spec &, ssh_result &);
    bool notifyDisplayOff();
    uint8_t touchSettings[2] = {0xff,0xff};
    enum class HIDPhase : uint8_t { Header, Attributes, Descriptor, Enable, Ready, Failed };
    struct Endpoint {
        HIDPhase phase = HIDPhase::Header;
        uint8_t instance = 0;
        uint8_t descriptor[4096] = {};
        size_t offset = 0, length = 0;
        uint16_t vendor = 0, product = 0;
        SurfaceInput *device = nullptr;
        uint32_t reports = 0;
        bool subscriptionRequested = false;
        bool reportRejected = false;
        uint64_t retryAt = 0;
        uint32_t retries = 0;
    } inputs[2];
    void requestInput(Endpoint &);
    bool publishInput(Endpoint &);
    void inputResponse(Endpoint &, const ssh_result &);
    void serviceInputs();
    void serviceKeyboardLED();
    SurfaceBatteryMonitor batteryMonitor;
    bool batteryEnabled = false;
    bool irqReplyWait = false;
    SurfaceLEDSource *ledSource = nullptr;
    int ledSubmitted = -1, ledApplied = -1, ledTarget = -1;
    uint32_t ledFailures = 0;
    uint64_t ledRetryAt = 0;
    void unsubscribeInputs();
    void inputFailed(Endpoint &);
    void retryInput(Endpoint &);
    void requestFirmware(uint64_t now);
    void retryFirmware(uint64_t now);
    void deferUART(IOService *);
    void cancelUARTAttach();
    IOReturn resumeLink();
    IOWorkLoop *workLoop = nullptr;
    IOCommandGate *commandGate = nullptr;
    IOTimerEventSource *timer = nullptr;
    ssh_transport *transport = nullptr;
    dw_uart uart = {};
    bool gateAdded = false, timerAdded = false, stopping = true;
    bool pmInitialized = false, suspended = false, shuttingDown = false;
    bool resumePending = false;
    uint32_t resumeRetries = 0;
    bool startLink(uint32_t nextRequest=0x100, uint8_t nextSequence=0);
    uint32_t firmwareRetries = 0;
    uint64_t firmwareRetryAt = 0;
    uint64_t lastEventOverflow = 0;
    static IOReturn powerAction(OSObject *, void *, void *, void *, void *);
    uint32_t firmwareBaud = 0;
    IONotifier *uartNotification = nullptr;
    IOService *nativeUART = nullptr;
    IOService *pendingUART = nullptr;
    uint32_t uartAttachRetries = 0;
    IOMemoryMap *uartMap = nullptr;
    IOInterruptEventSource *uartIRQ = nullptr;
    dw_uart_saved savedUART = {};
    bool irqAdded = false, firmwareVerified = false;
    bool linkFaulted = false;
    char uartSource[64] = {};
    static bool uartMatched(void *, void *, IOService *, IONotifier *);
    static IOReturn nativeAttachAction(OSObject *, void *, void *, void *, void *);
    static void onIRQ(OSObject *, IOInterruptEventSource *, int);
    static int readUART(void *, size_t, unsigned, uint32_t *);
    static int writeUART(void *, size_t, unsigned, uint32_t);
    void serviceTransport();
    void failLink(const char *state);
    void releaseNativeUART(bool accessible=true);
    static uint64_t milliseconds();
    static void onTimer(OSObject *, IOTimerEventSource *);
    static IOReturn requestAction(OSObject *, void *, void *, void *, void *);
    static IOReturn resultAction(OSObject *, void *, void *, void *, void *);
    static IOReturn eventAction(OSObject *, void *, void *, void *, void *);
    static IOReturn stopAction(OSObject *, void *, void *, void *, void *);
    void cleanup();
};
#endif
