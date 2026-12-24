#include <mach/kmod.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
static kern_return_t refuse_unload(kmod_info_t *info, void *arg) {
    (void)info; (void)arg; return KERN_FAILURE;
}
KMOD_EXPLICIT_DECL(org.surfaceos.SurfaceNativeALS, "1.0.4", _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = 0;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = refuse_unload;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
