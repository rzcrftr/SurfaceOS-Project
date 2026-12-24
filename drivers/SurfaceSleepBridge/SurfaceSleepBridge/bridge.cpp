#include <Headers/kern_api.hpp>
#include <Headers/plugin_start.hpp>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>

namespace {
// XNU 11417.140.69: kPowerEventPolicyStimulus, kStimulusDemandSystemSleep.
// Called synchronously by privateSleepSystem before the PM workloop is queued.
using Submit = bool (*)(void *, UInt32, void *, UInt64);
Submit original;
bool installed;
UInt64 lease, passUntil, requests;
task_t passTask;
UInt64 deadline(unsigned milliseconds) {
    UInt64 time;
    clock_interval_to_deadline(milliseconds, kMillisecondScale, &time);
    return time;
}
bool submit(void *queue, UInt32 event, void *stimulus, UInt64 reason) {
    if (event == 8 && reinterpret_cast<uintptr_t>(stimulus) == 3 &&
        (reason == 101 || reason == 102 || reason == 103) &&
        mach_absolute_time() < __atomic_load_n(&lease, __ATOMIC_ACQUIRE)) {
        if (reason == 103 && current_task() == __atomic_load_n(&passTask, __ATOMIC_ACQUIRE) &&
            mach_absolute_time() < __atomic_exchange_n(&passUntil, 0, __ATOMIC_ACQ_REL))
            return original(queue, event, stimulus, reason);
        __atomic_add_fetch(&requests, 1, __ATOMIC_RELEASE);
        return true;
    }
    return original(queue, event, stimulus, reason);
}
void route(void *, KernelPatcher &patcher) {
    constexpr const char *symbol = "__ZN19IOPMPowerStateQueue16submitPowerEventEjPvy";
    auto target = patcher.solveSymbol(KernelPatcher::KernelID, symbol);
    // Only relocate the audited, position-independent prologue of this Intel build.
    const UInt8 expected[] = {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50,0x49,0x89,0xcf};
    if (target && !memcmp(reinterpret_cast<const void *>(target), expected, sizeof(expected))) {
        KernelPatcher::RouteRequest req {symbol, submit, original};
        installed = patcher.routeMultiple(KernelPatcher::KernelID, &req, 1);
    }
    patcher.clearError();
}
void start() { lilu.onPatcherLoadForce(route); }
IOReturn requestRenoirMinimum(IOService *bridge, bool enabled) {
    auto *matching = IOService::serviceMatching("SurfaceRenoirPower");
    if (!matching) return kIOReturnNoMemory;
    auto *controller = IOService::copyMatchingService(matching);
    matching->release();
    if (!controller) return kIOReturnNotReady;
    const auto *name = OSSymbol::withCString("SurfaceRenoirSoftSleep");
    const auto result = name ? controller->callPlatformFunction(name, false, bridge,
        enabled ? bridge : nullptr, nullptr, nullptr) : kIOReturnNoMemory;
    if (name) name->release();
    controller->release();
    return result;
}
}
class SurfaceSleepBridge : public IOService {
    OSDeclareDefaultStructors(SurfaceSleepBridge)
    bool start(IOService *p) override {
        if (!ADDPR(startSuccess) || !IOService::start(p)) return false;
        registerService();
        return true;
    }
};
OSDefineMetaClassAndStructors(SurfaceSleepBridge, IOService)

class SurfaceSleepClient : public IOUserClient {
    OSDeclareDefaultStructors(SurfaceSleepClient)
    bool claimed = false;
    bool minimumRequested = false;
    bool initWithTask(task_t task, void *token, UInt32 type, OSDictionary *props) override {
        return !type && clientHasPrivilege(task, kIOClientPrivilegeLocalUser) == kIOReturnSuccess &&
               IOUserClient::initWithTask(task, token, type, props);
    }
    bool start(IOService *p) override {
        if (!IOUserClient::start(p)) return false;
        claimed = p->open(this);
        return claimed;
    }
    void stop(IOService *p) override {
        if (claimed) {
            if (minimumRequested)
                requestRenoirMinimum(p, false);
            __atomic_store_n(&lease, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&passUntil, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&passTask, TASK_NULL, __ATOMIC_RELEASE);
            p->close(this);
            claimed = false;
        }
        IOUserClient::stop(p);
    }
    IOReturn clientClose() override { terminate(); return kIOReturnSuccess; }
    IOReturn externalMethod(uint32_t sel, IOExternalMethodArguments *a, IOExternalMethodDispatch *,
                            OSObject *, void *) override {
        if (!installed || !claimed || isInactive()) return kIOReturnNotReady;
        if (a->scalarInputCount || a->structureInputSize || a->structureOutputSize)
            return kIOReturnBadArgument;
        if (sel == 0 && a->scalarOutputCount == 1) {
            __atomic_store_n(&lease, deadline(15000), __ATOMIC_RELEASE);
            a->scalarOutput[0] = __atomic_load_n(&requests, __ATOMIC_ACQUIRE);
            return kIOReturnSuccess;
        }
        if (sel == 1 && !a->scalarOutputCount) {
            __atomic_store_n(&passTask, current_task(), __ATOMIC_RELEASE);
            __atomic_store_n(&passUntil, deadline(2000), __ATOMIC_RELEASE);
            return kIOReturnSuccess;
        }
        if ((sel == 2 || sel == 3) && !a->scalarOutputCount) {
            if (sel == 2 && mach_absolute_time() >= __atomic_load_n(&lease, __ATOMIC_ACQUIRE))
                return kIOReturnNotReady;
            const auto result = requestRenoirMinimum(getProvider(), sel == 2);
            if (result == kIOReturnSuccess)
                minimumRequested = sel == 2;
            return result;
        }
        return kIOReturnBadArgument;
    }
};
OSDefineMetaClassAndStructors(SurfaceSleepClient, IOUserClient)
PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME), parseModuleVersion(xStringify(MODULE_VERSION)), LiluAPI::AllowNormal,
    nullptr, 0, nullptr, 0, nullptr, 0, KernelVersion::Sequoia, KernelVersion::Sequoia, start
};
