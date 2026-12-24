void routeVideoFences(KernelPatcher &patcher,size_t id,mach_vm_address_t base,size_t size) {
    if (!videoFenceLock || !__atomic_load_n(&videoContextTable,__ATOMIC_ACQUIRE)) return;
    struct Pin { const char *symbol; size_t size; UInt64 digest; };
    constexpr Pin pins[]={
#include "RenoirVideoPins.inc"
    };
    mach_vm_address_t addresses[arrsize(pins)]{};
    for (unsigned i=0;i<arrsize(pins);++i) {
        const auto &pin=pins[i];
        patcher.clearError();
        const auto addr=patcher.solveSymbol(id,pin.symbol,base,size,true);
        if (addr<base || addr-base>=size || pin.size>size-(addr-base)) return;
        UInt64 hash=14695981039346656037ULL;
        for (size_t j=0;j<pin.size;++j)
            hash=(hash^reinterpret_cast<const UInt8 *>(addr)[j])*1099511628211ULL;
        if (hash!=pin.digest) return;
        addresses[i]=addr;
    }
    const auto hook=[&](unsigned i,auto callback,auto &original) {
        patcher.clearError();
        KernelPatcher::RouteRequest route{pins[i].symbol,callback,original};
        return patcher.solveSymbol(id,pins[i].symbol,base,size,true)==addresses[i] &&
            patcher.routeMultiple(id,&route,1,base,size);
    };
    // Install invalidation before completion and both producers last.
    if (hook(0,vcnInvalidate<true>,originalVcnReset) && hook(1,vcnInvalidate<false>,originalVcnFree) &&
        (!gateTrial || hook(5,timestampObserved<true>,originalVideoSchedulerTimestamp)) &&
        hook(2,vcnTimestamp,originalVcnTimestamp) && hook(3,vcnCommit<0>,originalVcnEncode) &&
        hook(4,vcnCommit<1>,originalVcnDecode))
        __atomic_store_n(&videoFenceRouted,true,__ATOMIC_RELEASE);
}
