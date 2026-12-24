#include "ssh_transport.h"
#include <string.h>

#ifdef SURFACE_SAM_042
#include <stddef.h>
/* Archived controller objects use this layout. The old poll counter has no
 * callers outside the replaced transport object. */
_Static_assert(sizeof(ssh_transport) == 0x2ed0, "0.4.2 transport size");
_Static_assert(offsetof(ssh_session, config) == 0x270, "0.4.2 configuration");
_Static_assert(offsetof(ssh_session, stopped) == 0x2c2a, "0.4.2 session state");
_Static_assert(offsetof(ssh_transport, tx_length) == 0x2e88, "0.4.2 TX length");
_Static_assert(offsetof(ssh_transport, tx_progress) == 0x2ea8, "0.4.2 progress storage");
_Static_assert(offsetof(ssh_transport, rx_bytes) == 0x2eb0, "0.4.2 RX counter");
_Static_assert(offsetof(ssh_transport, status) == 0x2ec4, "0.4.2 transport state");
#endif

static void clear_tx(ssh_transport *t) {
    memset(t->tx, 0, t->tx_length);
    t->tx_length = t->tx_offset = 0;
}
static void fail(ssh_transport *t, ssh_transport_status status) {
    if (t->status != SSH_TRANSPORT_READY) return;
    t->status = status;
    ssh_session_stop(&t->session, status == SSH_TRANSPORT_CLOCK_ERROR ?
                     SSH_RESULT_CLOCK_ERROR : SSH_RESULT_STOPPED);
    clear_tx(t);
}
static int advance(ssh_transport *t, uint64_t now) {
    if (!t || t->status != SSH_TRANSPORT_READY) return 0;
    if (now < t->now) { fail(t, SSH_TRANSPORT_CLOCK_ERROR); return 0; }
    t->now = now;
    if (t->tx_length && (now - t->tx_progress >= t->wire_timeout_ms ||
                         now - t->tx_started >= t->session.config.ack_ms)) {
        fail(t, SSH_TRANSPORT_WIRE_TIMEOUT);
        return 0;
    }
    return 1;
}
int ssh_transport_init(ssh_transport *t, dw_uart *uart,
                       const ssh_session_config *config,
                       uint32_t wire_timeout_ms, uint64_t now) {
    if (!t) return 0;
    memset(t, 0, sizeof(*t));
    t->status = SSH_TRANSPORT_STOPPED;
    if (!uart || !config || !wire_timeout_ms || wire_timeout_ms >= config->ack_ms ||
        !uart->verified || !uart->read || !uart->write || uart->reg_shift > 4 ||
        (uart->access_width != 1 && uart->access_width != 4) ||
        ((size_t)1 << uart->reg_shift) < uart->access_width ||
        uart->mapped_length < ((size_t)6 << uart->reg_shift) + uart->access_width)
        return 0;
    if (!ssh_session_init(&t->session, config, now)) return 0;
    t->uart = uart;
    t->now = now;
    t->wire_timeout_ms = wire_timeout_ms;
    t->status = SSH_TRANSPORT_READY;
    return 1;
}
int ssh_transport_submit(ssh_transport *t, const ssh_request_spec *request, uint64_t now) {
    if (!advance(t, now)) return 0;
    return ssh_session_submit(&t->session, request, now);
}
#ifndef SURFACE_SAM_042
static int start_frame(void *context, const uint8_t *frame, size_t length) {
    ssh_transport *t = context;
    t->uart_status = dw_uart_transmit(t->uart, frame, length, &t->tx_offset);
    t->tx_bytes += t->tx_offset;
    return t->tx_offset != 0;
}
#endif
ssh_transport_status ssh_transport_poll(ssh_transport *t, uint64_t now) {
    uint8_t rx[DW_UART_PIO_BUDGET];
    size_t count = 0;
    if (!t) return SSH_TRANSPORT_STOPPED;
    if (!advance(t, now)) return t->status;
#ifndef SURFACE_SAM_042
    ++t->polls;
#endif
    t->uart_status = dw_uart_receive(t->uart, rx, sizeof(rx), &count);
    if (t->uart_status != DW_PIO_OK) {
        fail(t, SSH_TRANSPORT_UART_ERROR); return t->status;
    }
    t->rx_bytes += count;
    if (count) ssh_session_feed(&t->session, rx, count, now);
    ssh_session_tick(&t->session, now);
    if (t->session.stopped) {
        fail(t, SSH_TRANSPORT_STOPPED); return t->status;
    }
    if (!t->tx_length) {
#ifdef SURFACE_SAM_042
        t->tx_length = ssh_session_take_tx(&t->session, t->tx, sizeof(t->tx), now);
        t->tx_started = t->tx_progress = now;
    }
    if (t->tx_length) {
#else
        t->tx_length = ssh_session_try_tx(&t->session, t->tx, sizeof(t->tx), now,
                                          start_frame, t);
        t->tx_started = t->tx_progress = now;
    } else {
#endif
        t->uart_status = dw_uart_transmit(t->uart, t->tx + t->tx_offset,
                                         t->tx_length - t->tx_offset, &count);
        t->tx_offset += count;
        t->tx_bytes += count;
        if (count) t->tx_progress = now;
    }
    if (t->uart_status != DW_PIO_OK) {
        fail(t, SSH_TRANSPORT_UART_ERROR); return t->status;
    }
    if (t->tx_offset == t->tx_length) clear_tx(t);
    return t->status;
}
void ssh_transport_stop(ssh_transport *t) {
    if (t) fail(t, SSH_TRANSPORT_STOPPED);
}
