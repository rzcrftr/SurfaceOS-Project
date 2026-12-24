/* Native controller module entry. Console diagnostics are part of this driver. */
#include <mach/kmod.h>
#include <libkern/libkern.h>
#include "sam_version.h"
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
static kern_return_t sam_start(kmod_info_t *info, void *data) {
    (void)info; (void)data;
    printf("SurfaceSAM " SURFACE_SAM_VERSION " module-entry; native IOKit controller; awaiting ACPI match\n");
    return KERN_SUCCESS;
}
static kern_return_t sam_stop(kmod_info_t *info, void *data) {
    (void)info; (void)data;
    return KERN_SUCCESS;
}
KMOD_EXPLICIT_DECL(org.surfaceos.SurfaceSAM, SURFACE_SAM_VERSION, _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = sam_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = sam_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
