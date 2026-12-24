#include <Headers/kern_api.hpp>
#include <IOKit/IOService.h>
#include <mach/kmod.h>
#include "../SurfaceRenoirGfxProbe/RenoirDpm.hpp"
extern "C" const char version[];

class SurfaceRenoirDpm final : public IOService {
    OSDeclareDefaultStructors(SurfaceRenoirDpm)
};
OSDefineMetaClassAndStructors(SurfaceRenoirDpm,IOService)

#include "DisplayPolicy.inc"
#ifdef RENOIR_NATIVE_CLOCKS
#include "NativeClocks.inc"
#endif
namespace {
const char *paths[]={"/System/Library/Extensions/AMDRadeonX5000HWLibs.kext/Contents/MacOS/AMDRadeonX5000HWLibs"};
KernelPatcher::KextInfo hw[]={{"com.apple.kext.AMDRadeonX5000HWLibs",paths,arrsize(paths),{}, {}}};
void (*nativeUpdate)(void *);
mach_vm_address_t expectedReturn;
unsigned captured;
bool registered;

struct Snapshot {
    UInt32 family, revision, flags;
    RenoirDpm::Table clocks;
};
static_assert(sizeof(Snapshot)==336);

void capture(void *phm) {
    nativeUpdate(phm);
    if (reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0)) != expectedReturn)
        return;
    auto *owner=static_cast<const UInt8 *>(phm);
    Snapshot s{};
    memcpy(&s.family,owner+8,4);
    memcpy(&s.revision,owner+0x10,4);
    if (s.family!=0x8e || s.revision<0x91 || s.revision>=0xff) return;
    const UInt8 *cache=nullptr;
    memcpy(&cache,owner+0xa0,sizeof(cache));
    if (!cache || __atomic_exchange_n(&captured,1,__ATOMIC_ACQ_REL)) return;
    // Apple's table 1 copy and feature computation have completed.
    // Publish only values, never driver objects or addresses.
    memcpy(&s.flags,cache+0x400,4);
    memcpy(&s.clocks,cache+0xd4,sizeof(s.clocks));
    auto *root=IORegistryEntry::getRegistryRoot();
    if (root) root->setProperty("SurfaceRenoirDpmTable1",&s,sizeof(s));
    if (s.revision==0x91 && s.flags==0x1f && s.clocks.dcfCount==6 && s.clocks.socCount==6 &&
        s.clocks.fabricCount==4 && s.clocks.memoryCount==4)
        __atomic_store_n(&Display::nativeOwner,phm,__ATOMIC_RELEASE);
}

void load(void *,KernelPatcher &p,size_t id,mach_vm_address_t base,size_t size) {
    if (id!=hw[0].loadIndex || id==KernelPatcher::KextInfo::Unloaded) return;
    struct Pin {const char *name; unsigned offset,length; UInt64 digest;};
    constexpr Pin targets[]={
        {"_PhwRenoir_UpdateDPMFeatureBit",0,0xa7,0x15c89133c3cf1a6eULL},
        {"_PhwRenoir_GetDPMTables",0,0x16e,0x448c0a7a5972a0e2ULL},
        {"_PP_IRI_InitializeFunctionPointers",0,0x290,0xf3a872019632997bULL},
        {"_PhwRenoir_Initialize",0x1cd,0xaf,0xb1d956c8e670feb8ULL},
        {"_PP_IRI_getDPMTables",0,0x10b,0x7b58a0bb21f6b822ULL},
        {"_PhwRenoir_SetWaterMarkRanges",0,0x1fd,0x9e24b551db9ff193ULL},
        {"_PP_IRI_SetHardMinDcefclkByFreq_Wrapper",0,0xb4,0xbad5018b7163eac8ULL},
        {"_PP_IRI_SetHardMinFclkByFreq_Wrapper",0,0xb2,0x981ae35048dced88ULL},
        {"_PP_IRI_setDeepSleepDcefclk_Wrapper",0,0xb5,0xecfeb237e66b398dULL},
        {"_PP_IRI_setWaterMarkRanges",0,0x10b,0x368c4d173886377eULL},
        {"_Renoir_CopyTableToSMC",0,0x25d,0x4067618d4ecb95b3ULL}
    };
    mach_vm_address_t address=0;
    const auto verify=[&](const Pin &pin) -> bool {
        p.clearError();
        address=p.solveSymbol(id,pin.name,base,size,true);
        p.clearError();
        if (address<base || address-base>=size || pin.offset>size-(address-base) ||
            pin.length>size-(address-base)-pin.offset) return false;
        const auto *bytes=reinterpret_cast<const UInt8 *>(address+pin.offset);
        UInt64 h=14695981039346656037ULL;
        for (unsigned i=0;i<pin.length;++i) h=(h^bytes[i])*1099511628211ULL;
        return h==pin.digest;
    };
    for (const auto &pin:targets) {
        if(!verify(pin)) return;
        if (&pin==&targets[3]) expectedReturn=address+0x27b;
    }
    using namespace Display;
    KernelPatcher::RouteRequest requests[]={
        {targets[0].name,capture,nativeUpdate},
        {targets[4].name,tableRequest<Tables,tables>,tables},
        {targets[5].name,firmware,upload},
        {targets[6].name,clockRequest<DcfFloor,dcf>,dcf},
        {targets[7].name,clockRequest<FabricFloor,fabric>,fabric},
        {targets[8].name,clockRequest<DeepDcf,deep>,deep},
        {targets[9].name,tableRequest<DalWatermarks,watermarks>,watermarks}
    };
    const bool ok=p.routeMultiple(id,requests,arrsize(requests),base,size);
    __atomic_store_n(&Display::routes,ok?1u:2u,__ATOMIC_RELEASE);
    p.clearError();
#ifdef RENOIR_NATIVE_CLOCKS
    if(!ok) return;
    constexpr Pin runtime[]={
        {"_PhwRenoir_GetCurrentDPMLevels",0,0x29,0x93a3e73a482d0ab3ULL},
        {"_PhwRenoir_SetNumActiveDisplay",0,0xc4,0x9c3a60d68355343aULL},
        {"_GetGfxclkFrequency",0,0xf1,0x8e55af30dcfec1eeULL},
        {"_GetFclkFrequency",0,0xf1,0x80ac5dd3a316c750ULL},
        {"_PhwRenoir_GetCurrentPerformanceSettings",0,0xab,0xb7f01718b41b2b5fULL}
    };
    for(const auto &pin:runtime) {
        if(!verify(pin)) return;
        if(&pin==&runtime[4]) __atomic_store_n(&settingsStart,address,__ATOMIC_RELEASE);
    }
    auto root=IORegistryEntry::getRegistryRoot();
    auto property=OSSerializer::forTarget(&Display::clocks,clockSnapshot);
    const bool published=root && property && root->setProperty("SurfaceRenoirNativeClocks",property);
    if(property) property->release();
    if(!published) return;
    KernelPatcher::RouteRequest runtimeRequests[]={
        {runtime[0].name,currentLevels,nativeLevels},
        {runtime[1].name,activeDisplays,nativeDisplays},
        {runtime[2].name,frequency<true>,gfxFrequency},
        {runtime[3].name,frequency<false>,fabricFrequency}
    };
    const bool routed=p.routeMultiple(id,runtimeRequests,arrsize(runtimeRequests),base,size);
    __atomic_store_n(&clockRoutes,routed?1u:2u,__ATOMIC_RELEASE);
    p.clearError();
#endif
}
}
extern "C" kern_return_t DpmStart(kmod_info_t *,void *) {
    constexpr char kernel[]="Darwin Kernel Version 24.6.0: Sun Oct 11 23:36:58 PDT 2026; root:xnu-11417.140.69.713.47~2/RELEASE_X86_64";
    if (strcmp(version,kernel) || lilu.requestAccess()!=LiluAPI::Error::NoError) return KERN_SUCCESS;
    bool debug=false;
    if (lilu.shouldLoad("SurfaceRenoirDpm",parseModuleVersion("1.0.0"),LiluAPI::AllowNormal,
         nullptr,0,nullptr,0,nullptr,0,KernelVersion::Sequoia,KernelVersion::Sequoia,debug)==LiluAPI::Error::NoError) {
        auto root=IORegistryEntry::getRegistryRoot();
        auto property=OSSerializer::forTarget(&Display::state,Display::snapshot);
        registered=root && property && root->setProperty("SurfaceRenoirDisplayPolicy",property);
        if (property) property->release();
        if (!registered) { lilu.releaseAccess(); return KERN_SUCCESS; }
        if (lilu.onKextLoad(hw,arrsize(hw),load)!=LiluAPI::Error::NoError)
            IOLog("SurfaceRenoirDpm: registration unavailable\n");
    }
    lilu.releaseAccess();
    return KERN_SUCCESS;
}
extern "C" kern_return_t DpmStop(kmod_info_t *,void *) {
    return registered ? KERN_FAILURE : KERN_SUCCESS;
}
