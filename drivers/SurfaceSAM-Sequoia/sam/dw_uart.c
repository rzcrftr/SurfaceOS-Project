#include "dw_uart.h"
enum { RBR_THR=0, LCR=3, LSR=5, MSR=6 };
static int read_reg(dw_uart *u, unsigned reg, uint32_t *v) {
    size_t off = (size_t)reg << u->reg_shift;
    if (!u->read(u->context, off, u->access_width, v)) { u->access_errors++; return 0; }
    return 1;
}
static dw_pio_status validate(dw_uart *u) {
    uint32_t lcr;
    if (!u || !u->read || !u->write) return DW_PIO_INVALID;
    if (!u->verified) return DW_PIO_UNVERIFIED;
    if (u->reg_shift > 4 || (u->access_width != 1 && u->access_width != 4) ||
        ((size_t)1 << u->reg_shift) < u->access_width ||
        u->mapped_length < ((size_t)MSR << u->reg_shift) + u->access_width)
        return DW_PIO_INVALID;
    if (!read_reg(u, LCR, &lcr)) return DW_PIO_ACCESS;
    return lcr & 0x80 ? DW_PIO_DLAB : DW_PIO_OK;
}
dw_pio_status dw_uart_receive(dw_uart *u, uint8_t *out, size_t capacity, size_t *count) {
    uint32_t lsr, byte; unsigned work = 0; dw_pio_status status;
    if (!count) return DW_PIO_INVALID;
    *count = 0;
    if (!out && capacity) return DW_PIO_INVALID;
    if (!capacity) return DW_PIO_OK;
    status = validate(u); if (status != DW_PIO_OK) return status;
    while (*count < capacity && work++ < DW_UART_PIO_BUDGET) {
        if (!read_reg(u, LSR, &lsr)) return DW_PIO_ACCESS;
        lsr |= u->saved_lsr_errors; u->saved_lsr_errors = 0;
        if (lsr & 2) u->overruns++;
        if (lsr & 4) u->parity++;
        if (lsr & 8) u->framing++;
        if (lsr & 16) u->breaks++;
        if (!(lsr & 1)) break;
        if (!read_reg(u, RBR_THR, &byte)) return DW_PIO_ACCESS;
        if (lsr & 0x1c) continue;
        out[(*count)++] = (uint8_t)byte; u->received++;
    }
    return DW_PIO_OK;
}
dw_pio_status dw_uart_transmit(dw_uart *u, const uint8_t *in, size_t length, size_t *count) {
    uint32_t lsr, msr; dw_pio_status status;
    if (!count) return DW_PIO_INVALID;
    *count = 0;
    if (!in && length) return DW_PIO_INVALID;
    if (!length) return DW_PIO_OK;
    status = validate(u); if (status != DW_PIO_OK) return status;
    while (*count < length && *count < DW_UART_PIO_BUDGET) {
        if (!read_reg(u, MSR, &msr) || !read_reg(u, LSR, &lsr)) return DW_PIO_ACCESS;
        /* LSR error bits can clear on read: preserve them for the RX path. */
        u->saved_lsr_errors |= (uint8_t)(lsr & 0x1e);
        if (!(msr & 0x10) || !(lsr & 0x20)) break;
        if (!u->write(u->context, 0, u->access_width, in[*count])) {
            u->access_errors++; return DW_PIO_ACCESS;
        }
        (*count)++; u->transmitted++;
    }
    return DW_PIO_OK;
}
int dw_uart_integer_divisor(uint64_t clock_hz, uint32_t baud, uint16_t *divisor) {
    uint64_t denominator = (uint64_t)baud * 16, d;
    if (!divisor || !clock_hz || !baud || clock_hz % denominator) return 0;
    d = clock_hz / denominator;
    if (!d || d > 0xffff) return 0;
    *divisor = (uint16_t)d;
    return 1;
}
