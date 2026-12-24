#include "ssh_transport.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct {
    uint8_t rx[2048], tx[2048];
    size_t rx_length, rx_offset, tx_length;
    unsigned reads, writes, tx_credit, fail_write;
    uint32_t cts, lcr;
} wire;
static wire w;
static dw_uart uart;
static ssh_transport t;
static int read_io(void *context, size_t at, unsigned width, uint32_t *value) {
    wire *s = context;
    CHECK(width == 4 && at % 4 == 0);
    ++s->reads;
    switch (at >> 2) {
    case 0: CHECK(s->rx_offset < s->rx_length); *value = s->rx[s->rx_offset++]; break;
    case 3: *value = s->lcr; break;
    case 5: *value = (s->rx_offset < s->rx_length ? 1u : 0u) | (s->tx_credit ? 0x20u : 0u); break;
    case 6: *value = s->cts; break;
    default: CHECK(0);
    }
    return 1;
}
static int write_io(void *context, size_t at, unsigned width, uint32_t value) {
    wire *s = context;
    CHECK(at == 0 && width == 4 && value <= 255 && s->tx_credit && s->cts);
    if (++s->writes == s->fail_write) return 0;
    CHECK(s->tx_length < sizeof(s->tx));
    s->tx[s->tx_length++] = (uint8_t)value;
    --s->tx_credit;
    return 1;
}
static void setup(void) {
    const ssh_session_config config = {100, 200, 400, 50, 1000, 3};
    memset(&w, 0, sizeof(w)); memset(&uart, 0, sizeof(uart));
    w.cts = 0x10; w.tx_credit = 2048;
    uart.mapped_length = 4096; uart.reg_shift = 2; uart.access_width = 4;
    uart.verified = 1; uart.read = read_io; uart.write = write_io; uart.context = &w;
    CHECK(ssh_transport_init(&t, &uart, &config, 20, 0));
    CHECK(w.reads == 0 && w.writes == 0);
}
static void submit(size_t length) {
    static uint8_t payload[200];
    ssh_request_spec request;
    memset(&request, 0, sizeof(request));
    request.token = 1; request.category = 1; request.target = 1; request.command = 2;
    request.data = payload; request.length = length;
    CHECK(ssh_transport_submit(&t, &request, 0));
}
int main(void) {
    uint8_t expected[SSH_FRAME_CAPACITY];
    ssh_result result;
    size_t expected_length;
    unsigned reads;
    setup(); submit(200);
    expected_length = ssh_encode(SSH_DATA_SEQ, 0, t.session.pending[0].payload,
                                  t.session.pending[0].length, expected, sizeof(expected));
    CHECK(expected_length > 64);
    w.tx_credit = 3;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY && w.tx_length == 3);
    CHECK(t.tx_offset == 3 && t.tx_length == expected_length);
    w.tx_credit = 2048;
    for (unsigned i = 1; t.tx_length && i < 10; ++i)
        CHECK(ssh_transport_poll(&t, i) == SSH_TRANSPORT_READY);
    CHECK(!t.tx_length && w.tx_length == expected_length);
    CHECK(!memcmp(w.tx, expected, expected_length));
    w.rx_length = ssh_encode(SSH_ACK, 0, NULL, 0, w.rx, sizeof(w.rx));
    CHECK(ssh_transport_poll(&t, 10) == SSH_TRANSPORT_READY);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_OK);
    CHECK(t.rx_bytes == w.rx_length && t.tx_bytes == expected_length);

    setup(); submit(0); w.cts = 0;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY && !w.tx_length && !t.tx_length);
    CHECK(ssh_transport_poll(&t, 19) == SSH_TRANSPORT_READY);
    CHECK(ssh_transport_poll(&t, 20) == SSH_TRANSPORT_READY && !t.session.pending[0].attempts);
    CHECK(!t.tx_length && !t.tx_offset && w.writes == 0);
    w.cts = 0x10;
    CHECK(ssh_transport_poll(&t, 21) == SSH_TRANSPORT_READY && w.writes > 0);
    CHECK(t.session.pending[0].attempts == 1 && t.session.retransmits == 0);
    w.rx_length = ssh_encode(SSH_ACK, 0, NULL, 0, w.rx, sizeof(w.rx));
    CHECK(ssh_transport_poll(&t, 101) == SSH_TRANSPORT_READY);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_OK);

    setup(); w.cts = 0;
    const uint8_t event_frame[] = {0x80, 0x15, 0, 2, 1, 0x15, 0, 0, 1};
    size_t event_length = ssh_encode(SSH_DATA_SEQ, 42, event_frame, sizeof(event_frame), w.rx, sizeof(w.rx));
    CHECK(event_length > 0);
    w.rx_length = event_length;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY && w.writes == 0);
    CHECK(ssh_transport_poll(&t, 20) == SSH_TRANSPORT_READY && t.session.ack_count == 1);
    w.cts = 0x10;
    CHECK(ssh_transport_poll(&t, 21) == SSH_TRANSPORT_READY);
    expected_length = ssh_encode(SSH_ACK, 42, NULL, 0, expected, sizeof(expected));
    CHECK(w.tx_length == expected_length && !memcmp(w.tx, expected, expected_length));
    memcpy(w.rx + event_length, w.rx, event_length);
    w.rx_length += event_length;
    CHECK(ssh_transport_poll(&t, 22) == SSH_TRANSPORT_READY && w.tx_length == 2 * expected_length);
    ssh_event event;
    CHECK(ssh_session_take_event(&t.session, &event) && event.length == sizeof(event_frame));
    CHECK(!ssh_session_take_event(&t.session, &event));

    setup(); submit(0); w.tx_credit = 0;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY && !w.tx_length);
    CHECK(ssh_session_cancel(&t.session, 1, 1));
    w.tx_credit = 64;
    CHECK(ssh_transport_poll(&t, 2) == SSH_TRANSPORT_READY && !w.tx_length);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_CANCELLED);

    setup(); submit(0); w.cts = 0;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY);
    w.cts = 0x10;
    CHECK(ssh_transport_poll(&t, 400) == SSH_TRANSPORT_READY && !w.tx_length);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_QUEUE_TIMEOUT);

    setup(); submit(0); w.tx_credit = 3;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY && t.tx_offset == 3);
    reads = w.reads;
    CHECK(ssh_transport_poll(&t, 20) == SSH_TRANSPORT_WIRE_TIMEOUT && w.reads == reads);
    CHECK(w.tx_length == 3);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_STOPPED);
    CHECK(ssh_transport_poll(&t, 21) == SSH_TRANSPORT_WIRE_TIMEOUT && w.reads == reads);
    CHECK(!t.tx_length && !t.tx_offset);

    // Reproduce the warm Recovery trace: 19 of 20 bytes at the old deadline.
    setup(); submit(2);
    for (unsigned ms = 0; ms < 19; ++ms) {
        w.tx_credit = 1;
        CHECK(ssh_transport_poll(&t, ms) == SSH_TRANSPORT_READY);
    }
    CHECK(t.tx_offset == 19 && t.tx_length == 20);
    w.tx_credit = 0;
    CHECK(ssh_transport_poll(&t, 19) == SSH_TRANSPORT_READY);
    w.tx_credit = 1;
    CHECK(ssh_transport_poll(&t, 20) == SSH_TRANSPORT_READY);
    CHECK(w.tx_length == 20 && !t.tx_length);

    setup(); submit(2); w.tx_credit = 1;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_READY);
    w.tx_credit = 1;
    CHECK(ssh_transport_poll(&t, 19) == SSH_TRANSPORT_READY);
    CHECK(ssh_transport_poll(&t, 38) == SSH_TRANSPORT_READY);
    CHECK(ssh_transport_poll(&t, 39) == SSH_TRANSPORT_WIRE_TIMEOUT);
    CHECK(w.tx_length == 2);

    setup(); submit(200);
    for (unsigned ms = 0; ms < 100; ms += 10) {
        w.tx_credit = 1;
        CHECK(ssh_transport_poll(&t, ms) == SSH_TRANSPORT_READY);
    }
    w.tx_credit = 1;
    CHECK(ssh_transport_poll(&t, 100) == SSH_TRANSPORT_WIRE_TIMEOUT);
    CHECK(w.tx_length == 10);

    setup(); submit(0); w.fail_write = 4;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_UART_ERROR && w.tx_length == 3);
    reads = w.reads;
    CHECK(ssh_transport_poll(&t, 1) == SSH_TRANSPORT_UART_ERROR && w.reads == reads);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_STOPPED);

    setup(); submit(0);
    CHECK(ssh_transport_poll(&t, 2) == SSH_TRANSPORT_READY);
    CHECK(ssh_transport_poll(&t, 1) == SSH_TRANSPORT_CLOCK_ERROR);
    CHECK(ssh_session_take_result(&t.session, &result) && result.status == SSH_RESULT_CLOCK_ERROR);
    setup(); submit(0); w.lcr = 0x80;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_UART_ERROR && !w.writes);
    setup(); ssh_transport_stop(&t); reads = w.reads;
    CHECK(ssh_transport_poll(&t, 0) == SSH_TRANSPORT_STOPPED && w.reads == reads);
    {
        const ssh_session_config config = {100, 200, 400, 50, 1000, 3};
        uart.verified = 0;
        CHECK(!ssh_transport_init(&t, &uart, &config, 20, 0));
        uart.verified = 1;
        CHECK(!ssh_transport_init(&t, &uart, &config, 100, 0));
        uart.mapped_length = 27;
        CHECK(!ssh_transport_init(&t, &uart, &config, 20, 0));
    }
    printf("PASS transport: %u checks; simulated UART only, no hardware proof\n", checks);
    return 0;
}
