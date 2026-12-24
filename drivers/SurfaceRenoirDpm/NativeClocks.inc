#include "NativeClocks.hpp"
namespace Display {
RenoirDisplay::NativeClocks clocks;
unsigned clockBusy, clockLost, clockRoutes;
ClockFn nativeDisplays;
unsigned unboundLevels,unboundDisplays,unboundSettings;
mach_vm_address_t settingsStart;
UInt32 (*gfxFrequency)(void *), (*fabricFrequency)(void *);
UInt32 (*nativeLevels)(void *,UInt32 *);
// Serialize observations only. A concurrent operation always proceeds natively.
struct Observation {
    const bool held=!__atomic_exchange_n(&clockBusy,1u,__ATOMIC_ACQUIRE);
    ~Observation() { if(held) __atomic_store_n(&clockBusy,0u,__ATOMIC_RELEASE); }
};
template<bool Gfx>
UInt32 frequency(void *phm) {
    const auto caller=reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const auto start=__atomic_load_n(&settingsStart,__ATOMIC_ACQUIRE);
    // The profiling route already observes both values. Never take the
    // observation lock recursively inside currentLevels.
    const auto result=(Gfx?gfxFrequency:fabricFrequency)(phm);
    if(!start || caller!=start+(Gfx?0x12:0x20)) return result;
    if(!phm || phm!=__atomic_load_n(&nativeOwner,__ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&unboundSettings,1u,__ATOMIC_RELAXED);
        return result;
    }
    Observation guard;
    if(guard.held) (Gfx?clocks.settingsGfx:clocks.settingsFabric).record(result);
    else __atomic_store_n(&clockLost,1u,__ATOMIC_RELEASE);
    return result;
}
UInt32 activeDisplays(void *phm,UInt32 count) {
    if(!phm || phm!=__atomic_load_n(&nativeOwner,__ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&unboundDisplays,1u,__ATOMIC_RELAXED);
        return nativeDisplays(phm,count);
    }
    Observation guard;
    if(!guard.held) __atomic_store_n(&clockLost,1u,__ATOMIC_RELEASE);
    auto result=nativeDisplays(phm,count);
    if(guard.held) clocks.display(count,result);
    return result;
}
UInt32 currentLevels(void *phm,UInt32 *values) {
    if(!phm || phm!=__atomic_load_n(&nativeOwner,__ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&unboundLevels,1u,__ATOMIC_RELAXED);
        return nativeLevels(phm,values);
    }
    Observation guard;
    if(!guard.held) __atomic_store_n(&clockLost,1u,__ATOMIC_RELEASE);
    const unsigned before=guard.held?clocks.displayCalls:0;
    auto result=nativeLevels(phm,values);
    if(guard.held) clocks.sample(result,values,before);
    return result;
}
bool clockSnapshot(void *,void *,OSSerialize *serializer) {
    RenoirDisplay::NativeClocks copy;
    {
        Observation guard;
        if(!guard.held) return false;
        copy=clocks;
        copy.unboundLevels=__atomic_load_n(&unboundLevels,__ATOMIC_RELAXED);
        copy.unboundDisplays=__atomic_load_n(&unboundDisplays,__ATOMIC_RELAXED);
        copy.unboundSettings=__atomic_load_n(&unboundSettings,__ATOMIC_RELAXED);
        copy.routes=__atomic_load_n(&clockRoutes,__ATOMIC_ACQUIRE);
        copy.lost=__atomic_load_n(&clockLost,__ATOMIC_ACQUIRE);
        if(copy.routes!=1 || copy.lost) copy.paired=0;
    }
    auto *data=OSData::withBytes(&copy,sizeof copy);
    if(!data) return false;
    const bool ok=data->serialize(serializer);
    data->release();
    return ok;
}
}
