#include <kern/clock.h>
#include <mach/mach_time.h>
#include "RenoirPolicy.hpp"

#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <i386/proc_reg.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <string.h>

using WriteMSR = int (*)(uint32_t, uint32_t, uint32_t);
extern WriteMSR renoirSafeWriter();
extern "C" int cpu_number(void);
extern "C" void mp_rendezvous_no_intrs(void (*action)(void *), void *argument);

namespace {

using renoir::Profile;
using renoir::RequestMode;
using renoir::Settings;

constexpr unsigned cpuCount = 16;
constexpr unsigned capacity = 32;
constexpr uint32_t aperfMSR = 0xe8;
constexpr uint32_t mperfMSR = 0xe7;
constexpr uint32_t pstateStatusMSR = 0xc0010293;

bool readMSR(uint32_t msr, uint64_t &value) {
    uint32_t low, high;
    if (rdmsr_carefully(msr, &low, &high))
        return false;
    value = (uint64_t(high) << 32) | low;
    return true;
}

bool readSettings(Settings &state) {
    return readMSR(renoir::requestMSR, state.request) &&
        readMSR(renoir::enableMSR, state.enabled) &&
        readMSR(renoir::hwcrMSR, state.hwcr);
}

bool updateMSR(uint32_t msr, uint64_t mask, uint64_t desired) {
    const auto write = renoirSafeWriter();
    uint64_t current;
    if (!write || !readMSR(msr, current))
        return false;
    const auto next = (current & ~mask) | (desired & mask);
    return next == current ||
        (!write(msr, uint32_t(next), uint32_t(next >> 32)) &&
         readMSR(msr, current) && (current & mask) == (next & mask));
}

void cpuid(uint32_t leaf, uint32_t &a, uint32_t &b, uint32_t &c, uint32_t &d) {
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(0));
}

bool isRenoir() {
    uint32_t a, b, c, d;
    cpuid(0, a, b, c, d);
    if (b != 0x68747541 || d != 0x69746e65 || c != 0x444d4163)
        return false;
    cpuid(1, a, b, c, d);
    if (a != 0x00860f01 || !(d & (1U << 5)))
        return false;
    cpuid(0x80000000, a, b, c, d);
    if (a < 0x80000008)
        return false;
    cpuid(0x80000007, a, b, c, d);
    constexpr uint32_t required = (1U << 7) | (1U << 9) | (1U << 10);
    if ((d & required) != required)
        return false;
    cpuid(0x80000008, a, b, c, d);
    return (b & (1U << 1)) != 0;
}

bool integerEquals(OSArray *objects, unsigned index, uint32_t wanted) {
    auto *number = OSDynamicCast(OSNumber, objects->getObject(index));
    return number && number->unsigned64BitValue() == wanted;
}

bool isMSR(OSArray *objects, unsigned index, uint32_t msr, uint8_t width, uint8_t offset) {
    auto *data = OSDynamicCast(OSData, objects->getObject(index));
    if (!data || data->getLength() != 17)
        return false;
    const auto *bytes = static_cast<const uint8_t *>(data->getBytesNoCopy());
    uint64_t address;
    memcpy(&address, bytes + 7, sizeof(address));
    return bytes[0] == 0x82 && bytes[1] == 12 && bytes[2] == 0 &&
        bytes[3] == 0x7f && bytes[4] == width && bytes[5] == offset &&
        bytes[6] == 4 && address == msr && bytes[15] == 0x79;
}

IOReturn checkCPC(IOACPIPlatformDevice *cpu, unsigned &badIndex) {
    // ACPI _CPC revision 3 includes the optional Guaranteed Performance
    // descriptor at index 6 even when the firmware marks it unsupported.
    struct RegisterField {
        unsigned index;
        uint32_t msr;
        uint8_t width;
        uint8_t offset;
    };
    static constexpr RegisterField fields[] = {
        {2, renoir::capabilityMSR, 8, 24},   // Highest
        {3, renoir::capabilityMSR, 8, 16},   // Nominal
        {4, renoir::capabilityMSR, 8, 8},    // Lowest nonlinear
        {5, renoir::capabilityMSR, 8, 0},    // Lowest
        {7, renoir::requestMSR, 8, 16},     // Desired
        {8, renoir::requestMSR, 8, 8},      // Minimum
        {9, renoir::requestMSR, 8, 0},      // Maximum
        {13, mperfMSR, 64, 0},               // Reference counter
        {14, aperfMSR, 64, 0},               // Delivered counter
        {16, renoir::enableMSR, 1, 0},      // CPPC enable
        {19, renoir::requestMSR, 8, 24},    // EPP
    };
    OSObject *value = nullptr;
    auto status = cpu->evaluateObject("_CPC", &value);
    auto *objects = OSDynamicCast(OSArray, value);
    badIndex = UINT32_MAX;
    if (status == kIOReturnSuccess) {
        if (!objects || objects->getCount() != 23) {
            status = kIOReturnBadArgument;
        } else {
            const unsigned indices[] = {0, 1, 17, 21, 22};
            const uint32_t expected[] = {23, 3, 1, 400, 2000};
            for (unsigned i = 0; i < sizeof(indices) / sizeof(indices[0]); ++i) {
                if (!integerEquals(objects, indices[i], expected[i])) {
                    badIndex = indices[i];
                    break;
                }
            }
            if (badIndex == UINT32_MAX) {
                for (const auto &field : fields) {
                    if (!isMSR(objects, field.index, field.msr, field.width, field.offset)) {
                        badIndex = field.index;
                        break;
                    }
                }
            }
            if (badIndex != UINT32_MAX)
                status = kIOReturnUnsupported;
        }
    }
    if (value)
        value->release();
    return status;
}

bool compatibleFirmware(IOService *service, IOService *provider) {
    const auto *plane = IORegistryEntry::getPlane("IOACPIPlane");
    auto *parent = plane ? provider->getParentEntry(plane) : nullptr;
    if (!parent || strcmp(parent->getName(plane), "PLTF"))
        return false;
    auto *children = parent->getChildIterator(plane);
    if (!children)
        return false;
    unsigned count = 0;
    while (auto *child = children->getNextObject()) {
        auto *entry = OSDynamicCast(IOACPIPlatformDevice, child);
        if (!entry)
            continue;
        unsigned badIndex;
        const auto result = checkCPC(entry, badIndex);
        if (result != kIOReturnSuccess) {
            service->setProperty("SurfaceCPPCFirmwareNode", entry->getName(plane));
            service->setProperty("SurfaceCPPCFirmwareIOReturn", uint32_t(result), 32);
            if (badIndex != UINT32_MAX)
                service->setProperty("SurfaceCPPCFirmwareField", badIndex, 32);
            break;
        }
        ++count;
    }
    children->release();
    service->setProperty("SurfaceCPPCFirmwareCPUs", count, 32);
    return count == cpuCount;
}

// The field order is also the version-1 IORegistry snapshot format.
struct Sample {
    uint64_t capability;
    Settings settings;
    uint64_t aperf;
    uint64_t mperf;
    uint64_t tsc;
    uint64_t pstate;
    uint64_t seen;
};
static_assert(sizeof(Sample) == 9 * sizeof(uint64_t));

enum class Phase { Read, Observe, DisableBoost, Request, Enable, RestoreBoost, Verify };
struct Transaction {
    Phase phase;
    bool ok[capacity];
    bool participant[capacity];
    Sample samples[capacity];
    Settings target[capacity];
};

void onCPU(void *argument) {
    auto &tx = *static_cast<Transaction *>(argument);
    const auto index = static_cast<unsigned>(cpu_number());
    if (index >= capacity)
        return;
    auto &sample = tx.samples[index];
    const auto &settings = tx.target[index];

    if (tx.phase != Phase::Read && tx.phase != Phase::Observe && !tx.participant[index])
        return;

    switch (tx.phase) {
    case Phase::Read:
    case Phase::Observe:
        sample.seen = 1;
        tx.ok[index] = isRenoir() && readMSR(renoir::capabilityMSR, sample.capability) &&
            readSettings(sample.settings);
        if (tx.ok[index] && tx.phase == Phase::Observe) {
            tx.ok[index] = readMSR(mperfMSR, sample.mperf) &&
                readMSR(aperfMSR, sample.aperf) &&
                readMSR(pstateStatusMSR, sample.pstate);
            sample.tsc = rdtsc64();
        }
        break;
    case Phase::DisableBoost:
        tx.ok[index] = updateMSR(renoir::hwcrMSR, renoir::boostDisabled, renoir::boostDisabled);
        break;
    case Phase::Request:
        tx.ok[index] = updateMSR(renoir::requestMSR, renoir::requestFields, settings.request);
        break;
    case Phase::Enable:
        tx.ok[index] = updateMSR(renoir::enableMSR, 1, settings.enabled);
        break;
    case Phase::RestoreBoost:
        tx.ok[index] = updateMSR(renoir::hwcrMSR, renoir::hwcrOwned, settings.hwcr);
        break;
    case Phase::Verify: {
        Settings actual;
        tx.ok[index] = readSettings(actual) &&
            ((actual.request ^ settings.request) & renoir::requestFields) == 0 &&
            ((actual.enabled ^ settings.enabled) & 1) == 0 &&
            ((actual.hwcr ^ settings.hwcr) & renoir::hwcrOwned) == 0;
        break;
    }
    }
}

bool run(Transaction &tx, Phase phase) {
    tx.phase = phase;
    memset(tx.ok, 0, sizeof(tx.ok));
    mp_rendezvous_no_intrs(onCPU, &tx);
    unsigned completed = 0;
    for (const auto ok : tx.ok)
        completed += ok;
    return completed == cpuCount;
}

bool writeSettings(Transaction &tx, bool restoring) {
    if (!restoring &&
        (!run(tx, Phase::DisableBoost) || !run(tx, Phase::Request) || !run(tx, Phase::Enable)))
        return false;
    if (restoring) {
        const bool request = run(tx, Phase::Request);
        const bool enabled = run(tx, Phase::Enable);
        return request && enabled && run(tx, Phase::RestoreBoost) && run(tx, Phase::Verify);
    }
    return run(tx, Phase::RestoreBoost) && run(tx, Phase::Verify);
}

} // namespace

class SurfaceRenoirPower final : public IOService {
    OSDeclareDefaultStructors(SurfaceRenoirPower)

    IOLock *lock {nullptr};
    IOLock *sourceLock {nullptr};
    thread_call_t worker {nullptr};
    thread_call_t trialTimer {nullptr};
    uint64_t trialDeadline {0};
    uint64_t softSleepDeadline {0};
    IONotifier *published {nullptr};
    IONotifier *resolved {nullptr};
    IONotifier *telemetryPublished {nullptr};
    IONotifier *batteryInterest {nullptr};
    IOService *battery {nullptr};
    Transaction transaction {};
    Settings firmware[capacity] {};
    Settings previous[capacity] {};
    bool topology[capacity] {};
    bool control {false};
    bool firmwareSaved {false};
    bool modified {false};
    bool active {false};
    bool fault {false};
    bool suspended {false};
    bool stopping {false};
    bool batteryRemoved {false};
    bool acceptingSource {true};
    bool externalReported {false};
    bool pmStarted {false};
    bool lowPowerMode {false};
    Profile profile {Profile::Battery};

    bool sample();
    void initializePolicy(IOService *provider);
    bool apply(Profile next, RequestMode mode = RequestMode::Dynamic);
    IOReturn setMinimumTrial(bool begin);
    IOReturn setSoftSleepMinimum(bool enabled);
    static void trialExpired(thread_call_param_t target, thread_call_param_t);
    bool restore(const Settings (&saved)[capacity]);
    void deactivate();
    void releaseResources();
    void readSourceLocked();
    static void update(thread_call_param_t target, thread_call_param_t);
    static bool batteryPublished(void *target, void *, IOService *service, IONotifier *);
    static bool writerResolved(void *target, void *, IOService *, IONotifier *);
    static bool hasCompatibleTelemetry();
    static IOReturn batteryChanged(void *target, void *, UInt32 message,
                                   IOService *, void *, vm_size_t);

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn setPowerState(unsigned long state, IOService *device) override;
    void systemWillShutdown(IOOptionBits specifier) override;
    IOReturn setProperties(OSObject *properties) override;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait,
                                  void *one, void *two, void *three, void *four) override;
};

OSDefineMetaClassAndStructors(SurfaceRenoirPower, IOService)

IOService *SurfaceRenoirPower::probe(IOService *provider, SInt32 *score) {
    const auto *plane = IORegistryEntry::getPlane("IOACPIPlane");
    if (!plane || strcmp(provider->getName(plane), "C000") || !isRenoir())
        return nullptr;
    return IOService::probe(provider, score);
}

bool SurfaceRenoirPower::sample() {
    memset(transaction.samples, 0, sizeof(transaction.samples));
    const bool ok = run(transaction, Phase::Observe);
    auto *data = ok ? OSData::withBytes(transaction.samples, sizeof(transaction.samples)) : nullptr;
    bool samplePublished = false;
    if (data) {
        samplePublished = setProperty("SurfaceCPPCSampleV1", data);
        data->release();
    }
    if (samplePublished && setProperty("SurfaceCPPCSampleComplete", true))
        return true;

    removeProperty("SurfaceCPPCSampleV1");
    setProperty("SurfaceCPPCSampleComplete", false);
    return false;
}

bool SurfaceRenoirPower::restore(const Settings (&saved)[capacity]) {
    memcpy(transaction.target, saved, sizeof(transaction.target));
    return writeSettings(transaction, true);
}

bool SurfaceRenoirPower::apply(Profile next, RequestMode mode) {
    memset(transaction.samples, 0, sizeof(transaction.samples));
    if (!run(transaction, Phase::Read)) {
        setProperty("SurfaceCPPCStatus", "RegisterReadFailed");
        return false;
    }

    for (unsigned cpu = 0; cpu < capacity; ++cpu) {
        const auto &current = transaction.samples[cpu];
        if (bool(current.seen) != topology[cpu]) {
            setProperty("SurfaceCPPCStatus", "TopologyChanged");
            return false;
        }
        if (!current.seen)
            continue;
        previous[cpu] = current.settings;
        auto &target = transaction.target[cpu];
        target = current.settings;
        const auto capabilities = renoir::Capabilities::decode(current.capability);
        if (!renoir::profileRequest(capabilities, firmware[cpu], next,
                                    current.settings.request, target.request, mode, lowPowerMode)) {
            setProperty("SurfaceCPPCStatus", "FirmwareBoundsIncompatible");
            return false;
        }
        target.enabled |= 1;
        const auto boost = renoir::suppressBoost(next, mode, lowPowerMode)
            ? renoir::boostDisabled : firmware[cpu].hwcr;
        target.hwcr = (target.hwcr & ~renoir::boostDisabled) |
            (boost & renoir::boostDisabled) | renoir::instructionCounter;
    }

    const bool previouslyModified = modified;
    modified = true;
    if (!writeSettings(transaction, false)) {
        const bool rolledBack = restore(previous);
        modified = previouslyModified || !rolledBack;
        setProperty("SurfaceCPPCStatus", rolledBack ? "WriteFailedRollbackOK" : "WriteFailedRollbackFailed");
        return false;
    }

    profile = next;
    active = true;
    const char *status = next == Profile::Battery ? "BatteryNominal" : "ACAutonomous";
    if (mode == RequestMode::MinimumTrial)
        status = "BatteryMinimumTrial";
    else if (mode == RequestMode::SoftSleep)
        status = "SoftSleepMinimum";
    else if (lowPowerMode)
        status = "LowPowerModeNominal";
    setProperty("SurfaceCPPCStatus", status);
    setProperty("SurfaceCPPCAppliedLowPowerMode", lowPowerMode);
    return true;
}

bool SurfaceRenoirPower::start(IOService *provider) {
    if (!IOService::start(provider))
        return false;
    initializePolicy(provider);
    registerService();
    return true;
}

void SurfaceRenoirPower::initializePolicy(IOService *provider) {
    setProperty("SurfaceCPPCStatus", "FirmwareCheckFailed");

    if (!compatibleFirmware(this, provider))
        return;

    lock = IOLockAlloc();
    if (!lock) {
        setProperty("SurfaceCPPCStatus", "AllocationFailed");
        return;
    }

    control = getProperty("SurfaceCPPCControl") == kOSBooleanTrue;
    IOLockLock(lock);
    const bool observed = sample();
    for (unsigned cpu = 0; cpu < capacity; ++cpu) {
        topology[cpu] = transaction.participant[cpu] = transaction.samples[cpu].seen;
        firmware[cpu] = transaction.samples[cpu].settings;
    }
    firmwareSaved = observed;
    setProperty("SurfaceCPPCStatus", observed ? "ReadOnly" : "RegisterProbeIncomplete");
    IOLockUnlock(lock);
    if (!control || !observed)
        return;

    sourceLock = IOLockAlloc();
    worker = thread_call_allocate(update, this);
    trialTimer = thread_call_allocate(trialExpired, this);
    auto *matching = serviceMatching("SurfaceBattery");
    auto *resource = resourceMatching("SurfaceRenoirPowerMSRLookup");
    auto *telemetry = serviceMatching("AMDRyzenCPUPowerManagement");
    auto *root = getPMRootDomain();
    if (!sourceLock || !worker || !trialTimer || !matching || !resource || !telemetry || !root) {
        if (matching)
            matching->release();
        if (resource)
            resource->release();
        if (telemetry)
            telemetry->release();
        setProperty("SurfaceCPPCStatus", "SourceSetupFailed");
        return;
    }

    static IOPMPowerState states[] = {
        {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
        {1, kIOPMDeviceUsable, 0, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0},
    };
    PMinit();
    pmStarted = true;
    const auto pmResult = registerPowerDriver(this, states, 2);
    if (pmResult != kIOReturnSuccess) {
        matching->release();
        resource->release();
        telemetry->release();
        setProperty("SurfaceCPPCStatus", "PowerTreeSetupFailed");
        return;
    }
    root->joinPMtree(this);
    changePowerStateTo(1);

    setProperty("SurfaceCPPCStatus", "WaitingForWriteResolver");
    setProperty("SurfaceCPPCSource", "BatteryOrUnknown");
    published = addMatchingNotification(gIOFirstPublishNotification, matching, batteryPublished, this);
    matching->release();
    if (!published)
        setProperty("SurfaceCPPCSource", "NotificationUnavailable");
    resolved = addMatchingNotification(gIOMatchedNotification, resource, writerResolved, this);
    resource->release();
    telemetryPublished = addMatchingNotification(gIOFirstPublishNotification, telemetry, writerResolved, this);
    telemetry->release();
    if (renoirSafeWriter())
        thread_call_enter(worker);
}

bool SurfaceRenoirPower::writerResolved(void *target, void *, IOService *, IONotifier *) {
    auto *self = static_cast<SurfaceRenoirPower *>(target);
    IOLockLock(self->sourceLock);
    if (self->acceptingSource)
        thread_call_enter(self->worker);
    IOLockUnlock(self->sourceLock);
    return true;
}

void SurfaceRenoirPower::readSourceLocked() {
    auto *value = battery && !batteryRemoved ? battery->copyProperty("ExternalConnected") : nullptr;
    const bool connected = value == kOSBooleanTrue;
    if (value)
        value->release();
    if (connected != externalReported) {
        externalReported = connected;
        thread_call_enter(worker);
    }
}

bool SurfaceRenoirPower::batteryPublished(void *target, void *, IOService *service, IONotifier *) {
    auto *self = static_cast<SurfaceRenoirPower *>(target);
    auto *interest = service->registerInterest(gIOGeneralInterest, batteryChanged, self);
    if (!interest)
        return true;
    IOService *retired = nullptr;
    IONotifier *retiredInterest = nullptr;
    IOLockLock(self->sourceLock);
    if (self->acceptingSource && !service->isInactive() &&
        (!self->battery || self->batteryRemoved || self->battery->isInactive())) {
        retired = self->battery;
        retiredInterest = self->batteryInterest;
        service->retain();
        self->battery = service;
        self->batteryInterest = interest;
        self->batteryRemoved = false;
        interest = nullptr;
        self->readSourceLocked();
    }
    IOLockUnlock(self->sourceLock);
    // A callback from the retired provider may need sourceLock before it exits.
    if (retiredInterest)
        retiredInterest->remove();
    if (retired)
        retired->release();
    if (interest)
        interest->remove();
    return true;
}

IOReturn SurfaceRenoirPower::batteryChanged(void *target, void *, UInt32 message,
                                           IOService *provider, void *, vm_size_t) {
    auto *self = static_cast<SurfaceRenoirPower *>(target);
    if (message != kIOPMMessageBatteryStatusHasChanged && message != kIOMessageServiceIsTerminated)
        return kIOReturnSuccess;
    IOLockLock(self->sourceLock);
    if (self->acceptingSource && self->battery == provider) {
        if (message == kIOMessageServiceIsTerminated)
            self->batteryRemoved = true;
        self->readSourceLocked();
    }
    IOLockUnlock(self->sourceLock);
    return kIOReturnSuccess;
}

bool SurfaceRenoirPower::hasCompatibleTelemetry() {
    auto *matching = serviceMatching("AMDRyzenCPUPowerManagement");
    if (!matching)
        return false;
    auto *service = copyMatchingService(matching);
    matching->release();
    if (!service)
        return false;
    auto *owner = service->copyProperty("SurfaceCPPCOwnsPerformance");
    const bool compatible = owner == kOSBooleanTrue;
    if (owner)
        owner->release();
    service->release();
    return compatible;
}

void SurfaceRenoirPower::update(thread_call_param_t target, thread_call_param_t) {
    auto *self = static_cast<SurfaceRenoirPower *>(target);
    IOLockLock(self->lock);
    if (self->stopping || self->suspended || self->fault) {
        IOLockUnlock(self->lock);
        return;
    }
    if (!renoirSafeWriter()) {
        self->setProperty("SurfaceCPPCStatus", "WriteSymbolUnavailable");
        IOLockUnlock(self->lock);
        return;
    }
    if (!self->active && !hasCompatibleTelemetry()) {
        self->setProperty("SurfaceCPPCStatus", "WaitingForGuardedTelemetry");
        IOLockUnlock(self->lock);
        return;
    }
    if (!self->active && !self->apply(Profile::Battery)) {
        self->fault = true;
        IOLockUnlock(self->lock);
        return;
    }
    IOLockLock(self->sourceLock);
    const auto next = self->externalReported ? Profile::AC : Profile::Battery;
    IOLockUnlock(self->sourceLock);
    if (next == Profile::AC && self->trialDeadline) {
        self->trialDeadline = 0;
        thread_call_cancel(self->trialTimer);
    }
    if (!self->active || self->profile != next) {
        self->setProperty("SurfaceCPPCSource", next == Profile::AC ? "AC" : "BatteryOrUnknown");
        if (!self->apply(next, self->softSleepDeadline ? RequestMode::SoftSleep : RequestMode::Dynamic)) {
            self->fault = true;
            if (next == Profile::Battery && self->active) {
                const bool disabled = run(self->transaction, Phase::DisableBoost);
                self->setProperty("SurfaceCPPCFaultBoostSuppressed", disabled);
            }
        }
    }
    IOLockUnlock(self->lock);
}

IOReturn SurfaceRenoirPower::setPowerState(unsigned long state, IOService *) {
    IOLockLock(lock);
    if (state == 0 && (trialDeadline || softSleepDeadline)) {
        trialDeadline = softSleepDeadline = 0;
        thread_call_cancel(trialTimer);
        if (!apply(Profile::Battery))
            fault = true;
    }
    const bool waking = suspended && state != 0;
    suspended = state == 0;
    if (waking && active && !stopping && !fault) {
        // The source cached before sleep can be stale after a charger change.
        IOLockLock(sourceLock);
        externalReported = false;
        IOLockUnlock(sourceLock);
        setProperty("SurfaceCPPCSource", "BatteryOrUnknown");
        if (!apply(Profile::Battery)) {
            fault = true;
            const bool disabled = run(transaction, Phase::DisableBoost);
            setProperty("SurfaceCPPCFaultBoostSuppressed", disabled);
        }
        // The next SurfaceBattery notification will select AC if it is connected.
    }
    IOLockUnlock(lock);
    return IOPMAckImplied;
}

void SurfaceRenoirPower::deactivate() {
    if (!lock)
        return;
    IOLockLock(lock);
    stopping = true;
    trialDeadline = softSleepDeadline = 0;
    if (sourceLock) {
        IOLockLock(sourceLock);
        acceptingSource = false;
        IOLockUnlock(sourceLock);
    }
    if (firmwareSaved && modified) {
        const bool restored = restore(firmware);
        setProperty("SurfaceCPPCStatus", restored ? "Restored" : "RestoreFailed");
        modified = !restored;
    }
    IOLockUnlock(lock);
}

void SurfaceRenoirPower::systemWillShutdown(IOOptionBits specifier) {
    deactivate();
    IOService::systemWillShutdown(specifier);
}

void SurfaceRenoirPower::releaseResources() {
    if (telemetryPublished) {
        telemetryPublished->remove();
        telemetryPublished = nullptr;
    }
    if (resolved) {
        resolved->remove();
        resolved = nullptr;
    }
    if (published) {
        published->remove();
        published = nullptr;
    }
    if (batteryInterest) {
        batteryInterest->remove();
        batteryInterest = nullptr;
    }
    if (pmStarted) {
        PMstop();
        pmStarted = false;
    }
    if (trialTimer) {
        thread_call_cancel_wait(trialTimer);
        thread_call_free(trialTimer);
        trialTimer = nullptr;
    }
    if (worker) {
        thread_call_cancel_wait(worker);
        thread_call_free(worker);
        worker = nullptr;
    }
    if (battery) {
        battery->release();
        battery = nullptr;
    }
}

void SurfaceRenoirPower::stop(IOService *provider) {
    deactivate();
    releaseResources();
    IOService::stop(provider);
}

void SurfaceRenoirPower::free() {
    if (sourceLock)
        IOLockFree(sourceLock);
    if (lock)
        IOLockFree(lock);
    IOService::free();
}

void SurfaceRenoirPower::trialExpired(thread_call_param_t target, thread_call_param_t) {
    auto *self = static_cast<SurfaceRenoirPower *>(target);
    IOLockLock(self->lock);
    const auto deadline = self->softSleepDeadline ? self->softSleepDeadline : self->trialDeadline;
    if (!self->stopping && deadline) {
        if (mach_absolute_time() < deadline) {
            thread_call_enter_delayed(self->trialTimer, deadline);
        } else {
            self->softSleepDeadline = self->trialDeadline = 0;
            if (!self->apply(self->profile))
                self->fault = true;
        }
    }
    IOLockUnlock(self->lock);
}

IOReturn SurfaceRenoirPower::setMinimumTrial(bool begin) {
    // Called with the policy lock held. Only this controller owns the request MSRs.
    if (!active || fault || !trialTimer || suspended || stopping)
        return kIOReturnNotReady;
    if (!begin) {
        if (!trialDeadline)
            return kIOReturnSuccess;
        if (!apply(Profile::Battery))
            return kIOReturnIOError;
        trialDeadline = 0;
        thread_call_cancel(trialTimer);
        return kIOReturnSuccess;
    }
    if (trialDeadline || softSleepDeadline)
        return kIOReturnBusy;
    IOLockLock(sourceLock);
    auto *external = battery && !batteryRemoved ? battery->copyProperty("ExternalConnected") : nullptr;
    const bool onBattery = external == kOSBooleanFalse && !externalReported;
    if (external)
        external->release();
    IOLockUnlock(sourceLock);
    if (profile != Profile::Battery || !onBattery)
        return kIOReturnNotReady;
    if (!apply(Profile::Battery, RequestMode::MinimumTrial))
        return kIOReturnIOError;
    clock_interval_to_deadline(90, NSEC_PER_SEC, &trialDeadline);
    thread_call_enter_delayed(trialTimer, trialDeadline);
    return kIOReturnSuccess;
}

IOReturn SurfaceRenoirPower::setSoftSleepMinimum(bool enabled) {
    if (!active || fault || !trialTimer || suspended || stopping)
        return kIOReturnNotReady;
    if (trialDeadline)
        return kIOReturnBusy;
    if (!enabled) {
        if (!softSleepDeadline)
            return kIOReturnSuccess;
        if (!apply(profile))
            return kIOReturnIOError;
        softSleepDeadline = 0;
        thread_call_cancel(trialTimer);
        return kIOReturnSuccess;
    }

    const bool first = !softSleepDeadline;
    clock_interval_to_deadline(20, NSEC_PER_SEC, &softSleepDeadline);
    if (first && !apply(profile, RequestMode::SoftSleep)) {
        softSleepDeadline = 0;
        return kIOReturnIOError;
    }
    thread_call_enter_delayed(trialTimer, softSleepDeadline);
    return kIOReturnSuccess;
}

IOReturn SurfaceRenoirPower::callPlatformFunction(const OSSymbol *name, bool wait,
                                                  void *one, void *two, void *three, void *four) {
    if (!name || !name->isEqualTo("SurfaceRenoirSoftSleep"))
        return IOService::callPlatformFunction(name, wait, one, two, three, four);
    // Only the existing exclusive, local SurfaceSleepBridge client can request this.
    if (!one || (two && two != one) || three || four)
        return kIOReturnNotPermitted;
    auto *matching = serviceMatching("SurfaceSleepBridge");
    if (!matching)
        return kIOReturnNoMemory;
    auto *bridge = copyMatchingService(matching);
    matching->release();
    const bool fromBridge = bridge && bridge == one;
    if (bridge)
        bridge->release();
    if (!fromBridge)
        return kIOReturnNotPermitted;
    if (!lock)
        return kIOReturnNotReady;
    IOLockLock(lock);
    const auto result = setSoftSleepMinimum(two != nullptr);
    IOLockUnlock(lock);
    return result;
}

IOReturn SurfaceRenoirPower::setProperties(OSObject *properties) {
    auto *dictionary = OSDynamicCast(OSDictionary, properties);
    if (!dictionary || dictionary->getCount() != 1)
        return kIOReturnUnsupported;
    const bool refresh = dictionary->getObject("SampleCPU") == kOSBooleanTrue;
    auto *trial = OSDynamicCast(OSBoolean, dictionary->getObject("MinimumTrial"));
    auto *mode = OSDynamicCast(OSBoolean, dictionary->getObject("SystemLowPowerMode"));
    if (!refresh && !trial && !mode)
        return kIOReturnUnsupported;
    const auto access = IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator);
    if (access != kIOReturnSuccess)
        return access;
    if (!lock)
        return kIOReturnNotReady;
    IOLockLock(lock);
    if (mode) {
        IOReturn result = kIOReturnSuccess;
        if (stopping || fault || !control || !worker) {
            result = kIOReturnNotReady;
        } else if (lowPowerMode != mode->isTrue()) {
            lowPowerMode = mode->isTrue();
            const auto request = softSleepDeadline ? RequestMode::SoftSleep :
                trialDeadline ? RequestMode::MinimumTrial : RequestMode::Dynamic;
            if (active && !suspended && !apply(profile, request)) {
                lowPowerMode = !lowPowerMode;
                result = kIOReturnIOError;
            }
        }
        IOLockUnlock(lock);
        return result;
    }
    const auto result = trial ? setMinimumTrial(trial->isTrue()) :
        (!stopping && !suspended && sample() ? kIOReturnSuccess : kIOReturnNotReady);
    IOLockUnlock(lock);
    return result;
}
