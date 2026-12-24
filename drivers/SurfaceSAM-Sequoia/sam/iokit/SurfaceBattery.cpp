#include "SurfaceBattery.h"
#include <IOKit/pwr_mgt/IOPMPowerSource.h>

class SurfaceBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(SurfaceBattery)
    void field(const char *name, OSObject *value) {
        const OSSymbol *key = OSSymbol::withCString(name);
        if (!key) return;
        if (value) setPSProperty(key, value);
        else if (properties->getObject(key)) {
            properties->removeObject(key);
            removeProperty(key);
            settingsChangedSinceUpdate = true;
        }
        key->release();
    }
    void number(const char *name, uint32_t value) {
        OSNumber *n = value == SurfaceGauge::unknown ? nullptr : OSNumber::withNumber(value,32);
        field(name,n);
        if (n) n->release();
    }
    void text(const char *name, const char *value) {
        const OSSymbol *sym = value && *value ? OSSymbol::withCString(value) : nullptr;
        field(name,const_cast<OSSymbol *>(sym));
        if (sym) sym->release();
    }
    void signedReading(const char *name, uint32_t magnitude, int direction) {
        if (magnitude > INT32_MAX || (!direction && magnitude)) { field(name,nullptr); return; }
        int value = int(magnitude) * direction;
        OSNumber *n = OSNumber::withNumber(static_cast<uint64_t>(int64_t(value)),64);
        field(name,n);
        if (n) n->release();
    }
public:
    void publish(bool present, bool external, const SurfaceGauge::Info &i,
                 const SurfaceGauge::Status &s, uint32_t current, uint32_t full) {
        using SurfaceGauge::unknown;
        const bool charging = present && external && s.direction()==1;
        const bool critical = present && (s.state & 4);
        setBatteryInstalled(present);
        setExternalConnected(external);
        setIsCharging(charging);
        setAtCriticalLevel(critical);
        setAtWarnLevel(critical || (present && i.warning!=unknown && s.remaining<=i.warning));
        setCurrentCapacity(current);
        setMaxCapacity(full);
        setTimeRemaining(present ? s.minutes(i,external) : -1);
        field("FullyCharged",present && external && !(s.state&3) && s.remaining>=i.full ?
              kOSBooleanTrue : kOSBooleanFalse);
        number("Voltage",present && s.mv ? s.mv : unknown);
        const int direction = charging ? 1 : s.direction()==-1 ? -1 : 0;
        signedReading("Amperage",present ? s.current(i) : unknown,direction);
        signedReading("InstantAmperage",present ? s.current(i) : unknown,direction);
        signedReading("SurfaceBatteryPowerMilliwatts",present ? s.power(i) : unknown,direction);
        number("DesignCapacity",present && i.design ? i.charge(i.design) : unknown);
        number("DesignVoltage",present && i.designMV ? i.designMV : unknown);
        number("CycleCount",present ? i.cycles : unknown);
        text("Manufacturer",present ? i.manufacturer : nullptr);
        text("DeviceName",present ? i.model : nullptr);
        text("Model",present ? i.model : nullptr);
        text("Serial",present ? i.serial : nullptr);
        text("BatterySerialNumber",present ? i.serial : nullptr);
        text("BatteryType",present ? i.chemistry : nullptr);
        updateStatus();
    }
};
OSDefineMetaClassAndStructors(SurfaceBattery, IOPMPowerSource)

// MSHW0110 routes CAT BAT reads to target 1, instance 1.
// STA, BIX, BST and PSRC layouts are documented by Linux surface_battery and surface_charger.
static constexpr uint8_t batteryCommands[] = {0x01, 0x02, 0x03, 0x0d};
static constexpr uint8_t batteryLengths[] = {4, 119, 16, 4};
static constexpr uint32_t pollInterval = 5000;
static constexpr uint32_t infoInterval = 300000;
static constexpr uint32_t queueRetryInterval = 100;
static constexpr uint32_t batteryUnknown = UINT32_MAX;

static uint32_t batteryLE32(const uint8_t *data) {
    return uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
           (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
}

void SurfaceBatteryMonitor::reset(IOService &owner) {
    nextPoll = {};
    infoRefresh = {};
    batteryRead = 0;
    batteryPending = false;
    batteryPresent = false;
    owner.setProperty("SurfaceSAM-BatteryLive", false);
    if (battery) {
        battery->terminate();
        battery->release();
        battery = nullptr;
    }
}

void SurfaceBatteryMonitor::poll(IOService &owner, ssh_transport &transport, uint64_t now) {
    if (batteryPending) {
        ssh_result result;
        if (!ssh_session_take_result_for(&transport.session, batteryToken, &result))
            return;
        batteryPending = false;
        const uint8_t completedRead = batteryRead;
        bool valid = result.status == SSH_RESULT_OK && result.length == batteryLengths[batteryRead];
        if (valid) {
            const uint8_t *data = result.data;
            switch (batteryRead) {
            case 0: // _STA
                valid = batteryLE32(data) != batteryUnknown;
                batteryPresent = (batteryLE32(data) & 0x10) != 0;
                batteryRead = batteryPresent ? 1 : 3;
                if (valid && !batteryPresent) infoRefresh = {now, pollInterval};
                break;
            case 1: // _BIX revision 0
                valid = info.decode(data);
                if (valid) infoRefresh = {now, infoInterval};
                batteryRead = 2;
                break;
            case 2: // _BST
                valid = status.decode(data);
                batteryRead = 3;
                break;
            case 3: { // _PSRC
                uint32_t source = batteryLE32(data);
                uint64_t full = 0, remaining = 0;
                if (batteryPresent) {
                    full = info.charge(info.full);
                    remaining = info.charge(status.remaining);
                    if (remaining == SurfaceGauge::unknown) { valid = false; break; }
                    if (remaining > full) remaining = full;
                }
                // IOPMPowerSource computes percentage with a 32-bit numerator.
                valid = source != batteryUnknown && (!batteryPresent || (full && full <= UINT32_MAX / 100));
                if (!valid) break;
                bool external = source != 0;
                bool publishNew = battery == nullptr;
                if (publishNew) {
                    battery = new SurfaceBattery;
                    if (!battery || !battery->init() || !battery->attach(&owner)) {
                        if (battery) battery->release();
                        battery = nullptr;
                        valid = false;
                        break;
                    }
                }
                battery->publish(batteryPresent, external, info, status,
                                 static_cast<uint32_t>(remaining), static_cast<uint32_t>(full));
                if (publishNew) battery->registerService();
                owner.setProperty("SurfaceSAM-BatteryLive", true);
                batteryRead = batteryPresent ? 2 : 3;
                nextPoll = {now, pollInterval};
                return;
            }
            }
        }
        if (!valid) {
            // Keep the registered power source and its last complete sample.
            // A timeout does not indicate that the battery or adapter was removed.
            owner.setProperty("SurfaceSAM-BatteryLive", false);
            owner.setProperty("SurfaceSAM-BatteryFailedCommand", batteryCommands[completedRead], 8);
            owner.setProperty("SurfaceSAM-BatteryLastResult", static_cast<uint32_t>(result.status), 32);
            batteryRead = 0;
            infoRefresh = {};
            nextPoll = {now, pollInterval};
            return;
        }
    }
    if (nextPoll.remaining(now)) return;
    if (nextPoll.interval && batteryRead >= 2 && !infoRefresh.remaining(now)) batteryRead = 0;
    if (transport.session.pending_count) {
        nextPoll = {now, queueRetryInterval};
        return;
    }
    ssh_request_spec request = {};
    request.token = batteryToken;
    request.category = 2;
    request.target = request.instance = 1;
    request.command = batteryCommands[batteryRead];
    request.expect_response = 1;
    request.response_min = request.response_max = batteryLengths[batteryRead];
    batteryPending = ssh_transport_submit(&transport, &request, now) != 0;
    nextPoll = {now, batteryPending ? 0u : queueRetryInterval};
}
