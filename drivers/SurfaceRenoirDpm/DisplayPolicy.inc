#include <libkern/c++/OSSerialize.h>
#include <libkern/c++/OSData.h>
#include "DisplayPolicy.hpp"
#include <kern/thread.h>
namespace Display {
using namespace RenoirDisplay;
State state;
unsigned writing, lost, routes;
void *nativeOwner;
thread_t transaction;
unsigned received;
using TableFn=UInt32 (*)(void *,void *);
using ClockFn=UInt32 (*)(void *,UInt32);
TableFn tables, upload, watermarks;
ClockFn dcf, fabric, deep;

// The IORegistry reader never stalls a native clock operation. A lost
// observation invalidates qualification. Neither side waits for the other.
bool snapshot(void *,void *,OSSerialize *serializer) {
    if (__atomic_exchange_n(&writing,1,__ATOMIC_ACQUIRE)) return false;
    State copy=state;
    __atomic_store_n(&writing,0,__ATOMIC_RELEASE);
    copy.routes=__atomic_load_n(&routes,__ATOMIC_ACQUIRE);
    copy.lost=__atomic_load_n(&lost,__ATOMIC_ACQUIRE);
    copy.accepted=copy.confirmed() && !__atomic_load_n(&transaction,__ATOMIC_ACQUIRE);
    OSData *data=OSData::withBytes(&copy,sizeof copy);
    if (!data) return false;
    const bool ok=data->serialize(serializer);
    data->release();
    return ok;
}
bool owns(void *provider) {
    void *phm=nullptr;
    if (!provider) return false;
    memcpy(&phm,static_cast<const UInt8 *>(provider)+8,sizeof phm);
    return phm && phm==__atomic_load_n(&nativeOwner,__ATOMIC_ACQUIRE);
}
void record(Stage stage,UInt32 request,UInt32 status,const UInt32 *ranges=nullptr) {
    if (__atomic_exchange_n(&writing,1,__ATOMIC_ACQUIRE)) {
        __atomic_store_n(&lost,1,__ATOMIC_RELEASE);
        return;
    }
    auto &r=state.result[stage];
    ++r.calls;
    if (status!=1) ++r.failures;
    r.request=request;
    r.status=status;
    r.sequence=++state.sequence;
    if (stage==Firmware) state.paired=0;
    if (stage==DalWatermarks) state.paired=request;
    if (ranges) memcpy(state.ranges,ranges,sizeof state.ranges);
    __atomic_store_n(&writing,0,__ATOMIC_RELEASE);
}
template<Stage S,ClockFn &Native>
UInt32 clockRequest(void *provider,UInt32 value) {
    const bool bound=owns(provider);
    const auto result=Native(provider,value);
    if (bound) record(S,value,result);
    return result;
}
template<Stage S,TableFn &Native>
UInt32 tableRequest(void *provider,void *data) {
    const bool bound=owns(provider);
    if (!bound) return Native(provider,data);
    if constexpr (S==DalWatermarks) {
        thread_t empty=nullptr;
        if (!__atomic_compare_exchange_n(&transaction,&empty,current_thread(),false,
                                          __ATOMIC_ACQ_REL,__ATOMIC_RELAXED)) {
            __atomic_store_n(&lost,1,__ATOMIC_RELEASE);
            return Native(provider,data);
        }
        received=0;
    }
    const auto result=Native(provider,data);
    if constexpr (S==DalWatermarks) {
        record(S,received,result);
        __atomic_store_n(&transaction,static_cast<thread_t>(nullptr),__ATOMIC_RELEASE);
    } else record(S,0,result);
    return result;
}
UInt32 firmware(void *phm,void *data) {
    const bool bound=phm && phm==__atomic_load_n(&nativeOwner,__ATOMIC_ACQUIRE);
    UInt32 ranges[22]{};
    if (bound && data) {
        // Never publish padding or unused rows. The native driver reads
        // each group as a 32-bit count followed by packed 10-byte ranges.
        for (unsigned i=0;i<22;i+=11) {
            const auto *p=static_cast<const UInt8 *>(data)+4*i;
            memcpy(ranges+i,p,4);
            if (ranges[i]<=4) memcpy(ranges+i+1,p+4,10*ranges[i]);
        }
    }
    const auto result=upload(phm,data);
    if (bound) {
        if (__atomic_load_n(&transaction,__ATOMIC_ACQUIRE)==current_thread()) ++received;
        else __atomic_store_n(&lost,1,__ATOMIC_RELEASE);
        record(Firmware,0,result,ranges);
    }
    return result;
}
}
