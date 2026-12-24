/* Original bounded DesignWare/16550 PIO path. No register programming. */
#ifndef SURFACE_DW_UART_H
#define SURFACE_DW_UART_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DW_UART_PIO_BUDGET 64u
/* Adapter owns mapping/lifetime/barriers and must validate access width/stride
 * from device evidence before setting verified=1. Reads can have side effects.
 * Offsets are bytes in the first runtime ACPI resource, never physical addresses. */
typedef int (*dw_read)(void *, size_t, unsigned, uint32_t *);
typedef int (*dw_write)(void *, size_t, unsigned, uint32_t);
typedef struct {
    size_t mapped_length;
    uint8_t reg_shift, access_width, verified, saved_lsr_errors;
    dw_read read; dw_write write; void *context;
    uint64_t received, transmitted, overruns, parity, framing, breaks, access_errors;
} dw_uart;
typedef enum {
    DW_PIO_OK, DW_PIO_UNVERIFIED, DW_PIO_DLAB, DW_PIO_ACCESS, DW_PIO_INVALID
} dw_pio_status;
/* Each operation checks DLAB and never reads RBR unless DR is set. Receive
 * discards parity/framing/break bytes, counts overrun, and bounds hardware work.
 * Transmit checks CTS (does not override it) and THRE for every byte. It uses
 * only one slot per THRE observation, without assuming a FIFO depth. */
dw_pio_status dw_uart_receive(dw_uart *, uint8_t *, size_t, size_t *);
dw_pio_status dw_uart_transmit(dw_uart *, const uint8_t *, size_t, size_t *);
/* Exact integer divisor only, no guessed clock/fractional support. No writes. */
int dw_uart_integer_divisor(uint64_t clock_hz, uint32_t baud, uint16_t *divisor);
#ifdef __cplusplus
}
#endif
#endif
