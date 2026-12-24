#include <mach/kmod.h>

extern kern_return_t _start(kmod_info_t *, void *), _stop(kmod_info_t *, void *);
KMOD_EXPLICIT_DECL(org.surfaceos.driver.SurfaceRenoirPower, "0.1.5", _start, _stop)
extern kern_return_t SurfaceRenoirPower_kern_start(kmod_info_t *, void *);
extern kern_return_t SurfaceRenoirPower_kern_stop(kmod_info_t *, void *);
__private_extern__ kmod_start_func_t *_realmain = SurfaceRenoirPower_kern_start;
__private_extern__ kmod_stop_func_t *_antimain = SurfaceRenoirPower_kern_stop;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
