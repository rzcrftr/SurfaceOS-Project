/* Resource observation stage only. Original code; no MMIO or register writes.
 * probe deliberately returns nullptr after observation so functional drivers
 * can still match. Nothing is published as a working UART/GPIO/SAM provider. */
#include "../ssh_session.h"
#include "../dw_uart.h"
#include "../acpi_crs.h"
#include <IOKit/IOService.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>

class SurfaceSAMResources : public IOService {
    OSDeclareDefaultStructors(SurfaceSAMResources)
public:
    IOService *probe(IOService *provider, SInt32 *score) override;
};
OSDefineMetaClassAndStructors(SurfaceSAMResources, IOService)

IOService *SurfaceSAMResources::probe(IOService *provider, SInt32 *score) {
    (void)score;
    IOACPIPlatformDevice *acpi = OSDynamicCast(IOACPIPlatformDevice, provider);
    if (!acpi) return nullptr;
    const IOItemCount count = acpi->getDeviceMemoryCount();
    /* Preserve raw runtime _CRS for later bounded decoding, without evaluating
     * _INI/_DSM or changing power ownership. No memory mappings are created. */
    OSObject *object = nullptr;
    IOReturn status = acpi->evaluateObject("_CRS", &object);
    OSData *crs = OSDynamicCast(OSData, object);
    if (status == kIOReturnSuccess && crs && crs->getLength() <= 16384)
        acpi->setProperty("SurfaceOS-RuntimeCRS", crs);
    surface_crs decoded;
    surface_crs_status decodeStatus = SURFACE_CRS_INVALID;
    if (status == kIOReturnSuccess && crs)
        decodeStatus = surface_crs_parse(static_cast<const uint8_t *>(crs->getBytesNoCopy()),
                                         crs->getLength(), &decoded);
    acpi->setProperty("SurfaceOS-CRSDecodeStatus", static_cast<unsigned long long>(decodeStatus), 32);
    if (decodeStatus == SURFACE_CRS_OK) {
        acpi->setProperty("SurfaceOS-CRSMemoryCount", static_cast<unsigned long long>(decoded.memory_count), 32);
        acpi->setProperty("SurfaceOS-CRSIRQCount", static_cast<unsigned long long>(decoded.irq_count), 32);
        if (decoded.uart_count)
            IOLog("SurfaceOS-SAM-DIAG UART source=%s firmware baud=%u flags=0x%x\n",
                  decoded.uart.source, decoded.uart.baud, decoded.uart.flags);
        for (unsigned i=0; i<decoded.gpio_count; ++i)
            IOLog("SurfaceOS-SAM-DIAG GPIO source=%s type=%u pin_count=%u first_pin=%u flags=0x%x\n",
                  decoded.gpio[i].source, decoded.gpio[i].type, decoded.gpio[i].pin_count,
                  decoded.gpio[i].pins[0], decoded.gpio[i].flags);
    }
    acpi->setProperty("SurfaceOS-MemoryCount", static_cast<unsigned long long>(count), 32);
    for (IOItemCount i = 0; i < count && i < 8; ++i) {
        IODeviceMemory *mem = acpi->getDeviceMemoryWithIndex(i);
        if (!mem) continue;
        IOLog("SurfaceOS-SAM-DIAG resources %s memory[%u] base=0x%llx length=0x%llx\n",
              acpi->getName(), i, static_cast<unsigned long long>(mem->getPhysicalAddress()),
              static_cast<unsigned long long>(mem->getLength()));
    }
    IOLog("SurfaceOS-SAM-DIAG resources %s _CRS status=0x%x bytes=%u; observation only\n",
          acpi->getName(), status, crs ? crs->getLength() : 0);
    if (object) object->release();
    return nullptr;
}
