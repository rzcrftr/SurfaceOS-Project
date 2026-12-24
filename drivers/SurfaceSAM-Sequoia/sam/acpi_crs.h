/* Original bounded parser for the resource descriptors needed by Surface SAM.
 * This consumes resource-template BYTES, not AML code or ACPICA resource structs. */
#ifndef SURFACE_ACPI_CRS_H
#define SURFACE_ACPI_CRS_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SURFACE_CRS_LIMIT 4096u
#define SURFACE_CRS_MEMORIES 8u
#define SURFACE_CRS_IRQS 8u
#define SURFACE_CRS_GPIOS 4u
#define SURFACE_CRS_PINS 8u
#define SURFACE_CRS_PATH 64u
typedef struct { uint32_t base, length; uint8_t writable; } surface_crs_memory;
typedef struct { uint32_t number; uint8_t flags, extended; } surface_crs_irq;
typedef struct {
    uint32_t baud;
    uint16_t rx_size, tx_size, flags, vendor_length;
    uint8_t revision, general_flags, parity, lines, source_index;
    char source[SURFACE_CRS_PATH];
} surface_crs_uart;
typedef struct {
    uint16_t general_flags, flags, drive_strength, debounce, pins[SURFACE_CRS_PINS];
    uint16_t vendor_length;
    uint8_t type, pin_config, pin_count, source_index;
    char source[SURFACE_CRS_PATH];
} surface_crs_gpio;
typedef struct {
    surface_crs_memory memory[SURFACE_CRS_MEMORIES];
    surface_crs_irq irq[SURFACE_CRS_IRQS];
    surface_crs_uart uart;
    surface_crs_gpio gpio[SURFACE_CRS_GPIOS];
    unsigned memory_count, irq_count, uart_count, gpio_count;
} surface_crs;
const surface_crs_gpio *surface_sam_interrupt(const surface_crs *);
typedef enum {
    SURFACE_CRS_OK, SURFACE_CRS_INVALID, SURFACE_CRS_TRUNCATED,
    SURFACE_CRS_UNSUPPORTED, SURFACE_CRS_CAPACITY, SURFACE_CRS_CHECKSUM
} surface_crs_status;
/* Returns an owned snapshot only on full success; output is zeroed on failure.
 * Unknown descriptors/dependent alternatives are refused, never silently skipped.
 * Addresses/interrupts describe firmware resources; this does not authorize MMIO
 * access, infer register width, or translate GPIO pins to host interrupt numbers. */
surface_crs_status surface_crs_parse(const uint8_t *, size_t, surface_crs *);
#ifdef __cplusplus
}
#endif
#endif
