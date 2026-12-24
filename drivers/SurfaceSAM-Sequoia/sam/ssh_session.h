/* Original bounded SSH request engine. See SESSION.md for ownership and limits. */
#ifndef SURFACE_SSH_SESSION_H
#define SURFACE_SSH_SESSION_H
#include "ssh_protocol.h"
#ifdef __cplusplus
extern "C" {
#endif
#define SSH_REQUEST_SLOTS 4u
#define SSH_EVENT_SLOTS 8u
#define SSH_CONTROL_SLOTS 16u
#define SSH_HISTORY_SLOTS 8u
#define SSH_FIRST_REQUEST_ID 0x100u

typedef enum {
    SSH_RESULT_OK, SSH_RESULT_ACK_TIMEOUT, SSH_RESULT_RESPONSE_TIMEOUT,
    SSH_RESULT_QUEUE_TIMEOUT, SSH_RESULT_CANCELLED, SSH_RESULT_STOPPED,
    SSH_RESULT_CLOCK_ERROR, SSH_RESULT_LIFETIME_TIMEOUT
} ssh_result_status;
typedef struct {
    uint32_t ack_ms, response_ms, queue_ms, frame_ms, lifetime_ms;
    uint8_t max_attempts; /* total transmissions, including first */
} ssh_session_config;
typedef struct {
    uint32_t token;
    uint8_t category, target, instance, command;
    uint8_t expect_response;
    uint16_t response_min, response_max;
    const uint8_t *data;
    size_t length;
} ssh_request_spec;
typedef struct {
    uint32_t token;
    uint16_t request_id;
    ssh_result_status status;
    size_t length;
    uint8_t data[SSH_MAX_PAYLOAD - 8u];
} ssh_result;
typedef struct {
    size_t length;
    uint8_t payload[SSH_MAX_PAYLOAD];
} ssh_event;
/* Internal state is public only for allocation without a kernel heap. Do not edit. */
typedef struct {
    uint32_t token;
    uint16_t id, response_min, response_max;
    uint8_t category, target, instance, command, wants_response;
    uint8_t state, seq, attempts, resend, response_seen;
    uint64_t submitted, sent, acked;
    size_t length, response_length;
    uint8_t payload[SSH_MAX_PAYLOAD], response[SSH_MAX_PAYLOAD - 8u];
} ssh_pending;
typedef struct {
    ssh_parser parser;
    ssh_session_config config;
    ssh_pending pending[SSH_REQUEST_SLOTS];
    ssh_result results[SSH_REQUEST_SLOTS];
    ssh_event events[SSH_EVENT_SLOTS];
    ssh_event hid_events[SSH_EVENT_SLOTS];
    unsigned hid_head, hid_count;
    int separate_hid_events;
    uint8_t ack_seq[SSH_CONTROL_SLOTS], history[SSH_HISTORY_SLOTS];
    unsigned pending_count, result_head, result_count, event_head, event_count;
    unsigned ack_head, ack_count, history_count, history_next;
    uint32_t next_request; /* wide enough to represent the rollover boundary */
    uint8_t next_seq, nak_pending, stopped;
#ifndef SURFACE_SAM_042
    uint64_t request_epoch_started;
#endif
    uint64_t now, duplicates, ignored_ack, ignored_response, malformed_command;
    uint64_t event_overflow, control_overflow, retransmits;
} ssh_session;

int ssh_session_init(ssh_session *, const ssh_session_config *, uint64_t now);
/* 1 accepted; 0 invalid/full/stopped/waiting to roll over. Copies input. */
int ssh_session_submit(ssh_session *, const ssh_request_spec *, uint64_t now);
uint32_t ssh_session_service_delay(const ssh_session *, uint64_t now);
void ssh_session_tick(ssh_session *, uint64_t now);
void ssh_session_feed(ssh_session *, const uint8_t *, size_t, uint64_t now);
/* Consume ONLY when the driver can accept a complete frame into an owned TX ring.
 * A return of zero never consumes a frame. No callbacks, partial-write API or I/O.
 * ACK timers start on acceptance. Caller must bound TX-ring latency and serialize
 * this call with RX/tick/cancel on its work loop. Wire failure => stop session. */
size_t ssh_session_take_tx(ssh_session *, uint8_t *, size_t, uint64_t now);
/* Called with a complete frame on the serialized transport work loop.
 * Return true only once the receiver owns the frame or has sent its first byte.
 * The callback must not re-enter the session. A refusal leaves it queued. */
typedef int (*ssh_accept_tx)(void *, const uint8_t *, size_t);
size_t ssh_session_try_tx(ssh_session *, uint8_t *, size_t, uint64_t now, ssh_accept_tx, void *);
int ssh_session_take_result(ssh_session *, ssh_result *);
int ssh_session_take_result_for(ssh_session *, uint32_t token, ssh_result *);
int ssh_session_take_hid_event(ssh_session *, ssh_event *);
int ssh_session_take_event(ssh_session *, ssh_event *);
int ssh_session_cancel(ssh_session *, uint32_t token, uint64_t now);
void ssh_session_stop(ssh_session *, ssh_result_status reason);
#ifdef __cplusplus
}
#endif
#endif
