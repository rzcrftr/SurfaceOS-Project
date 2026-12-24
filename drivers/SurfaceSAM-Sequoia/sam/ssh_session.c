#include "ssh_session.h"
#include <string.h>
enum { QUEUED, WAIT_ACK, WAIT_RESPONSE };

static void complete(ssh_session *s, unsigned index, ssh_result_status status) {
    ssh_pending *p = &s->pending[index];
    ssh_result *r = &s->results[(s->result_head + s->result_count) % SSH_REQUEST_SLOTS];
    /* Every accepted request reserves one result; completion cannot overflow. */
    memset(r, 0, sizeof(*r));
    r->token = p->token; r->request_id = p->id; r->status = status;
    if (status == SSH_RESULT_OK && p->response_seen) {
        r->length = p->response_length;
        memcpy(r->data, p->response, r->length);
    }
    s->result_count++;
    s->pending_count--;
    memmove(p, p + 1, (s->pending_count - index) * sizeof(*p));
    memset(&s->pending[s->pending_count], 0, sizeof(*p));
}
void ssh_session_stop(ssh_session *s, ssh_result_status reason) {
    if (!s || s->stopped) return;
    if (reason != SSH_RESULT_CLOCK_ERROR) reason = SSH_RESULT_STOPPED;
    s->stopped = 1;
    while (s->pending_count) complete(s, 0, reason);
    s->ack_count = 0; s->nak_pending = 0; s->event_count = 0; s->hid_count = 0;
    s->parser.used = 0;
}
static int clock_ok(ssh_session *s, uint64_t now) {
    if (s->stopped) return 0;
    if (now < s->now) {
        ssh_session_stop(s, SSH_RESULT_CLOCK_ERROR);
        return 0;
    }
    s->now = now;
    return 1;
}
static int queue_ack(ssh_session *s, uint8_t seq) {
    unsigned i;
    for (i = 0; i < s->ack_count; ++i)
        if (s->ack_seq[(s->ack_head + i) % SSH_CONTROL_SLOTS] == seq) return 1;
    if (s->ack_count == SSH_CONTROL_SLOTS) {
        s->control_overflow++;
        return 0;
    }
    s->ack_seq[(s->ack_head + s->ack_count++) % SSH_CONTROL_SLOTS] = seq;
    return 1;
}
static int seen(ssh_session *s, uint8_t seq) {
    unsigned i;
    for (i = 0; i < s->history_count; ++i)
        if (s->history[i] == seq) return 1;
    return 0;
}
static void remember(ssh_session *s, uint8_t seq) {
    s->history[s->history_next] = seq;
    s->history_next = (s->history_next + 1) % SSH_HISTORY_SLOTS;
    if (s->history_count < SSH_HISTORY_SLOTS) s->history_count++;
}
static int matches(const ssh_pending *p, const ssh_command *c) {
    return c->request == p->id && c->category == p->category &&
           c->command == p->command && c->instance == p->instance &&
           c->target == 0 && c->source == p->target &&
           c->data_length >= p->response_min && c->data_length <= p->response_max;
}
static void frame(void *context, uint8_t type, uint8_t seq, const uint8_t *b, size_t n) {
    ssh_session *s = context;
    ssh_pending *p = s->pending_count ? &s->pending[0] : 0;
    ssh_command c;
    int decoded;
    if (type == SSH_ACK) {
        if (!p || p->state != WAIT_ACK || p->seq != seq) { s->ignored_ack++; return; }
        p->resend = 0;
        if (!p->wants_response || p->response_seen) complete(s, 0, SSH_RESULT_OK);
        else { p->state = WAIT_RESPONSE; p->acked = s->now; }
        return;
    }
    if (type == SSH_NAK) {
        if (p && p->state == WAIT_ACK) p->resend = 1;
        return;
    }
    decoded = ssh_decode_command(b, n, &c);
    const int hid = decoded && s->separate_hid_events && c.category == 0x15 &&
        c.request == 0x15 && c.source == 2 && c.target == 0 && c.command == 0 &&
        (c.instance == 1 || c.instance == 3) && c.data_length;
    unsigned *count = hid ? &s->hid_count : &s->event_count;
    if (type == SSH_DATA_SEQ) {
        if (seen(s, seq)) { (void)queue_ack(s, seq); s->duplicates++; return; }
        /* Apply event backpressure BEFORE acknowledging or remembering a frame.
         * Otherwise the EC would stop retransmitting an event we never delivered. */
        if (decoded && c.request < SSH_FIRST_REQUEST_ID && c.request && c.target == 0 &&
            c.source != 0 && *count == SSH_EVENT_SLOTS) {
            s->event_overflow++;
            return;
        }
        if (!queue_ack(s, seq)) return;
        remember(s, seq);
    }
    if (!decoded) { s->malformed_command++; return; }
    if (c.target != 0 || c.source == 0) { s->ignored_response++; return; }
    if (c.request > 0 && c.request < SSH_FIRST_REQUEST_ID) {
        ssh_event *e;
        if (*count == SSH_EVENT_SLOTS) { s->event_overflow++; return; }
        ssh_event *events = hid ? s->hid_events : s->events;
        unsigned head = hid ? s->hid_head : s->event_head;
        e = &events[(head + (*count)++) % SSH_EVENT_SLOTS];
        e->length = n; memcpy(e->payload, b, n);
        return;
    }
    if (!p || p->state == QUEUED || !p->wants_response || !matches(p, &c) || p->response_seen) {
        s->ignored_response++;
        return;
    }
    p->response_seen = 1;
    p->response_length = c.data_length;
    memcpy(p->response, c.data, c.data_length);
    /* Response and packet ACK are independent. Retain early response until ACK. */
    if (p->state == WAIT_RESPONSE) complete(s, 0, SSH_RESULT_OK);
}
int ssh_session_init(ssh_session *s, const ssh_session_config *config, uint64_t now) {
    if (!s || !config || !config->ack_ms || !config->response_ms ||
        !config->queue_ms || !config->frame_ms || !config->lifetime_ms || !config->max_attempts) return 0;
    { ssh_session_config copy = *config;
      memset(s, 0, sizeof(*s));
      s->config = copy; } s->now = now; s->next_request = SSH_FIRST_REQUEST_ID;
    s->request_epoch_started = now;
    ssh_parser_init(&s->parser, config->frame_ms, frame, s);
    return 1;
}
int ssh_session_submit(ssh_session *s, const ssh_request_spec *r, uint64_t now) {
    ssh_pending *p;
    unsigned i;
    if (!s || !r || !clock_ok(s, now) || !r->target ||
        r->length > SSH_MAX_PAYLOAD - 8u || (r->length && !r->data) ||
        r->expect_response > 1 || r->response_min > r->response_max ||
        r->response_max > SSH_MAX_PAYLOAD - 8u ||
        s->pending_count + s->result_count == SSH_REQUEST_SLOTS ||
        s->next_request < SSH_FIRST_REQUEST_ID) return 0;
    for (i = 0; i < s->pending_count; ++i)
        if (s->pending[i].token == r->token) return 0;
    for (i = 0; i < s->result_count; ++i)
        if (s->results[(s->result_head + i) % SSH_REQUEST_SLOTS].token == r->token) return 0;
    if (s->next_request > UINT16_MAX) {
        // Keep the event namespace reserved and the current packet sequence.
        // Drain the old epoch before reusing an ID. Its first request must
        // also be older than the maximum time a request can remain live.
        if (s->pending_count || s->result_count || s->ack_count || s->nak_pending ||
            s->parser.used || now - s->request_epoch_started < s->config.lifetime_ms)
            return 0;
        s->next_request = SSH_FIRST_REQUEST_ID;
        s->request_epoch_started = now;
    }
    p = &s->pending[s->pending_count++]; memset(p, 0, sizeof(*p));
    p->token = r->token; p->id = (uint16_t)s->next_request++;
    p->category = r->category; p->target = r->target; p->instance = r->instance;
    p->command = r->command; p->wants_response = r->expect_response;
    p->response_min = r->response_min; p->response_max = r->response_max;
    p->submitted = now; p->length = r->length + 8;
    p->payload[0] = 0x80; p->payload[1] = r->category; p->payload[2] = r->target;
    p->payload[3] = 0; p->payload[4] = r->instance;
    p->payload[5] = (uint8_t)p->id; p->payload[6] = (uint8_t)(p->id >> 8);
    p->payload[7] = r->command;
    if (r->length) memcpy(p->payload + 8, r->data, r->length);
    return 1;
}
/* Only extend the short service timer while the transmitted head request
 * waits for input. Queued writes, retries and partial frames retain the UART
 * service cadence. RX interrupts still drain the FIFO immediately. */
uint32_t ssh_session_service_delay(const ssh_session *s, uint64_t now) {
    if (!s->pending_count && !s->parser.used && !s->ack_count && !s->nak_pending)
        return 0;
    if (!s->pending_count || s->parser.used || s->ack_count || s->nak_pending ||
        now < s->now)
        return 2;
    const ssh_pending *p = &s->pending[0];
    if (p->state == QUEUED || p->resend)
        return 2;
    const uint64_t age = now - p->submitted;
    const uint32_t timeout = p->state == WAIT_ACK ? s->config.ack_ms : s->config.response_ms;
    const uint64_t elapsed = now - (p->state == WAIT_ACK ? p->sent : p->acked);
    if (elapsed >= timeout || age >= s->config.lifetime_ms)
        return 1;
    const uint32_t wait = timeout - (uint32_t)elapsed;
    const uint32_t life = s->config.lifetime_ms - (uint32_t)age;
    uint32_t remaining = wait < life ? wait : life;
    // Only the head may transmit. Later requests can expire while it waits.
    const uint32_t queued_limit = s->config.queue_ms < s->config.lifetime_ms ?
        s->config.queue_ms : s->config.lifetime_ms;
    for (unsigned i = 1; i < s->pending_count; ++i) {
        const uint64_t queued_age = now - s->pending[i].submitted;
        if (queued_age >= queued_limit)
            return 1;
        const uint32_t queued_wait = queued_limit - (uint32_t)queued_age;
        if (queued_wait < remaining)
            remaining = queued_wait;
    }
    // Drain RX once before the timeout, including if its IRQ was missed.
    return remaining > 2 ? remaining - 2 : 1;
}

void ssh_session_tick(ssh_session *s, uint64_t now) {
    unsigned i = 0;
    if (!s || !clock_ok(s, now)) return;
    ssh_parser_expire(&s->parser, now);
    while (i < s->pending_count) {
        ssh_pending *p = &s->pending[i];
        if (now - p->submitted >= s->config.lifetime_ms) {
            complete(s, i, SSH_RESULT_LIFETIME_TIMEOUT); continue;
        }
        if (p->state == QUEUED && now - p->submitted >= s->config.queue_ms) {
            complete(s, i, SSH_RESULT_QUEUE_TIMEOUT); continue;
        }
        if (p->state == WAIT_ACK && now - p->sent >= s->config.ack_ms) {
            if (p->attempts >= s->config.max_attempts) {
                complete(s, i, SSH_RESULT_ACK_TIMEOUT); continue;
            }
            p->resend = 1;
        }
        if (p->state == WAIT_RESPONSE && now - p->acked >= s->config.response_ms) {
            complete(s, i, SSH_RESULT_RESPONSE_TIMEOUT); continue;
        }
        ++i;
    }
}
void ssh_session_feed(ssh_session *s, const uint8_t *b, size_t n, uint64_t now) {
    uint64_t errors;
    if (!s || (n && !b)) return;
    ssh_session_tick(s, now);
    if (s->stopped) return;
    errors = s->parser.bad_header_crc + s->parser.bad_payload_crc +
             s->parser.bad_length + s->parser.bad_type;
    ssh_parser_feed(&s->parser, b, n, now);
    if (errors != s->parser.bad_header_crc + s->parser.bad_payload_crc +
                  s->parser.bad_length + s->parser.bad_type) s->nak_pending = 1;
}
static int accept_buffer(void *context, const uint8_t *bytes, size_t length) {
    (void)context; (void)bytes; (void)length;
    return 1;
}
size_t ssh_session_take_tx(ssh_session *s, uint8_t *out, size_t capacity, uint64_t now) {
    return ssh_session_try_tx(s, out, capacity, now, accept_buffer, NULL);
}
size_t ssh_session_try_tx(ssh_session *s, uint8_t *out, size_t capacity, uint64_t now,
                          ssh_accept_tx accept, void *context) {
    ssh_pending *p;
    size_t n;
    if (!s || !out || !accept) return 0;
    ssh_session_tick(s, now);
    if (s->stopped) return 0;
    /* Control traffic must not be starved by requests. */
    if (s->ack_count) {
        n = ssh_encode(SSH_ACK, s->ack_seq[s->ack_head], 0, 0, out, capacity);
        if (!n || !accept(context, out, n)) return 0;
        s->ack_head = (s->ack_head + 1) % SSH_CONTROL_SLOTS;
        s->ack_count--;
        return n;
    }
    if (s->nak_pending) {
        n = ssh_encode(SSH_NAK, 0, 0, 0, out, capacity);
        if (!n || !accept(context, out, n)) return 0;
        s->nak_pending = 0;
        return n;
    }
    if (!s->pending_count) return 0;
    p = &s->pending[0];
    if (p->state == WAIT_RESPONSE || (p->state == WAIT_ACK && !p->resend)) return 0;
    if (p->attempts >= s->config.max_attempts) {
        complete(s, 0, SSH_RESULT_ACK_TIMEOUT); return 0;
    }
    n = ssh_encode(SSH_DATA_SEQ, p->state == QUEUED ? s->next_seq : p->seq,
                   p->payload, p->length, out, capacity);
    if (!n || !accept(context, out, n)) return 0;
    if (p->state == QUEUED) p->seq = s->next_seq++;
    else s->retransmits++;
    p->state = WAIT_ACK; p->sent = now; p->attempts++; p->resend = 0;
    return n;
}
int ssh_session_take_result(ssh_session *s, ssh_result *out) {
    if (!s || !out || !s->result_count) return 0;
    *out = s->results[s->result_head];
    memset(&s->results[s->result_head], 0, sizeof(*out));
    s->result_head = (s->result_head + 1) % SSH_REQUEST_SLOTS; s->result_count--;
    return 1;
}
int ssh_session_take_result_for(ssh_session *s, uint32_t token, ssh_result *out) {
    if (!s || !out) return 0;
    for (unsigned i = 0; i < s->result_count; ++i) {
        unsigned at = (s->result_head + i) % SSH_REQUEST_SLOTS;
        if (s->results[at].token != token) continue;
        *out = s->results[at];
        while (++i < s->result_count) {
            unsigned next = (at + 1) % SSH_REQUEST_SLOTS;
            s->results[at] = s->results[next];
            at = next;
        }
        memset(&s->results[at], 0, sizeof(*out));
        --s->result_count;
        return 1;
    }
    return 0;
}
int ssh_session_take_hid_event(ssh_session *s, ssh_event *out) {
    if (!s || !out || !s->hid_count) return 0;
    *out = s->hid_events[s->hid_head];
    s->hid_head = (s->hid_head + 1) % SSH_EVENT_SLOTS;
    --s->hid_count;
    return 1;
}
int ssh_session_take_event(ssh_session *s, ssh_event *out) {
    if (!s || !out || !s->event_count) return 0;
    *out = s->events[s->event_head];
    s->event_head = (s->event_head + 1) % SSH_EVENT_SLOTS; s->event_count--;
    return 1;
}
int ssh_session_cancel(ssh_session *s, uint32_t token, uint64_t now) {
    unsigned i;
    if (!s || !clock_ok(s, now)) return 0;
    for (i = 0; i < s->pending_count; ++i)
        if (s->pending[i].token == token) { complete(s, i, SSH_RESULT_CANCELLED); return 1; }
    return 0;
}
