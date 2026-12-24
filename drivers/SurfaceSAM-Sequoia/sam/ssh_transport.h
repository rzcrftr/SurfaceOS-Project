/* Original SurfaceOS transport adapter. Caller serializes every API on one
 * IOKit work loop and owns UART mapping, IRQ, power and callback lifetime. */
#ifndef SURFACE_SSH_TRANSPORT_H
#define SURFACE_SSH_TRANSPORT_H
#include "ssh_session.h"
#include "dw_uart.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    SSH_TRANSPORT_READY, SSH_TRANSPORT_STOPPED, SSH_TRANSPORT_UART_ERROR,
    SSH_TRANSPORT_WIRE_TIMEOUT, SSH_TRANSPORT_CLOCK_ERROR
} ssh_transport_status;
typedef struct {
    ssh_session session;
    dw_uart *uart;
    uint8_t tx[SSH_FRAME_CAPACITY];
    size_t tx_length, tx_offset;
    uint64_t now, tx_started, tx_progress;
#ifndef SURFACE_SAM_042
    uint64_t polls;
#endif
    uint64_t rx_bytes, tx_bytes;
    uint32_t wire_timeout_ms;
    ssh_transport_status status;
    dw_pio_status uart_status;
} ssh_transport;
/* wire_timeout bounds the time without UART progress in a partial frame.
 * The entire frame must still finish within the session ACK window.
 * UART verified=1 must follow real width/stride/power/ownership validation. */
int ssh_transport_init(ssh_transport *, dw_uart *, const ssh_session_config *,
                       uint32_t wire_timeout_ms, uint64_t now);
int ssh_transport_submit(ssh_transport *, const ssh_request_spec *, uint64_t now);
/* One bounded receive pass and at most one bounded transmit pass. Never busy
 * waits for CTS/THRE; a partial frame stays owned until fully sent or stopped.
 * An IRQ/work-loop adapter schedules subsequent passes. No polling thread here. */
ssh_transport_status ssh_transport_poll(ssh_transport *, uint64_t now);
void ssh_transport_stop(ssh_transport *);
#ifdef __cplusplus
}
#endif
#endif
