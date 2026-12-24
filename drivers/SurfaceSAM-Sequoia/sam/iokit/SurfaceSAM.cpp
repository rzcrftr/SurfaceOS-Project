/* Original SurfaceOS IOKit controller. Resource metadata is distinct from a
 * working wire link. No guessed UART clock, GPIO IRQ or success publication. */
#include "SurfaceSAM.h"
#include "../retry.h"
#include "sam_version.h"
#include "../acpi_crs.h"
#include "../hid_slice.h"
#include "../sl4_keys.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <libkern/c++/OSData.h>
#include <mach/mach_time.h>
#include <kern/clock.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <pexpert/pexpert.h>
#include <libkern/c++/OSString.h>
OSDefineMetaClassAndStructors(SurfaceSAM, IOService)

OSDefineMetaClassAndStructors(SurfaceLEDSource, IOEventSource)

bool SurfaceLEDSource::init(OSObject *owner, Action action) {
    if (!IOEventSource::init(owner, action)) return false;
    lock = IOSimpleLockAlloc();
    return lock != nullptr;
}
void SurfaceLEDSource::free() {
    if (lock) IOSimpleLockFree(lock);
    IOEventSource::free();
}
bool SurfaceLEDSource::publish(uint8_t value) {
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
    bool accepted = accepting;
    if (accepted && latest != value) {
        latest = value;
        wake = true;
        signalWorkAvailable();
    }
    IOSimpleLockUnlockEnableInterrupt(lock, state);
    return accepted;
}
int SurfaceLEDSource::desired() {
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
    int value = latest;
    IOSimpleLockUnlockEnableInterrupt(lock, state);
    return value;
}
void SurfaceLEDSource::disconnect() {
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
    accepting = wake = false;
    IOSimpleLockUnlockEnableInterrupt(lock, state);
}
bool SurfaceLEDSource::checkForWork() {
    if (!isEnabled()) return false;
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(lock);
    bool run = wake && accepting;
    wake = false;
    IOSimpleLockUnlockEnableInterrupt(lock, state);
    if (run) static_cast<SurfaceSAM *>(owner)->serviceTransport();
    return false;
}

/* Loads this same driver bundle at IOResources availability. The real SAM
 * controller still binds MSHW0084; this bootstrap claims no hardware device. */
class SurfaceSAMBootstrap : public IOService {
    OSDeclareDefaultStructors(SurfaceSAMBootstrap)
public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        (void)provider; (void)score; return this;
    }
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        printf("SurfaceSAM bundle-loaded; waiting for native MSHW0084 controller match\n");
        return true;
    }
};
OSDefineMetaClassAndStructors(SurfaceSAMBootstrap, IOService)

static constexpr uint32_t firmwareToken = 0x5353414d;
static constexpr uint32_t hidTokenBase = 0x48494400;
static constexpr uint32_t ledToken = 0x4c454430;
static constexpr uint32_t reportToken = 0x52455054;
static constexpr uint32_t displayToken = 0x504d4453;
static constexpr uint32_t displayOnToken = 0x504d4f4e;
static constexpr uint32_t unsubscribeTokenBase = 0x44495300;

static bool internalToken(uint32_t token) {
    return token == SurfaceBatteryMonitor::batteryToken || token == firmwareToken || token == ledToken ||
           token == reportToken || token == displayToken || token == displayOnToken ||
           token == hidTokenBase + 1 || token == hidTokenBase + 3 ||
           token == unsubscribeTokenBase + 1 || token == unsubscribeTokenBase + 3;
}

uint64_t SurfaceSAM::milliseconds() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
IOService *SurfaceSAM::probe(IOService *provider, SInt32 *score) {
    (void)provider; (void)score;
    return this;
}
IOWorkLoop *SurfaceSAM::getWorkLoop() const { return workLoop; }

bool SurfaceSAM::start(IOService *provider) {
    printf("SurfaceSAM " SURFACE_SAM_VERSION " controller-start-enter provider=%s\n", provider->getName());
    IOACPIPlatformDevice *acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!acpi || !IOService::start(provider)) return false;
    stopping = false;
    int batteryOption = 0;
    int irqWaitOption = 0;
    irqReplyWait = PE_parse_boot_argn("sl4samirqwait", &irqWaitOption, sizeof(irqWaitOption)) && irqWaitOption == 1;
    batteryEnabled = PE_parse_boot_argn("sl4battery", &batteryOption, sizeof(batteryOption)) && batteryOption == 1;
    OSObject *object = nullptr;
    IOReturn status = acpi->evaluateObject("_CRS", &object);
    OSData *data = OSDynamicCast(OSData, object);
    surface_crs crs;
    surface_crs_status decoded = SURFACE_CRS_INVALID;
    if (status == kIOReturnSuccess && data)
        decoded = surface_crs_parse(static_cast<const uint8_t *>(data->getBytesNoCopy()), data->getLength(), &crs);
    const surface_crs_gpio *irq = decoded == SURFACE_CRS_OK ? surface_sam_interrupt(&crs) : nullptr;
    if (irq) {
        firmwareBaud = crs.uart.baud;
        strlcpy(uartSource, crs.uart.source, sizeof(uartSource));
        setProperty("SurfaceSAM-UARTSource", crs.uart.source);
        setProperty("SurfaceSAM-FirmwareBaud", static_cast<unsigned long long>(firmwareBaud), 32);
        setProperty("SurfaceSAM-GPIOSource", irq->source);
        setProperty("SurfaceSAM-GPIOPin", static_cast<unsigned long long>(irq->pins[0]), 32);
        printf("SurfaceSAM resources UART=%s baud=%u GPIO=%s pin=%u\n", crs.uart.source,
               firmwareBaud, irq->source, irq->pins[0]);
    }
    if (object) object->release();
    if (decoded != SURFACE_CRS_OK || !firmwareBaud) {
        printf("SurfaceSAM resources-not-ready _CRS=0x%x decode=%u baud=%u\n", status, decoded, firmwareBaud);
        stopping = true;
        IOService::stop(provider);
        return false;
    }
    workLoop = IOWorkLoop::workLoop();
    commandGate = IOCommandGate::commandGate(this);
    timer = IOTimerEventSource::timerEventSource(this, onTimer);
    if (!workLoop || !commandGate || !timer) { cleanup(); IOService::stop(provider); return false; }
    if (workLoop->addEventSource(commandGate) != kIOReturnSuccess) { cleanup(); IOService::stop(provider); return false; }
    gateAdded = true;
    if (workLoop->addEventSource(timer) != kIOReturnSuccess) { cleanup(); IOService::stop(provider); return false; }
    timerAdded = true;
    int ledOption = 0;
    if (PE_parse_boot_argn("sl4capsled", &ledOption, sizeof(ledOption)) && ledOption == 1)
        ledSource = new SurfaceLEDSource;
    if (ledSource && (!ledSource->init(this) || workLoop->addEventSource(ledSource) != kIOReturnSuccess)) {
        ledSource->release();
        ledSource = nullptr;
    }
    setProperty("SurfaceSAM-State", "AwaitUARTAdapter");
    setProperty("SurfaceSAM-LinkReady", false);
    OSDictionary *matching = serviceMatching("IOACPIPlatformDevice");
    OSString *name = OSString::withCString("AMDI0022");
    if (!matching || !name) {
        if (matching) matching->release();
        if (name) name->release();
        cleanup(); IOService::stop(provider); return false;
    }
    matching->setObject(gIONameMatchKey, name);
    name->release();
    uartNotification = addMatchingNotification(gIOFirstMatchNotification, matching, uartMatched, this);
    matching->release();
    if (!uartNotification) { cleanup(); IOService::stop(provider); return false; }
    registerService();
    printf("SurfaceSAM controller-ready; UART match registered; HID discovery waits for EC reply\n");
    return true;
}

/* The installed SL4 amduart.sys uses byte MMIO at LCR/LSR offsets 0x0c/0x14
 * and a 48MHz divisor formula. DW extended registers are 32 bit. */
int SurfaceSAM::readUART(void *context, size_t at, unsigned width, uint32_t *value) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(context);
    if (!self->uartMap || !value || at > self->uartMap->getLength() ||
        width > self->uartMap->getLength() - at || (width != 1 && width != 4) || (width == 4 && at % 4)) return 0;
    uintptr_t address = self->uartMap->getVirtualAddress() + at;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    *value = width == 1 ? *reinterpret_cast<volatile uint8_t *>(address) : *reinterpret_cast<volatile uint32_t *>(address);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1;
}
int SurfaceSAM::writeUART(void *context, size_t at, unsigned width, uint32_t value) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(context);
    if (!self->uartMap || at > self->uartMap->getLength() || width > self->uartMap->getLength() - at ||
        (width != 1 && width != 4) || (width == 4 && at % 4) || (width == 1 && value > 255)) return 0;
    uintptr_t address = self->uartMap->getVirtualAddress() + at;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (width == 1) *reinterpret_cast<volatile uint8_t *>(address) = static_cast<uint8_t>(value);
    else *reinterpret_cast<volatile uint32_t *>(address) = value;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return 1;
}
bool SurfaceSAM::uartMatched(void *target, void *, IOService *service, IONotifier *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(target);
    if (!self->stopping && self->commandGate) {
        IOReturn result=self->commandGate->runAction(nativeAttachAction, service);
        if (result != kIOReturnBadArgument && result != kIOReturnBusy)
            self->setProperty("SurfaceSAM-UARTAttachResult", static_cast<uint32_t>(result), 32);
    }
    return true;
}
IOReturn SurfaceSAM::nativeAttachAction(OSObject *owner, void *candidate, void *, void *, void *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    if (self->stopping || self->shuttingDown || self->transport || self->nativeUART || self->pendingUART)
        return kIOReturnBusy;
    IOACPIPlatformDevice *acpi = OSDynamicCast(IOACPIPlatformDevice, static_cast<IOService *>(candidate));
    const char *last = nullptr;
    for (size_t i = 0; i < sizeof(self->uartSource) && self->uartSource[i]; ++i)
        if (self->uartSource[i] == '.') last = self->uartSource + i;
    if (!acpi || !last || strcmp(last + 1, acpi->getName())) return kIOReturnBadArgument;
    OSObject *object = nullptr;
    IOReturn status = acpi->evaluateObject("_CRS", &object);
    OSData *data = OSDynamicCast(OSData, object);
    surface_crs resources;
    bool valid = status == kIOReturnSuccess && data &&
        surface_crs_parse(static_cast<const uint8_t *>(data->getBytesNoCopy()), data->getLength(), &resources) == SURFACE_CRS_OK &&
        resources.memory_count == 2 && resources.irq_count == 1 && resources.memory[0].length >= 256;
    if (object) object->release();
    if (self->firmwareBaud != 3000000) return kIOReturnBadArgument;
    if (status == kIOReturnNotReady || (valid && acpi->getDeviceMemoryCount() < 1)) {
        self->deferUART(acpi);
        return kIOReturnNotReady;
    }
    if (!valid) return kIOReturnBadArgument;
    IODeviceMemory *memory = acpi->getDeviceMemoryWithIndex(0);
    if (!memory || memory->getPhysicalAddress() != resources.memory[0].base || memory->getLength() != resources.memory[0].length)
        return kIOReturnBadArgument;
    if (!acpi->open(self)) {
        self->deferUART(acpi);
        return kIOReturnExclusiveAccess;
    }
    acpi->retain(); self->nativeUART = acpi;
    self->uartMap = acpi->mapDeviceMemoryWithIndex(0, kIOMapInhibitCache);
    if (!self->uartMap) { self->releaseNativeUART(); return kIOReturnNoMemory; }
    self->uart = {};
    self->uart.mapped_length = self->uartMap->getLength();
    self->uart.reg_shift = 2; self->uart.access_width = 1;
    self->uart.read = readUART; self->uart.write = writeUART; self->uart.context = self;
    self->uart.verified = 1; // ownership, exact resources and installed-driver profile
    dw_setup_status prepared = dw_uart_hw_prepare(&self->uart, &self->savedUART, 48000000, self->firmwareBaud);
    printf("SurfaceSAM UART setup=%u type=0x%x CPR=0x%x UCV=0x%x resourceIRQ=%u\n", prepared,
           self->savedUART.component, self->savedUART.parameters, self->savedUART.version, resources.irq[0].number);
    if (prepared != DW_SETUP_OK) {
        self->releaseNativeUART();
        if (prepared == DW_SETUP_BUSY) self->deferUART(acpi);
        return kIOReturnNotReady;
    }
    self->uartIRQ = IOInterruptEventSource::interruptEventSource(self, onIRQ, acpi, 0);
    if (!self->uartIRQ || self->workLoop->addEventSource(self->uartIRQ) != kIOReturnSuccess) {
        self->releaseNativeUART(); return kIOReturnNoResources;
    }
    self->irqAdded = true;
    self->transport = static_cast<ssh_transport *>(IOMalloc(sizeof(ssh_transport)));
    if (!self->transport || !self->startLink()) {
        if (self->transport) { IOFree(self->transport, sizeof(*self->transport)); self->transport = nullptr; }
        self->releaseNativeUART(); return kIOReturnNoResources;
    }
    self->uartAttachRetries = 0;
    static IOPMPowerState states[2] = {
        {1,0,0,0,0,0,0,0,0,0,0,0},
        {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}
    };
    self->PMinit();
    self->pmInitialized=true;
    acpi->joinPMtree(self);
    IOReturn power=self->registerPowerDriver(self,states,2);
    self->setProperty("SurfaceSAM-PMRegistration",static_cast<unsigned long long>(static_cast<uint32_t>(power)),32);
    return kIOReturnSuccess;
}
void SurfaceSAM::deferUART(IOService *candidate) {
    candidate->retain();
    pendingUART = candidate;
    uint32_t delay = surface_retry_delay(&uartAttachRetries, 150);
    setProperty("SurfaceSAM-UARTRetry", uartAttachRetries, 32);
    timer->setTimeoutMS(delay);
}
void SurfaceSAM::cancelUARTAttach() {
    if (pendingUART) {
        pendingUART->release();
        pendingUART = nullptr;
    }
}
bool SurfaceSAM::startLink(uint32_t nextRequest, uint8_t nextSequence) {
    if (batteryEnabled) batteryMonitor.reset(*this);
    ledSubmitted = ledApplied = ledTarget = -1;
    ledFailures = 0;
    ledRetryAt = 0;
    if (ledSource) {
        setProperty("SurfaceSAM-KeyboardLEDLive", false);
        removeProperty("SurfaceSAM-KeyboardLEDAck");
    }
    lastEventOverflow = 0;
    setProperty("SurfaceSAM-EventOverflow", 0ull, 64);
    const ssh_session_config config = {100, 300, 500, 50, 2000, 3};
    if (!ssh_transport_init(transport, &uart, &config, 20, milliseconds())) return false;
    linkFaulted = false;
    transport->session.separate_hid_events = 1;
    transport->session.next_request=nextRequest;
    transport->session.next_seq=nextSequence;
    firmwareRetries = 0;
    firmwareRetryAt = 0;
    if (!dw_uart_hw_interrupts(&uart, 1, 0)) return false;
    uartIRQ->enable();
    setProperty("SurfaceSAM-State", "VerifyingEC");
    requestFirmware(milliseconds());
    serviceTransport();
    return !linkFaulted;
}
void SurfaceSAM::requestFirmware(uint64_t now) {
    ssh_request_spec request = {};
    request.token = firmwareToken; request.category = 1; request.target = 1; request.command = 0x13;
    request.expect_response = 1; request.response_min = request.response_max = 4;
    firmwareRetryAt = 0;
    if (!ssh_transport_submit(transport, &request, now)) retryFirmware(now);
}
void SurfaceSAM::retryFirmware(uint64_t now) {
    firmwareRetryAt = now + surface_retry_delay(&firmwareRetries, 150);
    setProperty("SurfaceSAM-ECProbeRetry", firmwareRetries, 32);
}
void SurfaceSAM::releaseNativeUART(bool accessible) {
    if (uartIRQ) uartIRQ->disable();
    if (accessible && nativeUART && uartMap && savedUART.touched) {
        (void)dw_uart_hw_interrupts(&uart, 0, 0);
        if (savedUART.touched && !dw_uart_hw_restore(&uart, &savedUART))
            printf("SurfaceSAM UART restoration incomplete; hardware busy or register access failed\n");
    }
    if (irqAdded && workLoop && uartIRQ) workLoop->removeEventSource(uartIRQ);
    irqAdded = false;
    if (uartIRQ) { uartIRQ->release(); uartIRQ = nullptr; }
    if (uartMap) { uartMap->release(); uartMap = nullptr; }
    if (nativeUART) { nativeUART->close(this); nativeUART->release(); nativeUART = nullptr; }
}

IOReturn SurfaceSAM::submit(const ssh_request_spec *request) {
    if (!commandGate || !request || stopping) return kIOReturnNotReady;
    return commandGate->runAction(requestAction, const_cast<ssh_request_spec *>(request));
}
IOReturn SurfaceSAM::requestAction(OSObject *owner, void *request, void *, void *, void *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    if (self->stopping || !self->transport || !self->firmwareVerified) return kIOReturnNotReady;
    const auto spec = static_cast<const ssh_request_spec *>(request);
    if (internalToken(spec->token)) return kIOReturnBadArgument;
    if (!ssh_transport_submit(self->transport, spec, milliseconds())) return kIOReturnNoResources;
    self->serviceTransport();
    return kIOReturnSuccess;
}
IOReturn SurfaceSAM::takeResult(ssh_result *result) {
    if (!commandGate || !result || stopping) return kIOReturnNotReady;
    return commandGate->runAction(resultAction, result);
}
IOReturn SurfaceSAM::resultAction(OSObject *owner, void *result, void *, void *, void *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    if (!self->transport) return kIOReturnNotReady;
    auto &session = self->transport->session;
    for (unsigned offset = 0; offset < session.result_count; ++offset) {
        uint32_t token = session.results[(session.result_head + offset) % SSH_REQUEST_SLOTS].token;
        if (!internalToken(token) && ssh_session_take_result_for(&session, token, static_cast<ssh_result *>(result)))
            return kIOReturnSuccess;
    }
    return kIOReturnNotFound;
}
IOReturn SurfaceSAM::takeEvent(ssh_event *event) {
    if (!commandGate || !event || stopping) return kIOReturnNotReady;
    return commandGate->runAction(eventAction, event);
}
IOReturn SurfaceSAM::eventAction(OSObject *owner, void *event, void *, void *, void *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    if (!self->transport) return kIOReturnNotReady;
    return ssh_session_take_event(&self->transport->session, static_cast<ssh_event *>(event)) ? kIOReturnSuccess : kIOReturnNotFound;
}
void SurfaceSAM::onTimer(OSObject *owner, IOTimerEventSource *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    if (self->stopping || self->shuttingDown) return;
    if (self->resumePending) {
        self->resumeLink();
        return;
    }
    if (self->pendingUART) {
        IOService *candidate = self->pendingUART;
        self->pendingUART = nullptr;
        if (!self->suspended && !candidate->isInactive()) {
            IOReturn status = nativeAttachAction(self, candidate, nullptr, nullptr, nullptr);
            self->setProperty("SurfaceSAM-UARTAttachResult", static_cast<uint32_t>(status), 32);
        }
        candidate->release();
        return;
    }
    self->serviceTransport();
}
void SurfaceSAM::onIRQ(OSObject *owner, IOInterruptEventSource *, int) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    if (self->stopping || self->suspended || self->linkFaulted || !self->nativeUART) return;
    uint32_t iir = 1, ignored = 0;
    if (!readUART(self, 8, 1, &iir)) return;
    if ((iir & 0xf) == 7) (void)readUART(self, 0x7c, 4, &ignored);
    if ((iir & 0xf) == 0) (void)readUART(self, 24, 1, &ignored);
    self->serviceTransport();
}
void SurfaceSAM::inputFailed(Endpoint &ep) {
    printf("SurfaceSAM HID instance=%u failed stage=%u offset=%lu\n", ep.instance, unsigned(ep.phase), ep.offset);
    setProperty(ep.instance==1 ? "KeyboardFailedStage" : "TouchpadFailedStage",
                static_cast<unsigned long long>(ep.phase), 8);
    ep.phase=HIDPhase::Failed;
    ep.retryAt = 0;
    setProperty(ep.instance==1 ? "KeyboardEventsEnabled" : "TouchpadEventsEnabled", false);
    if (ep.device) {
        ep.device->terminate();
        ep.device->release();
        ep.device=nullptr;
    }
}
void SurfaceSAM::retryInput(Endpoint &ep) {
    ep.retryAt = milliseconds() + surface_retry_delay(&ep.retries, 120);
    setProperty(ep.instance == 1 ? "KeyboardInitRetry" : "TouchpadInitRetry", ep.retries, 32);
}
void SurfaceSAM::requestInput(Endpoint &ep) {
    ssh_request_spec rq = {};
    uint8_t args[10] = {};
    rq.token=hidTokenBase+ep.instance;
    rq.target=2; rq.data=args; rq.expect_response=1;
    if (ep.phase==HIDPhase::Enable) {
        // Extended event registry on the KIP target; unsequenced HID reports.
        rq.category=0x21; rq.command=1; rq.length=5;
        args[0]=0x15; args[2]=0x15; args[4]=ep.instance;
        rq.response_min=rq.response_max=1;
    } else {
        rq.category=0x15; rq.command=4; rq.instance=ep.instance;
        args[0]=ep.phase==HIDPhase::Header ? 0 : (ep.phase==HIDPhase::Attributes ? 2 : 1);
        args[1]=static_cast<uint8_t>(ep.offset); args[2]=static_cast<uint8_t>(ep.offset>>8);
        args[5]=118; rq.length=10; rq.response_min=10; rq.response_max=128;
    }
    ep.retryAt = 0;
    if (!ssh_transport_submit(transport,&rq,milliseconds())) retryInput(ep);
    else if (ep.phase == HIDPhase::Enable) ep.subscriptionRequested = true;
}
bool SurfaceSAM::publishInput(Endpoint &ep) {
    auto dev = new SurfaceInput;
    if (!dev) return false;
    if (!dev->configure(ep.descriptor, ep.length, ep.vendor, ep.product, ep.instance, commandGate, ledSource) ||
        !dev->attach(this)) {
        dev->release();
        return false;
    }
    ep.device = dev;
    if (dev->start(this)) return true;
    ep.device = nullptr;
    dev->detach(this);
    dev->release();
    return false;
}
void SurfaceSAM::inputResponse(Endpoint &ep, const ssh_result &result) {
    if (result.status!=SSH_RESULT_OK) {
        // HID descriptor reads and SSAM event enable are repeatable. The EC
        // ignores an enable for an event that is already enabled.
        retryInput(ep);
        return;
    }
    if (ep.phase==HIDPhase::Enable) {
        if (result.length!=1 || result.data[0]!=0) { inputFailed(ep); return; }
        // IOHIDDevice::start publishes the service. Wait for the EC to confirm
        // input events before making the device visible to macOS clients.
        const bool resuming = ep.device != nullptr;
        if (!resuming && !publishInput(ep)) { inputFailed(ep); return; }
        ep.retries = 0;
        ep.phase=HIDPhase::Ready;
        if (resuming && ep.instance==3) {
            for (unsigned i=0;i<2;++i) {
                if (touchSettings[i]==0xff) continue;
                uint8_t bytes[]={static_cast<uint8_t>(7+i),touchSettings[i]};
                IOBufferMemoryDescriptor *buffer=IOBufferMemoryDescriptor::withBytes(bytes,sizeof(bytes),kIODirectionNone);
                if (buffer) {
                    HIDTransfer transfer={ep.device,3,3,bytes[0],buffer};
                    IOReturn status=reportAction(this,&transfer,nullptr,nullptr,nullptr);
                    if (status!=kIOReturnSuccess) setProperty("TouchpadRestoreFailed",true);
                    buffer->release();
                }
            }
        }
        setProperty(ep.instance==1 ? "KeyboardEventsEnabled" : "TouchpadEventsEnabled",true);
        if (inputs[0].phase == HIDPhase::Ready && inputs[1].phase == HIDPhase::Ready)
            setProperty("SurfaceSAM-State", "InputReady");
        return;
    }
    ep.retries = 0;
    unsigned entry=ep.phase==HIDPhase::Header ? 0 : (ep.phase==HIDPhase::Attributes ? 2 : 1);
    size_t total=entry==0 ? 9 : (entry==2 ? 32 : ep.length);
    size_t n=hid_slice_bytes(result.data,result.length,entry,ep.offset,total);
    if (!n) { inputFailed(ep); return; }
    const uint8_t *p=result.data+10;
    memcpy(ep.descriptor+ep.offset,p,n);
    ep.offset+=n;
    if (ep.offset==total) {
        ep.offset=0;
        p=ep.descriptor;
        if (ep.phase==HIDPhase::Header) {
            ep.length=p[7] | (unsigned(p[8])<<8);
            if (p[0]!=9 || p[1]!=0x21 || p[5]!=1 || p[6]!=0x22 || !ep.length || ep.length>sizeof(ep.descriptor)) {
                inputFailed(ep); return;
            }
            ep.phase=HIDPhase::Attributes;
        } else if (ep.phase==HIDPhase::Attributes) {
            if (hid_u32(p)!=32) { inputFailed(ep); return; }
            ep.vendor=p[4] | (unsigned(p[5])<<8); ep.product=p[6] | (unsigned(p[7])<<8);
            ep.phase=HIDPhase::Descriptor;
        } else {
            ep.phase=HIDPhase::Enable;
        }
    }
    requestInput(ep);
}
IOReturn SurfaceSAM::reportAction(OSObject *owner, void *argument, void *, void *, void *) {
    auto self = static_cast<SurfaceSAM *>(owner);
    auto &r = *static_cast<HIDTransfer *>(argument);
    if (self->stopping || self->suspended || self->shuttingDown || !self->nativeUART || !self->firmwareVerified ||
        !self->transport || self->inputs[r.instance == 1 ? 0 : 1].device != r.device)
        return kIOReturnOffline;
    // Standard reports from the SL4 descriptors. Vendor pages include
    // unrelated firmware controls and are outside the input driver's scope.
    bool touch = r.instance == 3 && (r.id == 7 || r.id == 8 || (r.id == 4 && r.command == 2));
    if (!touch || (r.command != 2 && r.command != 3)) return kIOReturnUnsupported;
    uint8_t bytes[2] = {r.id, 0};
    bool read = r.command == 2;
    if (r.buffer->getLength() < sizeof(bytes)) return kIOReturnNoSpace;
    if (!read && (r.buffer->getLength() != sizeof(bytes) ||
        r.buffer->readBytes(0, bytes, sizeof(bytes)) != sizeof(bytes) || bytes[0] != r.id))
        return kIOReturnBadArgument;
    ssh_request_spec rq = {};
    rq.token=reportToken; rq.category=0x15; rq.target=2; rq.instance=r.instance;
    rq.command=r.command; rq.data=bytes; rq.length=read ? 1 : sizeof(bytes);
    rq.expect_response=read; rq.response_min=rq.response_max=read ? sizeof(bytes) : 0;
    ssh_result result;
    uint64_t started = milliseconds();
    IOReturn status=self->exchange(rq,result);
    uint64_t elapsed = milliseconds() - started;
    if (elapsed >= 50)
        self->setProperty("SurfaceSAM-LastSlowFeatureReportMS", static_cast<unsigned long long>(elapsed), 64);
    if (status!=kIOReturnSuccess) return status;
    if (read && (result.length!=sizeof(bytes) || result.data[0]!=r.id ||
        r.buffer->writeBytes(0,result.data,result.length)!=result.length)) return kIOReturnIOError;
    if (!read) {
        self->touchSettings[r.id-7]=bytes[1];
        if (r.id==7) self->setProperty("TouchpadInputModeAck",static_cast<unsigned long long>(bytes[1]),8);
    }
    return kIOReturnSuccess;
}
IOReturn SurfaceSAM::exchange(const ssh_request_spec &rq, ssh_result &result) {
    uint64_t now=milliseconds();
    if (!ssh_transport_submit(transport,&rq,now)) return kIOReturnNotReady;
    // HID can ask synchronously on our workloop (including during start).
    // Pump the UART without recursively invoking HID or consuming another client's result.
    uint64_t deadline=now+350;
    if (!suspended) timer->setTimeoutMS(1);
    do {
        auto status=ssh_transport_poll(transport,now);
        if (ssh_session_take_result_for(&transport->session,rq.token,&result)) {
            return result.status==SSH_RESULT_OK ? kIOReturnSuccess : kIOReturnIOError;
        }
        if (status!=SSH_TRANSPORT_READY) break;
        IOSleep(1);
        now=milliseconds();
    } while (now<deadline);
    ssh_session_cancel(&transport->session,rq.token,now);
    ssh_session_take_result_for(&transport->session,rq.token,&result);
    return kIOReturnTimeout;
}
bool SurfaceSAM::notifyDisplayOff() {
    ssh_request_spec rq={};
    rq.token=displayToken; rq.category=1; rq.target=1; rq.command=0x15;
    rq.expect_response=1; rq.response_min=rq.response_max=1;
    ssh_result response;
    return exchange(rq,response)==kIOReturnSuccess && response.length==1 && response.data[0]==0;
}
void SurfaceSAM::serviceInputs() {
    for (auto &ep : inputs) {
        ssh_result r;
        if (ssh_session_take_result_for(&transport->session, hidTokenBase + ep.instance, &r))
            inputResponse(ep,r);
    }
    unsigned pending=transport->session.hid_count;
    while (pending--) {
        ssh_event event;
        ssh_command cmd;
        if (!ssh_session_take_hid_event(&transport->session,&event)) break;
        if (!ssh_decode_command(event.payload,event.length,&cmd)) continue;
        if (cmd.request!=0x15 || cmd.source!=2 || cmd.target || cmd.command || !cmd.data_length ||
            (cmd.instance!=1 && cmd.instance!=3)) continue;
        Endpoint &ep=inputs[cmd.instance==1 ? 0 : 1];
        if (ep.phase!=HIDPhase::Ready || !ep.device) continue;
        if (ep.instance==3 && cmd.data[0]==4 && cmd.data_length==30 && !ep.device->getProperty("TouchpadContactFrame"))
            ep.device->setProperty("TouchpadContactFrame",true);
        const uint8_t *payload=cmd.data;
        uint8_t keys[12];
        if (ep.instance==1 && ep.vendor==0x045e && ep.product==0x09ae) {
            if (cmd.data_length==sizeof(keys) && payload[0]==1) {
                if (memchr(payload+2, 0x39, sizeof(keys)-2) && !ep.device->getProperty("CapsLockInputSeen"))
                    ep.device->setProperty("CapsLockInputSeen", true);
                memcpy(keys,payload,sizeof(keys));
                if (sl4_screenshot(keys,sizeof(keys))) payload=keys;
            } else if (cmd.data_length==3 && payload[0]==3) {
                uint16_t usage = payload[1] | (uint16_t(payload[2]) << 8);
                switch (usage) {
                case 0x6f: case 0x70: case 0xcd: case 0xe2: case 0xe9: case 0xea:
                    ep.device->setProperty("LastMediaUsage",static_cast<unsigned long long>(payload[1]),16);
                    break;
                }
                if (ep.device->routeBrightness(usage, milliseconds())) {
                    keys[0]=3; keys[1]=0; keys[2]=0;
                    payload=keys;
                }
            }
        }
        IOBufferMemoryDescriptor *buf=IOBufferMemoryDescriptor::withBytes(payload,cmd.data_length,kIODirectionNone);
        IOReturn result = buf ? ep.device->handleReport(buf) : kIOReturnNoMemory;
        if (buf) buf->release();
        if (result == kIOReturnSuccess) {
            if (++ep.reports == 1)
                setProperty(ep.instance==1 ? "KeyboardFirstReport" : "TouchpadFirstReport", true);
        } else if (!ep.reportRejected) {
            ep.reportRejected = true;
            setProperty(ep.instance==1 ? "KeyboardReportError" : "TouchpadReportError",
                        static_cast<uint32_t>(result), 32);
        }
    }
}
void SurfaceSAM::serviceKeyboardLED() {
    if (!ledSource || inputs[0].phase != HIDPhase::Ready) {
        ledRetryAt = 0;
        return;
    }
    uint64_t now = milliseconds();
    int desired = ledSource->desired();
    if (desired != ledTarget) {
        ledTarget = desired;
        if (desired >= 0)
            setProperty("SurfaceSAM-KeyboardLEDRequested", static_cast<unsigned long long>(desired), 8);
        ledFailures = 0;
        ledRetryAt = 0;
    }
    if (ledSubmitted >= 0) {
        ssh_result result;
        if (!ssh_session_take_result_for(&transport->session, ledToken, &result)) return;
        if (result.status == SSH_RESULT_OK) {
            ledApplied = ledSubmitted;
            ledFailures = 0;
            setProperty("SurfaceSAM-KeyboardLEDAck", static_cast<unsigned long long>(ledApplied), 8);
            setProperty("SurfaceSAM-KeyboardLEDLive", ledApplied == desired);
            removeProperty("SurfaceSAM-KeyboardLEDResult");
        } else {
            ledApplied = -1; // An ACK may have been lost after the EC acted.
            setProperty("SurfaceSAM-KeyboardLEDLive", false);
            if (ledSubmitted == desired) {
                ledRetryAt = now + surface_retry_delay(&ledFailures, 150);
                setProperty("SurfaceSAM-KeyboardLEDResult", static_cast<unsigned long long>(result.status), 8);
            }
        }
        ledSubmitted = -1;
    }
    if (desired < 0 || desired == ledApplied) {
        ledRetryAt = 0;
        return;
    }
    if (ledRetryAt && now < ledRetryAt) return;
    uint8_t bytes[] = {1, static_cast<uint8_t>(desired)};
    ssh_request_spec request = {};
    request.token = ledToken;
    request.category = 0x15;
    request.target = 2;
    request.instance = 1;
    request.command = 1;
    request.data = bytes;
    request.length = sizeof(bytes);
    if (ssh_transport_submit(transport, &request, now)) {
        ledSubmitted = desired;
        ledRetryAt = 0;
        setProperty("SurfaceSAM-KeyboardLEDLive", false);
    } else ledRetryAt = now + 120;
}
void SurfaceSAM::unsubscribeInputs() {
    if (!nativeUART || !transport || transport->status!=SSH_TRANSPORT_READY || !firmwareVerified) return;
    bool queued=false;
    for (auto &ep : inputs) {
        if (!ep.subscriptionRequested) continue;
        uint8_t params[]={0x15,0,0x15,0,ep.instance};
        ssh_request_spec rq={};
        rq.token=unsubscribeTokenBase+ep.instance; rq.category=0x21; rq.target=2; rq.command=2;
        rq.expect_response=1; rq.response_min=rq.response_max=1; rq.data=params; rq.length=sizeof(params);
        queued |= ssh_transport_submit(transport,&rq,milliseconds())!=0;
    }
    // Normal teardown is bounded even if the EC has already stopped responding.
    uint64_t end=milliseconds()+40;
    while (queued && milliseconds()<end && (transport->session.pending_count || transport->tx_length || transport->session.ack_count)) {
        if (ssh_transport_poll(transport,milliseconds())!=SSH_TRANSPORT_READY) break;
        IOSleep(1);
    }
}
void SurfaceSAM::failLink(const char *state) {
    if (linkFaulted) return;
    linkFaulted = true;
    firmwareVerified = false;
    uartIRQ->disable();
    timer->cancelTimeout();
    if (nativeUART) (void)dw_uart_hw_interrupts(&uart, 0, 0);
    ssh_transport_stop(transport);
    setProperty("SurfaceSAM-State", state);
    setProperty("SurfaceSAM-LinkReady", false);
    setProperty("SurfaceSAM-TransportStatus", static_cast<uint32_t>(transport->status), 32);
    setProperty("SurfaceSAM-UARTIOStatus", static_cast<uint32_t>(transport->uart_status), 32);
    printf("SurfaceSAM %s reason=%u uart=%u RX=%llu TX=%llu\n", state, transport->status,
           transport->uart_status, transport->rx_bytes, transport->tx_bytes);
    if (ledSource) setProperty("SurfaceSAM-KeyboardLEDLive", false);
    if (batteryEnabled) batteryMonitor.reset(*this);
    if (inputs[0].device) inputs[0].device->cancelBrightness();
    for (auto &ep : inputs)
        if (ep.device) inputFailed(ep);
}

void SurfaceSAM::serviceTransport() {
    SurfaceSAM *self = this;
    if (self->stopping || self->suspended || self->linkFaulted || !self->transport) return;
    uint64_t oldRX = self->transport->rx_bytes;
    ssh_transport_status status = ssh_transport_poll(self->transport, milliseconds());
    uint64_t overflows = transport->session.event_overflow;
    if (overflows != lastEventOverflow) {
        lastEventOverflow = overflows;
        setProperty("SurfaceSAM-EventOverflow", static_cast<unsigned long long>(overflows), 64);
    }
    if (status != SSH_TRANSPORT_READY) {
        failLink("TransportStopped");
        return;
    }
    if (nativeUART && !firmwareVerified) {
        ssh_result result;
        if (ssh_session_take_result_for(&transport->session, firmwareToken, &result)) {
            if (result.status == SSH_RESULT_OK && result.length == 4) {
                firmwareVerified = true;
                firmwareRetries = 0;
                firmwareRetryAt = 0;
                printf("SurfaceSAM EC-verified firmware bytes=%02x%02x%02x%02x; probing HID instances 1/3\n",
                       result.data[0], result.data[1], result.data[2], result.data[3]);
                ssh_request_spec display = {};
                display.token = displayOnToken;
                display.category = display.target = 1;
                display.command = 0x16;
                display.expect_response = display.response_min = display.response_max = 1;
                setProperty("SurfaceSAM-DisplayOnAck", false);
                if (!ssh_transport_submit(transport, &display, milliseconds()))
                    setProperty("SurfaceSAM-DisplayOnSubmitFailed", true);
                setProperty("SurfaceSAM-LinkReady", true);
                setProperty("SurfaceSAM-State", "ECVerifiedDiscoveringHID");
                inputs[0].instance=1; inputs[1].instance=3;
                for (auto &ep : inputs) {
                    if (ep.phase == HIDPhase::Ready || ep.phase == HIDPhase::Failed) continue;
                    requestInput(ep);
                }
                if (inputs[0].phase == HIDPhase::Ready && inputs[1].phase == HIDPhase::Ready)
                    setProperty("SurfaceSAM-State", "InputReady");
                setProperty("SurfaceSAM-FirmwareVersionRaw", result.data, 4);
            } else {
                if (!firmwareRetries)
                    printf("SurfaceSAM EC-query-failed result=%u length=%lu\n", result.status, result.length);
                setProperty("SurfaceSAM-ECLastResult", static_cast<unsigned long long>(result.status), 8);
                retryFirmware(milliseconds());
            }
        }
        uint64_t now = milliseconds();
        if (firmwareRetryAt && now >= firmwareRetryAt) requestFirmware(now);
    }
    if (firmwareVerified) {
        ssh_result display;
        if (ssh_session_take_result_for(&transport->session, displayOnToken, &display))
            setProperty("SurfaceSAM-DisplayOnAck", display.status == SSH_RESULT_OK &&
                        display.length == 1 && display.data[0] == 0);
        serviceInputs();
        uint64_t now = milliseconds();
        for (auto &ep : inputs)
            if (ep.retryAt && now >= ep.retryAt) requestInput(ep);
        serviceKeyboardLED();
        const uint64_t batteryNow = milliseconds();
        const auto allowsBattery = [batteryNow](const Endpoint &ep) {
            return ep.phase == HIDPhase::Ready || ep.phase == HIDPhase::Failed ||
                ep.retryAt > batteryNow;
        };
        // Let the independent gauge progress in HID backoff. HID requests
        // get the first turn above, and the monitor does not queue over them.
        if (batteryEnabled && allowsBattery(inputs[0]) && allowsBattery(inputs[1]))
            batteryMonitor.poll(*this, *transport, batteryNow);
    }
    if (transport->status != SSH_TRANSPORT_READY) {
        failLink("TransportStopped");
        return;
    }
    if (nativeUART && !dw_uart_hw_interrupts(&uart, 1, transport->tx_length != 0)) {
        failLink("IRQProgrammingFailed");
        return;
    }
    uint64_t now = milliseconds();
    uint32_t delay = inputs[0].device ? inputs[0].device->brightnessRepeatDelay(now) : 0;
    uint32_t batteryDelay = batteryEnabled ? batteryMonitor.delay(now) : 0;
    if (batteryDelay && (!delay || batteryDelay < delay)) delay = batteryDelay;
    const uint64_t deadlines[] = {firmwareRetryAt, inputs[0].retryAt, inputs[1].retryAt, ledRetryAt};
    for (auto at : deadlines) {
        if (at) {
            uint32_t remaining = at > now ? static_cast<uint32_t>(at - now) : 1;
            if (!delay || remaining < delay) delay = remaining;
        }
    }
    bool moreRX = transport->rx_bytes - oldRX == DW_UART_PIO_BUDGET;
    if (irqReplyWait && nativeUART && uartIRQ && !moreRX && !transport->tx_length) {
        const uint32_t sessionDelay = ssh_session_service_delay(&transport->session, now);
        if (sessionDelay && (!delay || sessionDelay < delay)) delay = sessionDelay;
        if (delay) timer->setTimeoutMS(delay);
        return;
    }
    if (moreRX || transport->tx_length || transport->session.pending_count || transport->session.parser.used ||
        transport->session.ack_count || transport->session.nak_pending) timer->setTimeoutMS(moreRX ? 0 : 2);
    else if (delay) timer->setTimeoutMS(delay);
}
IOReturn SurfaceSAM::stopAction(OSObject *owner, void *providerGone, void *, void *, void *) {
    SurfaceSAM *self = static_cast<SurfaceSAM *>(owner);
    self->stopping = true;
    self->resumePending = false;
    if (self->ledSource) self->ledSource->disconnect();
    if (self->timer) self->timer->cancelTimeout();
    self->cancelUARTAttach();
    if (self->inputs[0].device) self->inputs[0].device->cancelBrightness();
    if (self->batteryEnabled) self->batteryMonitor.reset(*self);
    if (!providerGone) self->unsubscribeInputs();
    if (self->transport) ssh_transport_stop(self->transport);
    self->releaseNativeUART(providerGone==nullptr && !self->suspended);
    return kIOReturnSuccess;
}
void SurfaceSAM::cleanup() {
    stopping = true;
    if (pmInitialized) { PMstop(); pmInitialized=false; }
    if (uartNotification) { uartNotification->remove(); uartNotification = nullptr; }
    if (gateAdded && commandGate) commandGate->runAction(stopAction);
    for (auto &ep : inputs) {
        if (ep.device) { ep.device->terminate(); ep.device->release(); ep.device=nullptr; }
    }
    if (timer) timer->cancelTimeout();
    if (ledSource) {
        workLoop->removeEventSource(ledSource);
        ledSource->release();
        ledSource = nullptr;
    }
    if (timerAdded && workLoop && timer) workLoop->removeEventSource(timer);
    timerAdded = false;
    if (gateAdded && workLoop && commandGate) workLoop->removeEventSource(commandGate);
    gateAdded = false;
    if (transport) { IOFree(transport, sizeof(*transport)); transport = nullptr; }
    if (timer) { timer->release(); timer = nullptr; }
    if (commandGate) { commandGate->release(); commandGate = nullptr; }
    if (workLoop) { workLoop->release(); workLoop = nullptr; }
}
void SurfaceSAM::stop(IOService *provider) { cleanup(); IOService::stop(provider); }
IOReturn SurfaceSAM::resumeLink() {
    resumePending = false;
    if (stopping || shuttingDown || !suspended || !nativeUART || !transport)
        return kIOReturnOffline;
    if (savedUART.touched) {
        // Keep the original register snapshot until restoration is confirmed.
        auto restored = dw_uart_hw_restore_status(&uart, &savedUART);
        if (restored != DW_SETUP_OK && restored != DW_SETUP_BUSY) {
            setProperty("SurfaceSAM-State", "ResumeRestoreFailed");
            return kIOReturnIOError;
        }
    }
    dw_setup_status prepared = savedUART.touched ? DW_SETUP_BUSY :
        dw_uart_hw_prepare(&uart, &savedUART, 48000000, firmwareBaud);
    setProperty("SurfaceSAM-ResumeUARTSetup", static_cast<uint32_t>(prepared), 32);
    if (prepared == DW_SETUP_BUSY) {
        resumePending = true;
        uint32_t delay = surface_retry_delay(&resumeRetries, 150);
        setProperty("SurfaceSAM-ResumeRetry", resumeRetries, 32);
        setProperty("SurfaceSAM-State", "ResumeWaitingForUART");
        timer->setTimeoutMS(delay);
        return kIOReturnNotReady;
    }
    if (prepared == DW_SETUP_OK) {
        for (auto &ep : inputs) {
            ep.phase = ep.device ? HIDPhase::Enable : HIDPhase::Header;
            ep.offset = 0;
            ep.retries = 0;
            ep.reports = 0;
            ep.reportRejected = false;
            ep.subscriptionRequested = false;
            ep.retryAt = 0;
        }
        setProperty("KeyboardEventsEnabled", false);
        setProperty("TouchpadEventsEnabled", false);
        removeProperty("KeyboardFirstReport");
        removeProperty("TouchpadFirstReport");
        removeProperty("KeyboardReportError");
        removeProperty("TouchpadReportError");
        suspended = false;
        if (startLink(transport->session.next_request, transport->session.next_seq)) {
            resumeRetries = 0;
            return kIOReturnSuccess;
        }
        suspended = true;
        ssh_transport_stop(transport);
        setProperty("SurfaceSAM-UARTRestored", dw_uart_hw_restore(&uart, &savedUART) != 0);
    }
    setProperty("SurfaceSAM-State", "ResumeFailed");
    return kIOReturnIOError;
}
IOReturn SurfaceSAM::powerAction(OSObject *owner, void *on, void *shutdown, void *, void *) {
    auto self=static_cast<SurfaceSAM *>(owner);
    if (self->stopping) return kIOReturnOffline;
    if (shutdown) {
        self->shuttingDown = true;
        self->cancelUARTAttach();
    }
    if (on && self->shuttingDown) return kIOReturnOffline;
    if (!on) {
        self->resumePending = false;
        self->resumeRetries = 0;
        if (self->nativeUART || shutdown) self->timer->cancelTimeout();
    }
    if (!self->nativeUART || !self->transport) return kIOReturnOffline;
    if (!on && !self->suspended) {
        self->suspended=true;
        if (self->ledSource) self->setProperty("SurfaceSAM-KeyboardLEDLive", false);
        if (self->inputs[0].device) self->inputs[0].device->cancelBrightness();
        self->unsubscribeInputs();
        if (self->firmwareVerified) self->setProperty("SurfaceSAM-DisplayOffAck",self->notifyDisplayOff());
        self->uartIRQ->disable();
        dw_uart_hw_interrupts(&self->uart,0,0);
        ssh_transport_stop(self->transport);
        if (self->batteryEnabled) self->batteryMonitor.reset(*self);
        bool restored=dw_uart_hw_restore(&self->uart,&self->savedUART)!=0;
        self->firmwareVerified=false;
        self->setProperty("SurfaceSAM-LinkReady",false);
        self->setProperty("SurfaceSAM-UARTRestored",restored);
        self->setProperty("SurfaceSAM-State","Suspended");
    } else if (on && self->suspended && !self->resumePending) return self->resumeLink();
    return kIOReturnSuccess;
}
IOReturn SurfaceSAM::setPowerState(unsigned long ordinal, IOService *device) {
    if (device==this && commandGate)
        commandGate->runAction(powerAction,ordinal ? this : nullptr);
    return kIOPMAckImplied;
}
void SurfaceSAM::systemWillShutdown(IOOptionBits specifier) {
    if (commandGate) commandGate->runAction(powerAction, nullptr, this);
    IOService::systemWillShutdown(specifier);
}
void SurfaceSAM::free() { cleanup(); IOService::free(); }
IOReturn SurfaceSAM::message(UInt32 type, IOService *provider, void *argument) {
    if (type == kIOMessageServiceIsTerminated && provider == nativeUART && commandGate) {
        commandGate->runAction(stopAction, provider);
        return kIOReturnSuccess;
    }
    return IOService::message(type, provider, argument);
}
