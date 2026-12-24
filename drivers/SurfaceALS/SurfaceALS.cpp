#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSNumber.h>

#include "SurfaceALSMessage.h"

class SurfaceALS : public IOService {
    OSDeclareDefaultStructors(SurfaceALS)
    IOService *controller = nullptr;
    IOMemoryMap *map = nullptr;
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *timer = nullptr;
    IOCommandGate *gate = nullptr;
    bool claimed = false, initialized = false, awake = true;
    bool readable = false;
    uint32_t publishedLux = UINT32_MAX;
    unsigned failures = 0;
    uint8_t savedEnable=0, savedTime=0, savedControl=0, savedGainExtension=0;
    bool savedSensor=false;
    volatile uint32_t *mmio = nullptr;
    struct ControllerState {
        uint32_t config, target, high, low, mask;
    };
    ControllerState savedController{};
    bool controllerRestorePending = false;

    static constexpr uint8_t IntegrationCycles = 28;
    static constexpr uint32_t IntegrationMicros = IntegrationCycles * 2780u;
    static constexpr uint32_t NominalGain = 64;
    // Typical photopic Y sensitivity. Surface cover-glass transmission
    // is not included in the sensor's published scale.
    static constexpr uint32_t LuxFactorMicros = 2980000u;

    enum Register : unsigned {
        Config=0x00, Target=0x04, Data=0x10, High=0x14, Low=0x18, Mask=0x30,
        Raw=0x34, ClearAbort=0x54, ClearStop=0x60, Enable=0x6c, Status=0x70,
        EnableStatus=0x9c, Component=0xfc
    };
    uint32_t read(Register reg) const { return mmio[reg/4]; }
    void write(Register reg, uint32_t value) { mmio[reg/4]=value; }
    bool waitFor(Register reg,uint32_t mask,uint32_t expected) const {
        for (unsigned i=0;i<100;i++) {
            if ((read(reg)&mask)==expected) return true;
            IODelay(10);
        }
        return false;
    }

    bool restoreController() {
        if (!controllerRestorePending) return true;
        if (!mmio || read(Component)!=0x44570140 || (read(EnableStatus)&1) || (read(Status)&1))
            return false;
        write(Config,savedController.config);
        write(Target,savedController.target);
        write(High,savedController.high);
        write(Low,savedController.low);
        write(Mask,savedController.mask);
        controllerRestorePending=false;
        return true;
    }

    bool transfer(uint8_t reg, uint8_t *bytes, unsigned count, bool receive) {
        // Keep the original snapshot if the previous disable took too long.
        if (!restoreController() || read(Component)!=0x44570140 ||
            (read(EnableStatus)&1) || (read(Status)&1))
            return false;
        savedController={read(Config),read(Target),read(High),read(Low),read(Mask)};
        controllerRestorePending=true;
        write(Mask,0);
        write(Config,0x63); // Master, standard speed, repeated START, slave disabled.
        write(Target,0x39);
        write(High,800);
        write(Low,800);
        (void)read(ClearAbort);
        (void)read(ClearStop);
        write(Enable,1);
        bool ok=waitFor(EnableStatus,1,1) && waitFor(Status,2,2);
        if (ok) write(Data,reg);
        for (unsigned i=0;ok && i<count;i++) {
            ok=waitFor(Status,2,2);
            if (ok) write(Data,(receive ? (0x100u|(i==0?0x400u:0u)) : bytes[i]) |
                                (i+1==count?0x200u:0u));
            if (ok && receive) {
                ok=waitFor(Status,8,8);
                if (ok) bytes[i]=static_cast<uint8_t>(read(Data));
            }
        }
        ok=ok && waitFor(Raw,0x200,0x200) && !(read(Raw)&0x40);
        (void)read(ClearStop);
        (void)read(ClearAbort);
        write(Enable,0);
        if (!waitFor(EnableStatus,1,0) || !restoreController()) return false;
        return ok;
    }
    bool get(uint8_t reg,uint8_t &value) { return transfer(reg,&value,1,true); }
    bool set(uint8_t reg,uint8_t value) { return transfer(reg,&value,1,false); }
    bool configure() {
        uint8_t product=0, control=0, enabled=0, gainExtension=0;
        if (!get(0x92,product)) return false;
        setProperty("SensorID",static_cast<unsigned long long>(product),8);
        if (product!=0xdc) return false;
        uint8_t revision=0;
        if (!get(0x91,revision)) return false;
        setProperty("SensorRevision",static_cast<unsigned long long>(revision),8);
        setProperty("SensorModel","ams TCS3430");
        if (!get(0x80,enabled) || !get(0x90,control) || !get(0x9f,gainExtension) ||
            (enabled&0x7c)) return false;
        if (!savedSensor) {
            if (!get(0x81,savedTime)) return false;
            savedEnable=enabled;
            savedControl=control;
            savedGainExtension=gainExtension;
            savedSensor=true;
        }
        // CFG1 AGAIN=3 and CFG2 HGAIN=0 select 64x gain.
        if (set(0x80,1)) {
            IOSleep(10);
            if (set(0x81,IntegrationCycles-1) &&
                set(0x90,static_cast<uint8_t>((control&8u)|3u)) &&
                set(0x9f,static_cast<uint8_t>(gainExtension&~0x10u)) && set(0x80,3))
                return true;
        }
        restoreSensor();
        return false;
    }
    void restoreSensor() {
        if (!savedSensor) return;
        bool restored=set(0x80,0);
        restored=set(0x81,savedTime) && restored;
        restored=set(0x90,savedControl) && restored;
        restored=set(0x9f,savedGainExtension) && restored;
        restored=set(0x80,savedEnable) && restored;
        if (restored) savedSensor=false;
    }
    void invalidateLux() {
        removeProperty("AmbientIlluminanceLux");
        if (publishedLux == UINT32_MAX) return;
        publishedLux = UINT32_MAX;
        messageClients(kSurfaceALSMessageSampleChanged);
    }
    void poll() {
        if (!awake) return;
        bool ok=false;
        if (!initialized) {
            initialized=configure();
            if (initialized) { timer->setTimeoutMS(150); return; }
        } else {
            uint8_t status=0, clear[2]={};
            // TCS3430 STATUS has no AVALID bit. The timer waits longer
            // than one full conversion, then reads CIE Y on channel 1.
            ok=get(0x93,status) && transfer(0x96,clear,2,true);
            if (ok) setProperty("AnalogSaturation",(status&0x80)!=0);
            if (ok) {
                uint32_t value=uint32_t(clear[0]) | uint32_t(clear[1])<<8;
                constexpr uint32_t exposure = NominalGain * IntegrationMicros;
                auto lux = (uint64_t(value)*LuxFactorMicros + exposure/2) / exposure;
                setProperty("AmbientYCounts",static_cast<unsigned long long>(value),32);
                bool changed = publishedLux != lux &&
                    setProperty("AmbientIlluminanceLux",static_cast<unsigned long long>(lux),32);
                if (changed) publishedLux = static_cast<uint32_t>(lux);
                if (!readable) setProperty("SensorReady",true);
                readable=true;
                failures=0;
                if (changed) messageClients(kSurfaceALSMessageSampleChanged);
            }
        }
        if (!ok && failures < 3) ++failures;
        if (!ok && failures >= 3) {
            if (readable) {
                setProperty("SensorReady",false);
                removeProperty("AmbientYCounts");
                invalidateLux();
            }
            readable=false;
            initialized=false;
        }
        timer->setTimeoutMS(failures>=3?10000:1500);
    }
    static void elapsed(OSObject *owner,IOTimerEventSource *) { static_cast<SurfaceALS *>(owner)->poll(); }
    static IOReturn changePower(OSObject *owner,void *on,void *,void *,void *) {
        auto self=static_cast<SurfaceALS *>(owner);
        self->awake=on!=nullptr;
        self->timer->cancelTimeout();
        if (!self->awake) {
            self->restoreSensor();
            self->restoreController();
        }
        self->initialized=false;
        self->readable=false;
        self->failures=0;
        self->setProperty("SensorReady",false);
        self->removeProperty("AmbientYCounts");
        self->invalidateLux();
        if (self->awake) self->timer->setTimeoutMS(500);
        return kIOReturnSuccess;
    }
    bool gateAdded = false, timerAdded = false;
    void cleanup() {
        if (timer) timer->cancelTimeout();
        if (timerAdded) { loop->removeEventSource(timer); timerAdded=false; }
        if (gateAdded) { loop->removeEventSource(gate); gateAdded=false; }
        OSSafeReleaseNULL(timer);
        OSSafeReleaseNULL(gate);
        OSSafeReleaseNULL(loop);
        restoreController();
        mmio=nullptr;
        OSSafeReleaseNULL(map);
        if (claimed) { controller->close(this); claimed=false; }
        OSSafeReleaseNULL(controller);
    }

public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        const auto plane=IORegistryEntry::getPlane("IOACPIPlane");
        if (plane) controller=OSDynamicCast(IOService,provider->getParentEntry(plane));
        if (controller) controller->retain();
        auto memory=controller?controller->getDeviceMemoryWithIndex(0):nullptr;
        if (!controller || !controller->metaCast("IOACPIPlatformDevice") ||
            !memory || memory->getPhysicalAddress()!=0xfedc2000 || memory->getLength()!=0x1000 ||
            !controller->open(this)) { cleanup(); return false; }
        claimed=true;
        map=controller->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
        if (!map || !map->getVirtualAddress() || map->getLength() < 0x1000) { cleanup(); return false; }
        mmio=reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        loop=IOWorkLoop::workLoop();
        timer=IOTimerEventSource::timerEventSource(this,elapsed);
        gate=IOCommandGate::commandGate(this);
        if (!loop || !timer || !gate || loop->addEventSource(gate)!=kIOReturnSuccess) { cleanup(); return false; }
        gateAdded=true;
        if (loop->addEventSource(timer)!=kIOReturnSuccess) { cleanup(); return false; }
        timerAdded=true;
        static IOPMPowerState states[2]={
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,kIOPMPowerOn|kIOPMDeviceUsable,kIOPMPowerOn,kIOPMPowerOn,0,0,0,0,0,0,0,0}
        };
        PMinit();
        provider->joinPMtree(this);
        if (registerPowerDriver(this,states,2)!=kIOReturnSuccess) { PMstop(); cleanup(); return false; }
        setProperty("SensorReady",false);
        registerService();
        timer->setTimeoutMS(600);
        return true;
    }
    IOReturn setPowerState(unsigned long state,IOService *) override {
        if (gate) gate->runAction(changePower,state?this:nullptr);
        return IOPMAckImplied;
    }
    void stop(IOService *provider) override {
        PMstop();
        if (gate) gate->runAction(changePower,nullptr);
        cleanup();
        IOService::stop(provider);
    }
};

OSDefineMetaClassAndStructors(SurfaceALS,IOService)
