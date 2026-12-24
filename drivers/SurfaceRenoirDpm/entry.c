#include <mach/kmod.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
KMOD_EXPLICIT_DECL(org.surfaceos.SurfaceRenoirDpm, "1.0.0", _start, _stop)
extern kern_return_t DpmStart(kmod_info_t *, void *);
extern kern_return_t DpmStop(kmod_info_t *, void *);
__private_extern__ kmod_start_func_t *_realmain = DpmStart;
__private_extern__ kmod_stop_func_t *_antimain = DpmStop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
