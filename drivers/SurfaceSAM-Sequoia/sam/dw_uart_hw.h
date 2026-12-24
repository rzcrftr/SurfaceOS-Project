/* Original bounded UART setup. No FIFO reset, clock programming or GPIO access.
 * The 48 MHz SL4 profile is justified by the installed AMD Windows driver;
 * runtime component identity, resources, ownership and idle state still matter. */
#ifndef SURFACE_DW_UART_HW_H
#define SURFACE_DW_UART_HW_H
#include "dw_uart.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint8_t lcr, ier, mcr, dll, dlh, captured, touched, divisor_captured, active;
    uint32_t component, parameters, version;
} dw_uart_saved;
typedef enum {
    DW_SETUP_OK, DW_SETUP_PROFILE, DW_SETUP_COMPONENT, DW_SETUP_BUSY,
    DW_SETUP_FORMAT, DW_SETUP_FRACTIONAL, DW_SETUP_ACCESS, DW_SETUP_ROLLBACK
} dw_setup_status;
dw_setup_status dw_uart_hw_prepare(dw_uart *, dw_uart_saved *, uint64_t clock_hz, uint32_t baud);
int dw_uart_hw_interrupts(dw_uart *, unsigned enable, unsigned transmit_pending);
dw_setup_status dw_uart_hw_restore_status(dw_uart *, dw_uart_saved *);
int dw_uart_hw_restore(dw_uart *, dw_uart_saved *);
#ifdef __cplusplus
}
#endif
#endif
