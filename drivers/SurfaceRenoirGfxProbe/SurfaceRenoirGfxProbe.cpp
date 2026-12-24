#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/task.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSerialize.h>
#include <libkern/version.h>

#ifdef SURFACE_GFXOFF_TRACE
#include <libkern/c++/OSString.h>
OSString *gfxOffTraceSnapshot();
OSString *gfxInitTraceSnapshot();
OSString *gfxWakeTraceSnapshot();
OSString *gfxRingTraceSnapshot();
OSString *gfxWakeRequestSnapshot();
OSString *gfxVmTraceSnapshot();
#ifdef SURFACE_MAP_LIFETIME_TRACE
OSString *gfxMappingTraceSnapshot();
#endif
namespace RenoirDmaUnwire { OSString *fifoTraceSnapshot(); }
IOReturn armGateTrial();
void sampleGateTrial();
void bindGateStatus(const volatile UInt32 *);
#include <libkern/c++/OSData.h>
OSString *gateSnapshot();
OSData *computeSnapshot();
static bool serializeCompute(void *,void *,OSSerialize *serializer) {
    auto *data=computeSnapshot();
    if (!data) return kOSBooleanFalse->serialize(serializer);
    const bool ok=data->serialize(serializer);
    data->release();
    return ok;
}
const void *closedRtWindows(unsigned &);
static bool serializeRealtime(void *,void *,OSSerialize *serializer) {
    unsigned length=0;
    const auto data=closedRtWindows(length);
    if (!data) return kOSBooleanFalse->serialize(serializer);
    auto copy=OSData::withBytes(data,length);
    if (!copy) return false;
    const bool ok=copy->serialize(serializer);
    copy->release();
    return ok;
}
IOReturn armGfxQueueTest();
IOReturn armGfxPowerUpDiagnostic();
IOReturn armGfxMode2Trial();

template <OSString *(*Snapshot)()>
static bool serializeTrace(void *, void *, OSSerialize *serializer) {
    auto value = Snapshot();
    if (!value)
        return false;
    const bool serialized = value->serialize(serializer);
    value->release();
    return serialized;
}
#endif

namespace {
constexpr UInt32 Renoir = 0x16361002;
constexpr UInt32 SurfaceSubsystem = 0x00511414;
// Renoir SMUIO segment 0 + mmSMUIO_GFX_MISC_CNTL in DWORDs.
constexpr IOByteCount StatusOffset = (0x16800 + 0xc8) * sizeof(UInt32);
constexpr UInt32 NoSample = UINT32_MAX;
constexpr char ControllerClass[] = "AMDRadeonX6000_AmdRadeonControllerNavi10";
constexpr char NativeQuery[] = "ReadNativeGfxOff";
#ifdef SURFACE_GFXOFF_TRACE
constexpr char QueueWakeTest[] = "TestRenoirQueueWake";
constexpr char NativePowerUpTest[] = "ArmRenoirNativePowerUp";
constexpr char NativeMode2Test[] = "ArmRenoirMode2Trial";
#endif
constexpr char NativeResult[] = "RenoirNativeGfxOff";
constexpr UInt32 GfxOffRequest = 0x12;
constexpr UInt32 QuerySupported = 0;
constexpr UInt32 QueryEnabled = 1;

bool recordQuery(OSDictionary *result, IOService *controller, UInt32 query,
                 const char *statusKey, const char *valueKey) {
    UInt32 request = GfxOffRequest;
    UInt32 value = 0;
    const auto status = controller->callPlatformFunction(
        "SpecialAMDKey", false, &request, &query, &value, nullptr);
    auto code = OSNumber::withNumber(static_cast<UInt32>(status), 32);
    auto output = OSNumber::withNumber(value, 32);
    const bool complete = code && output && result->setObject(statusKey, code) &&
        result->setObject(valueKey, output);
    if (output)
        output->release();
    if (code)
        code->release();
    return complete;
}
}

class SurfaceRenoirGfxProbe final : public IOService {
    OSDeclareDefaultStructors(SurfaceRenoirGfxProbe)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setProperties(OSObject *properties) override;

private:
    static bool serializeStatus(void *target, void *, OSSerialize *serializer);
    UInt32 readStatus();
    IOReturn readNativeGfxOff();

    IOLock *access = nullptr;
    IOPCIDevice *gpu = nullptr;
    IOMemoryMap *bar = nullptr;
    UInt8 pmCapability = 0;
};
OSDefineMetaClassAndStructors(SurfaceRenoirGfxProbe, IOService)

bool SurfaceRenoirGfxProbe::start(IOService *provider) {
    auto device = OSDynamicCast(IOPCIDevice, provider);
    if (!device || device->getBusNumber() != 3 || device->getDeviceNumber() != 0 ||
        device->getFunctionNumber() != 0 || device->configRead32(0) != Renoir ||
        device->configRead32(0x2c) != SurfaceSubsystem ||
        !IOService::start(provider))
        return false;

    device->findPCICapability(kIOPCIPowerManagementCapability, &pmCapability);
    if (pmCapability >= 0x40 && pmCapability <= 0xf8) {
        access = IOLockAlloc();
        if (access)
            bar = device->mapDeviceMemoryWithRegister(0x24, kIOMapReadOnly | kIOMapInhibitCache);
    }

    if (bar && bar->getVirtualAddress() && bar->getLength() == 0x80000) {
        gpu = device;
        auto property = OSSerializer::forTarget(this, serializeStatus);
        if (property) {
            const bool published = setProperty("RenoirGfxOffStatus", property);
            property->release();
            if (published) {
#ifdef SURFACE_GFXOFF_TRACE
                bindGateStatus(reinterpret_cast<const volatile UInt32 *>(bar->getVirtualAddress()+StatusOffset));
                auto evidence=OSSerializer::forTarget(this,serializeCompute);
                if (evidence) {
                    setProperty("RenoirComputeEvidence",evidence);
                    evidence->release();
                }
                auto realtime=OSSerializer::forTarget(this,serializeRealtime);
                if (realtime) {
                    setProperty("RenoirRtWindows",realtime);
                    realtime->release();
                }
                auto gate = OSSerializer::forTarget(this, serializeTrace<gateSnapshot>);
                if (gate) {
                    setProperty("RenoirGateTrial",gate);
                    gate->release();
                }
                auto trace = OSSerializer::forTarget(this, serializeTrace<gfxOffTraceSnapshot>);
                if (trace) {
                    setProperty("RenoirGfxOffTrace", trace);
                    trace->release();
                }
                auto init = OSSerializer::forTarget(this, serializeTrace<gfxInitTraceSnapshot>);
                if (init) {
                    setProperty("RenoirGfxInitTrace", init);
                    init->release();
                }
                auto wake = OSSerializer::forTarget(this, serializeTrace<gfxWakeTraceSnapshot>);
                if (wake) {
                    setProperty("RenoirGfxWakeTrace", wake);
                    wake->release();
                }
                auto ring = OSSerializer::forTarget(this, serializeTrace<gfxRingTraceSnapshot>);
                if (ring) {
                    setProperty("RenoirGfxRingTrace", ring);
                    ring->release();
                }
                auto request = OSSerializer::forTarget(this, serializeTrace<gfxWakeRequestSnapshot>);
                if (request) {
                    setProperty("RenoirGfxWakeRequest", request);
                    request->release();
                }
                auto vm = OSSerializer::forTarget(this, serializeTrace<gfxVmTraceSnapshot>);
                if (vm) {
                    setProperty("RenoirGfxVmTrace", vm);
                    vm->release();
                }
#ifdef SURFACE_MAP_LIFETIME_TRACE
                auto mapping = OSSerializer::forTarget(this, serializeTrace<gfxMappingTraceSnapshot>);
                if (mapping) {
                    setProperty("RenoirGfxMappingTrace", mapping);
                    mapping->release();
                }
#endif
                auto fifo = OSSerializer::forTarget(this, serializeTrace<RenoirDmaUnwire::fifoTraceSnapshot>);
                if (fifo) {
                    setProperty("RenoirGfxFifoTrace", fifo);
                    fifo->release();
                }
#endif
                registerService();
                return true;
            }
        }
    }

    stop(provider);
    return false;
}

void SurfaceRenoirGfxProbe::stop(IOService *provider) {
#ifdef SURFACE_GFXOFF_TRACE
    bindGateStatus(nullptr);
    removeProperty("RenoirComputeEvidence");
    removeProperty("RenoirRtWindows");
    removeProperty("RenoirGateTrial");
    removeProperty("RenoirGfxOffTrace");
    removeProperty("RenoirGfxInitTrace");
    removeProperty("RenoirGfxWakeTrace");
    removeProperty("RenoirGfxRingTrace");
    removeProperty("RenoirGfxWakeRequest");
    removeProperty("RenoirGfxVmTrace");
#ifdef SURFACE_MAP_LIFETIME_TRACE
    removeProperty("RenoirGfxMappingTrace");
#endif
#endif
    removeProperty("RenoirGfxOffStatus");
    if (access) {
        IOLockLock(access);
        removeProperty(NativeResult);
        gpu = nullptr;
        auto mapping = bar;
        bar = nullptr;
        IOLockUnlock(access);
        if (mapping)
            mapping->release();
    }
    IOService::stop(provider);
}

IOReturn SurfaceRenoirGfxProbe::setProperties(OSObject *properties) {
#ifdef RENOIR_BOOT_RESTORE
    // The boot qualification image exposes readback only.
    return kIOReturnUnsupported;
#endif
    auto request = OSDynamicCast(OSDictionary, properties);
    if (!request || request->getCount() != 1)
        return kIOReturnUnsupported;
    const bool nativeQuery = request->getObject(NativeQuery) == kOSBooleanTrue;
#ifdef SURFACE_GFXOFF_TRACE
    const bool queueTest = request->getObject(QueueWakeTest) == kOSBooleanTrue;
    const bool powerUp = request->getObject(NativePowerUpTest) == kOSBooleanTrue;
    const bool mode2 = request->getObject(NativeMode2Test) == kOSBooleanTrue;
    if (request->getObject("RenoirCgpgPulse") || request->getObject("RenoirGatedCycle")) return kIOReturnUnsupported;
    const bool cycle=request->getObject("RenoirNativeGfxOff")==kOSBooleanTrue;
    if (!cycle && !nativeQuery && !queueTest && !powerUp && !mode2)
#else
    if (!nativeQuery)
#endif
        return kIOReturnUnsupported;
    const auto accessStatus = IOUserClient::clientHasPrivilege(
        current_task(), kIOClientPrivilegeAdministrator);
    if (accessStatus != kIOReturnSuccess)
        return accessStatus;
    if (strcmp(osversion, "24H241") != 0 || !access)
        return kIOReturnUnsupported;

#ifdef SURFACE_GFXOFF_TRACE
    if (cycle)
        return isInactive() || readStatus()!=2 ? kIOReturnNotReady : armGateTrial();
    if (queueTest) {
        if (isInactive() || readStatus() != 2)
            return kIOReturnNotReady;
        return armGfxQueueTest();
    }
    if (powerUp) {
        if (isInactive() || readStatus() != 2)
            return kIOReturnNotReady;
        return armGfxPowerUpDiagnostic();
    }
    if (mode2) {
        if (isInactive() || readStatus() != 2)
            return kIOReturnNotReady;
        return armGfxMode2Trial();
    }
#endif
    IOLockLock(access);
    const auto result = readNativeGfxOff();
    IOLockUnlock(access);
    return result;
}

IOReturn SurfaceRenoirGfxProbe::readNativeGfxOff() {
    removeProperty(NativeResult);
    if (!gpu || isInactive())
        return kIOReturnNotReady;
    const UInt16 power = gpu->configRead16(pmCapability + 4);
    if (power == UINT16_MAX || (power & 3))
        return kIOReturnNotReady;

    auto clients = gpu->getClientIterator();
    if (!clients)
        return kIOReturnNotReady;
    IOService *controller = nullptr;
    while (auto client = OSDynamicCast(IOService, clients->getNextObject())) {
        if (!client->metaCast(ControllerClass) ||
            (client->getState() & (kIOServiceRegisteredState | kIOServiceInactiveState)) !=
                kIOServiceRegisteredState)
            continue;
        if (controller) {
            clients->release();
            return kIOReturnNotReady;
        }
        controller = client;
    }
    if (!controller) {
        clients->release();
        return kIOReturnNotReady;
    }

    auto result = OSDictionary::withCapacity(4);
    const bool published = result &&
        recordQuery(result, controller, QuerySupported, "SupportStatus", "SupportValue") &&
        recordQuery(result, controller, QueryEnabled, "EnabledStatus", "EnabledValue") &&
        setProperty(NativeResult, result);
    if (result)
        result->release();
    clients->release();
    return published ? kIOReturnSuccess : kIOReturnNoMemory;
}

void SurfaceRenoirGfxProbe::free() {
    if (access)
        IOLockFree(access);
    IOService::free();
}

UInt32 SurfaceRenoirGfxProbe::readStatus() {
    IOLockLock(access);
    UInt32 result = NoSample;
    if (gpu && gpu->configRead32(0) == Renoir) {
        const UInt16 command = gpu->configRead16(4);
        const UInt16 power = gpu->configRead16(pmCapability + 4);
        if (command != UINT16_MAX && (command & 2) && power != UINT16_MAX && !(power & 3)) {
            const auto address = bar->getVirtualAddress() + StatusOffset;
            const auto raw = *reinterpret_cast<const volatile UInt32 *>(address);
            if (raw != UINT32_MAX)
                result = (raw >> 1) & 3;
        }
    }
    IOLockUnlock(access);
    return result;
}

bool SurfaceRenoirGfxProbe::serializeStatus(void *target, void *, OSSerialize *serializer) {
    auto probe = static_cast<SurfaceRenoirGfxProbe *>(target);
    const auto state=probe->readStatus();
#ifdef SURFACE_GFXOFF_TRACE
    sampleGateTrial();
#endif
    auto value = OSNumber::withNumber(state, 32);
    if (!value)
        return false;
    const bool ok = value->serialize(serializer);
    value->release();
    return ok;
}
