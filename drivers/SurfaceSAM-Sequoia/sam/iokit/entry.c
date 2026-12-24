/* Diagnostic entry only. Hardware operations are intentionally absent. */
#include <mach/kmod.h>
#include <IOKit/IOLib.h>
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
static kern_return_t diagnostic_start(kmod_info_t *info, void *data) {
    (void)info; (void)data;
    IOLog("SurfaceOS-SAM-DIAG 0.1.0 loaded: resource observation only\n");
    return KERN_SUCCESS;
}
static kern_return_t diagnostic_stop(kmod_info_t *info, void *data) {
    (void)info; (void)data;
    return KERN_SUCCESS;
}
KMOD_EXPLICIT_DECL(org.surfaceos.SAMResources, "0.1.0", _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = diagnostic_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = diagnostic_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
