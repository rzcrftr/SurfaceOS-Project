import pathlib
import subprocess
import tempfile

source = (pathlib.Path(__file__).resolve().parent / 'sam/iokit/SurfaceSAM.cpp').read_text()
def method(signature):
    start = source.index(signature)
    end = source.index('\n}', start)
    return source[start:end + 2]

preamble = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using std::string;
using std::vector;
static vector<string> trace;
static uint64_t now = 10;
static bool reject_irq_enable = false, advance_in_led = false;
enum ssh_transport_status { SSH_TRANSPORT_READY, SSH_TRANSPORT_STOPPED, SSH_TRANSPORT_WIRE_TIMEOUT };
constexpr int SSH_RESULT_OK = 0, DW_UART_PIO_BUDGET = 64;
struct ssh_session_config { int ack, response, queue, frame, lifetime, attempts; };
struct ssh_result { int status; unsigned long length; uint8_t data[16]; };
struct ssh_request_spec { uint32_t token; uint8_t category, target, command, expect_response, response_min, response_max; };
struct Session {
    int separate_hid_events, pending_count, ack_count, nak_pending;
    uint32_t next_request;
    uint8_t next_seq;
    uint64_t event_overflow;
    struct { unsigned used; } parser;
};
struct ssh_transport {
    Session session;
    ssh_transport_status status;
    unsigned uart_status, tx_length;
    unsigned long long rx_bytes, tx_bytes;
    uint64_t now;
};
uint32_t ssh_session_service_delay(const Session *, uint64_t) { return 0; }
int ssh_session_take_result_for(Session *, uint32_t, ssh_result *) { return 0; }
bool ssh_transport_submit(ssh_transport *, const ssh_request_spec *, uint64_t) { return true; }
bool ssh_transport_init(ssh_transport *t, int *, const ssh_session_config *, int, uint64_t n) {
    *t = {}; t->now = n; trace.emplace_back("transport init"); return true;
}
void ssh_transport_stop(ssh_transport *t) {
    trace.emplace_back("transport stop");
    if (t->status == SSH_TRANSPORT_READY) t->status = SSH_TRANSPORT_STOPPED;
}
ssh_transport_status ssh_transport_poll(ssh_transport *t, uint64_t n) {
    assert(n >= t->now);
    t->now = n;
    trace.emplace_back("transport poll");
    return t->status;
}
bool dw_uart_hw_interrupts(int *, unsigned enable, unsigned) {
    trace.emplace_back(enable ? "UART unmask" : "UART mask");
    return !(enable && reject_irq_enable);
}
struct IOInterruptEventSource {
    bool enabled = true;
    void disable() { enabled = false; trace.emplace_back("disable IOKit IRQ"); }
    void enable() { enabled = true; trace.emplace_back("enable IOKit IRQ"); }
};
struct Timer {
    void cancelTimeout() { trace.emplace_back("cancel timer"); }
    void setTimeoutMS(uint32_t) { trace.emplace_back("schedule timer"); }
};
struct Input {
    void cancelBrightness() { trace.emplace_back("cancel brightness"); }
    uint32_t brightnessRepeatDelay(uint64_t) { return 0; }
};
struct Battery {
    void reset(void *) { trace.emplace_back("reset battery"); }
    uint32_t delay(uint64_t) { return 0; }
    void poll(void *, ssh_transport &t, uint64_t n) {
        assert(n >= t.now);
        trace.emplace_back("poll battery");
    }
};
struct OSObject {};
struct SurfaceSAM : OSObject {
    bool linkFaulted = false, stopping = false, suspended = false, batteryEnabled = true, firmwareVerified = true;
    int ledSubmitted = -1, ledApplied = -1, ledTarget = -1, ledFailures = 0, uart = 0;
    uint64_t ledRetryAt = 0, firmwareRetryAt = 0, lastEventOverflow = 0;
    unsigned firmwareRetries = 0;
    bool irqReplyWait = false;
    void *ledSource = this, *nativeUART = this;
    enum class HIDPhase { Header, Ready, Failed };
    struct Endpoint { Input *device; HIDPhase phase; uint8_t instance; uint64_t retryAt; };
    Input kbd, tp;
    Endpoint inputs[2]{{&kbd, HIDPhase::Ready, 1, 0}, {&tp, HIDPhase::Ready, 3, 0}};
    Battery monitor;
    struct BatteryWrapper {
        Battery &m;
        void reset(SurfaceSAM &owner) { m.reset(&owner); }
        uint32_t delay(uint64_t n) { return m.delay(n); }
        void poll(SurfaceSAM &owner, ssh_transport &t, uint64_t n) { m.poll(&owner, t, n); }
    } batteryMonitor{monitor};
    Timer timerObj, *timer = &timerObj;
    IOInterruptEventSource irqObj, *uartIRQ = &irqObj;
    ssh_transport t{}, *transport = &t;
    string state;
    bool linkLive = true, ledLive = true;
    template<typename T> void setProperty(const char *, const T &, int) {}
    void setProperty(const char *key, const char *value) {
        if (!strcmp(key, "SurfaceSAM-State")) state = value;
    }
    void setProperty(const char *key, bool value) {
        if (!strcmp(key, "SurfaceSAM-LinkReady")) linkLive = value;
        if (!strcmp(key, "SurfaceSAM-KeyboardLEDLive")) ledLive = value;
    }
    void removeProperty(const char *) {}
    static uint64_t milliseconds() { return now; }
    void requestFirmware(uint64_t) { trace.emplace_back("request firmware"); }
    void retryFirmware(uint64_t) {}
    void requestInput(Endpoint &) {}
    void serviceInputs() {}
    void serviceKeyboardLED() { if (advance_in_led) t.now = ++now; }
    void inputFailed(Endpoint &ep) {
        trace.emplace_back("retire input"); ep.device = nullptr; ep.phase = HIDPhase::Failed;
    }
    static bool readUART(SurfaceSAM *, unsigned, unsigned, uint32_t *) {
        trace.emplace_back("read IRQ status"); return true;
    }
    bool startLink(uint32_t nextRequest = 0x100, uint8_t nextSequence = 0);
    void failLink(const char *);
    void serviceTransport();
    static void onIRQ(OSObject *, IOInterruptEventSource *, int);
};
constexpr uint32_t firmwareToken = 1, displayOnToken = 2;
'''
main = r'''
int main() {
    SurfaceSAM sam;
    sam.t.status = SSH_TRANSPORT_WIRE_TIMEOUT;
    sam.serviceTransport();
    assert((trace == vector<string>{"transport poll", "disable IOKit IRQ", "cancel timer", "UART mask",
        "transport stop", "reset battery", "cancel brightness", "retire input", "retire input"}));
    assert(sam.t.status == SSH_TRANSPORT_WIRE_TIMEOUT);
    assert(sam.linkFaulted && !sam.firmwareVerified && !sam.linkLive && !sam.ledLive &&
        !sam.uartIRQ->enabled && sam.state == "TransportStopped");
    trace.clear();
    sam.serviceTransport();
    sam.onIRQ(&sam, sam.uartIRQ, 1);
    assert(trace.empty());
    assert(sam.startLink(0x123, 218));
    assert(!sam.linkFaulted && sam.uartIRQ->enabled && sam.t.status == SSH_TRANSPORT_READY);
    assert(sam.t.session.next_request == 0x123 && sam.t.session.next_seq == 218);
    assert((trace == vector<string>{"reset battery", "transport init", "UART unmask",
        "enable IOKit IRQ", "request firmware", "transport poll", "UART unmask"}));

    SurfaceSAM irq_failure;
    trace.clear();
    reject_irq_enable = true;
    irq_failure.serviceTransport();
    assert((trace == vector<string>{"transport poll", "poll battery", "UART unmask",
        "disable IOKit IRQ", "cancel timer", "UART mask", "transport stop", "reset battery",
        "cancel brightness", "retire input", "retire input"}));
    assert(irq_failure.linkFaulted && irq_failure.t.status == SSH_TRANSPORT_STOPPED &&
        !irq_failure.linkLive && irq_failure.state == "IRQProgrammingFailed");

    SurfaceSAM clock_order;
    trace.clear();
    reject_irq_enable = false;
    advance_in_led = true;
    clock_order.serviceTransport();
    assert((trace == vector<string>{"transport poll", "poll battery", "UART unmask"}));
    assert(clock_order.t.status == SSH_TRANSPORT_READY && !clock_order.linkFaulted);
    advance_in_led = false;
    SurfaceSAM backoff;
    backoff.inputs[1].phase = SurfaceSAM::HIDPhase::Header;
    backoff.inputs[1].retryAt = now + 120;
    trace.clear();
    backoff.serviceTransport();
    assert((trace == vector<string>{"transport poll", "poll battery", "UART unmask", "schedule timer"}));

    SurfaceSAM discovering;
    discovering.inputs[1].phase = SurfaceSAM::HIDPhase::Header;
    trace.clear();
    discovering.serviceTransport();
    assert((trace == vector<string>{"transport poll", "UART unmask"}));
    std::puts("PASS actual controller methods with IOKit/UART stubs");
}
'''
with tempfile.TemporaryDirectory(prefix='sam-host-') as directory:
    harness = pathlib.Path(directory) / 'test-call-order.cpp'
    executable = harness.with_suffix('')
    harness.write_text(preamble + '\n'.join(method(signature) for signature in (
        'bool SurfaceSAM::startLink(', 'void SurfaceSAM::failLink(', 'void SurfaceSAM::onIRQ(',
        'void SurfaceSAM::serviceTransport(')) + main)
    subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined',
                    str(harness), '-o', str(executable)], check=True)
    subprocess.run([executable], check=True)
