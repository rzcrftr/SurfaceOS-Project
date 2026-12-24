#include <mach/kmod.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
#ifdef SURFACE_GFXOFF_TRACE
KMOD_EXPLICIT_DECL(org.surfaceos.SurfaceRenoirGfxProbe, "1.0.6", _start, _stop)
extern kern_return_t SurfaceRenoirGfxProbe_kern_start(kmod_info_t *, void *);
extern kern_return_t SurfaceRenoirGfxProbe_kern_stop(kmod_info_t *, void *);
__private_extern__ kmod_start_func_t *_realmain = SurfaceRenoirGfxProbe_kern_start;
__private_extern__ kmod_stop_func_t *_antimain = SurfaceRenoirGfxProbe_kern_stop;
#else
KMOD_EXPLICIT_DECL(org.surfaceos.SurfaceRenoirGfxProbe, "1.0.0", _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = 0;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = 0;
#endif
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
