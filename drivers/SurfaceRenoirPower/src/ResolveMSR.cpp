#include <Headers/kern_api.hpp>
#include <Headers/plugin_start.hpp>

using WriteMSR = int (*)(uint32_t, uint32_t, uint32_t);
static WriteMSR writer;

WriteMSR renoirSafeWriter() {
    return __atomic_load_n(&writer, __ATOMIC_ACQUIRE);
}

static void startResolver() {
    const auto result = lilu.onPatcherLoad([](void *, KernelPatcher &patcher) {
        const auto address = patcher.solveSymbol(KernelPatcher::KernelID, "_wrmsr_carefully");
        if (address)
            __atomic_store_n(&writer, reinterpret_cast<WriteMSR>(address), __ATOMIC_RELEASE);
        else
            patcher.clearError();
        IOService::publishResource("SurfaceRenoirPowerMSRLookup");
    });
    if (result != LiluAPI::Error::NoError)
        IOService::publishResource("SurfaceRenoirPowerMSRLookup");
}

PluginConfiguration ADDPR(config) {
    "SurfaceRenoirPower", parseModuleVersion("0.1.4"), LiluAPI::AllowNormal,
    nullptr, 0, nullptr, 0, nullptr, 0,
    KernelVersion::Sequoia, KernelVersion::Sequoia, startResolver
};
