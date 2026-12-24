#include "dw_uart_hw.h"
#include <string.h>
enum { DLL=0, IER_DLH=4, LCR=12, MCR=16, LSR=20, USR=0x7c, DLF=0xc0, CPR=0xf4, UCV=0xf8, CTR=0xfc };
static int rd(dw_uart *u, size_t at, unsigned width, uint32_t *value) {
    if (at > u->mapped_length || width > u->mapped_length-at || !u->read(u->context, at, width, value)) {
        ++u->access_errors; return 0;
    }
    return 1;
}
static int wr(dw_uart *u, size_t at, unsigned width, uint32_t value) {
    if (at > u->mapped_length || width > u->mapped_length-at || !u->write(u->context, at, width, value)) {
        ++u->access_errors; return 0;
    }
    return 1;
}
static int profile(dw_uart *u) {
    return u && u->verified && u->read && u->write && u->reg_shift == 2 &&
           (u->access_width == 1 || u->access_width == 4) && u->mapped_length >= 0x100;
}
int dw_uart_hw_interrupts(dw_uart *u, unsigned enable, unsigned transmit_pending) {
    uint32_t lcr;
    if (!profile(u) || !rd(u, LCR, u->access_width, &lcr) || (lcr & 0x80)) return 0;
    /* RX + line status + modem status; THRE only while a TX frame is queued. */
    return wr(u, IER_DLH, u->access_width, enable ? (0x0du | (transmit_pending ? 2u : 0u)) : 0u);
}
dw_setup_status dw_uart_hw_restore_status(dw_uart *u, dw_uart_saved *saved) {
    uint32_t busy, lcr;
    int ok = 1;
    if (!profile(u) || !saved || !saved->captured) return DW_SETUP_PROFILE;
    if (!saved->touched) return DW_SETUP_OK;
    /* Caller must quiesce TX/IRQs before restoring. Never spin while busy. */
    if (!rd(u, USR, 4, &busy)) return DW_SETUP_ACCESS;
    if (busy & 1) return DW_SETUP_BUSY;
    if (!wr(u, LCR, u->access_width, saved->lcr)) return DW_SETUP_ACCESS;
    if (!rd(u, LCR, u->access_width, &lcr) || (lcr & 0x80)) return DW_SETUP_ACCESS;
    if (!wr(u, IER_DLH, u->access_width, 0)) return DW_SETUP_ACCESS;
    if (saved->divisor_captured) {
        ok &= wr(u, LCR, u->access_width, saved->lcr | 0x80u);
        if (!ok || !rd(u, LCR, u->access_width, &lcr) || !(lcr & 0x80)) return DW_SETUP_ACCESS;
        ok &= wr(u, DLL, u->access_width, saved->dll);
        ok &= wr(u, IER_DLH, u->access_width, saved->dlh);
    }
    ok &= wr(u, LCR, u->access_width, saved->lcr);
    if (!rd(u, LCR, u->access_width, &lcr) || lcr != saved->lcr) return DW_SETUP_ACCESS;
    ok &= wr(u, MCR, u->access_width, saved->mcr);
    /* Restore preexisting interrupt policy only after all other restoration. */
    if (ok) ok &= wr(u, IER_DLH, u->access_width, saved->ier);
    if (ok) { saved->active = 0; saved->touched = 0; }
    return ok ? DW_SETUP_OK : DW_SETUP_ACCESS;
}
int dw_uart_hw_restore(dw_uart *u, dw_uart_saved *saved) {
    return dw_uart_hw_restore_status(u, saved) == DW_SETUP_OK;
}
dw_setup_status dw_uart_hw_prepare(dw_uart *u, dw_uart_saved *saved, uint64_t clock_hz, uint32_t baud) {
    uint32_t value, busy, lsr;
    uint16_t divisor;
    if (!saved) return DW_SETUP_PROFILE;
    memset(saved, 0, sizeof(*saved));
    if (!profile(u) || !dw_uart_integer_divisor(clock_hz, baud, &divisor)) return DW_SETUP_PROFILE;
    if (!rd(u, CTR, 4, &saved->component) || !rd(u, CPR, 4, &saved->parameters) || !rd(u, UCV, 4, &saved->version)) return DW_SETUP_ACCESS;
    if (saved->component != 0x44570110u || !(saved->parameters & 0x10u)) return DW_SETUP_COMPONENT;
    if (!rd(u, DLF, 4, &value)) return DW_SETUP_ACCESS;
    if (value != 0) return DW_SETUP_FRACTIONAL;
    if (!rd(u, USR, 4, &busy) || !rd(u, LSR, u->access_width, &lsr)) return DW_SETUP_ACCESS;
    u->saved_lsr_errors |= (uint8_t)(lsr & 0x1e);
    if ((busy & 1) || !(lsr & 0x40) || (lsr & 1)) return DW_SETUP_BUSY;
    if (!rd(u, LCR, u->access_width, &value)) return DW_SETUP_ACCESS;
    if (value & 0x80) return DW_SETUP_FORMAT;
    saved->lcr = (uint8_t)value;
    if (!rd(u, IER_DLH, u->access_width, &value)) return DW_SETUP_ACCESS;
    saved->ier = (uint8_t)value;
    if (!rd(u, MCR, u->access_width, &value)) return DW_SETUP_ACCESS;
    saved->mcr = (uint8_t)value;
    saved->captured = 1;
    saved->touched = 1;
    if (!wr(u, IER_DLH, u->access_width, 0) || !wr(u, LCR, u->access_width, 0x83)) goto failed;
    if (!rd(u, LCR, u->access_width, &value) || value != 0x83) goto failed;
    if (!rd(u, DLL, u->access_width, &value)) goto failed;
    saved->dll = (uint8_t)value;
    if (!rd(u, IER_DLH, u->access_width, &value)) goto failed;
    saved->dlh = (uint8_t)value;
    saved->divisor_captured = 1;
    if (!wr(u, DLL, u->access_width, divisor & 0xffu) || !wr(u, IER_DLH, u->access_width, divisor >> 8)) goto failed;
    if (!rd(u, DLL, u->access_width, &value) || value != (divisor & 0xffu)) goto failed;
    if (!rd(u, IER_DLH, u->access_width, &value) || value != (uint32_t)(divisor >> 8)) goto failed;
    if (!wr(u, LCR, u->access_width, 3) || !rd(u, LCR, u->access_width, &value) || value != 3) goto failed;
    if (!wr(u, MCR, u->access_width, (saved->mcr & ~0x10u) | 0x23u)) goto failed;
    if (!rd(u, MCR, u->access_width, &value) || (value & 0x33u) != 0x23u) goto failed;
    saved->active = 1;
    return DW_SETUP_OK;
failed:
    return dw_uart_hw_restore(u, saved) ? DW_SETUP_ACCESS : DW_SETUP_ROLLBACK;
}
