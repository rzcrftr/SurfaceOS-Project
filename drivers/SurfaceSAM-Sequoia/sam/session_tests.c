#include "ssh_session.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
static ssh_session s;
static ssh_session_config config = {10, 50, 200, 20, 1000, 3};
static uint8_t tx[SSH_FRAME_CAPACITY], first[SSH_FRAME_CAPACITY];
static ssh_result result;
static ssh_event event;
static void init(void) { CHECK(ssh_session_init(&s, &config, 0)); }
static ssh_request_spec spec(uint32_t token) {
    ssh_request_spec r;
    memset(&r, 0, sizeof(r)); r.token=token; r.category=1; r.target=1;
    r.command=0x13; r.expect_response=1; r.response_min=4; r.response_max=4;
    return r;
}
static void submit(uint32_t token, uint64_t now) {
    ssh_request_spec r=spec(token); CHECK(ssh_session_submit(&s,&r,now));
}
static void control(uint8_t type, uint8_t seq, uint64_t now) {
    uint8_t b[10]; size_t n=ssh_encode(type,seq,0,0,b,sizeof(b));
    CHECK(n==10); ssh_session_feed(&s,b,n,now);
}
static void data(uint8_t type, uint8_t seq, uint16_t id, uint8_t source,
                 uint8_t category, uint8_t command, uint8_t instance, size_t len, uint64_t now) {
    uint8_t b[SSH_FRAME_CAPACITY], p[SSH_MAX_PAYLOAD]={0x80}; size_t n;
    p[1]=category; p[2]=0; p[3]=source; p[4]=instance;
    p[5]=(uint8_t)id; p[6]=(uint8_t)(id>>8); p[7]=command;
    memset(p+8,0x5a,len);
    n=ssh_encode(type,seq,p,len+8,b,sizeof(b)); CHECK(n==len+18);
    ssh_session_feed(&s,b,n,now);
}
static void response(uint8_t seq, uint16_t id, uint64_t now) {
    data(SSH_DATA_SEQ,seq,id,1,1,0x13,0,4,now);
}
static void ack_out(uint8_t seq,uint64_t now) {
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),now)==10);
    CHECK(tx[2]==SSH_ACK && tx[5]==seq);
}
static void ok(uint32_t token) {
    CHECK(ssh_session_take_result(&s,&result));
    CHECK(result.token==token && result.status==SSH_RESULT_OK);
}
static void status(uint32_t token, ssh_result_status expected) {
    CHECK(ssh_session_take_result(&s,&result));
    CHECK(result.token==token && result.status==expected);
}
static void validation(void) {
    ssh_request_spec r=spec(1); ssh_session_config bad=config;
    bad.max_attempts=0; CHECK(!ssh_session_init(&s,&bad,0));
    bad=config;bad.lifetime_ms=0;CHECK(!ssh_session_init(&s,&bad,0));
    init();CHECK(ssh_session_init(&s,&s.config,0) && s.config.ack_ms==10);
    r.target=0;CHECK(!ssh_session_submit(&s,&r,0));r=spec(1);
    r.response_min=5;CHECK(!ssh_session_submit(&s,&r,0));r=spec(1);
    r.response_max=505;CHECK(!ssh_session_submit(&s,&r,0));r=spec(1);
    r.data=0;r.length=1;CHECK(!ssh_session_submit(&s,&r,0));r=spec(1);
    r.length=505;CHECK(!ssh_session_submit(&s,&r,0));
    CHECK(!s.pending_count && s.next_request==0x100);
    init();submit(1,0);CHECK(ssh_session_cancel(&s,1,0));
    submit(2,0);CHECK(ssh_session_cancel(&s,2,0));
    submit(3,0);CHECK(ssh_session_cancel(&s,3,0));
    submit(4,0);CHECK(ssh_session_cancel(&s,4,0));
    r=spec(5);CHECK(!ssh_session_submit(&s,&r,0) && s.result_count==4);
    CHECK(ssh_session_take_result(&s,&result));CHECK(ssh_session_submit(&s,&r,0));
    CHECK(s.pending_count+s.result_count==4);
    init();CHECK(ssh_session_init(&s,&config,UINT64_MAX-20));
    submit(1,UINT64_MAX-20);CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),UINT64_MAX-20)==18);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),UINT64_MAX-10)==18);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),UINT64_MAX)==18);
    ssh_session_tick(&s,0);status(1,SSH_RESULT_CLOCK_ERROR);
}
static void basic(void) {
    size_t n;
    init(); submit(7,0);
    CHECK(ssh_session_take_tx(&s,tx,17,0)==0 && s.pending[0].attempts==0);
    n=ssh_session_take_tx(&s,tx,sizeof(tx),0); CHECK(n==18 && tx[5]==0);
    CHECK(tx[13]==0 && tx[14]==1);
    control(SSH_ACK,1,1); CHECK(s.ignored_ack==1);
    control(SSH_ACK,0,2); CHECK(!ssh_session_take_result(&s,&result));
    CHECK(!ssh_session_take_tx(&s,tx,sizeof(tx),2));
    response(77,0x100,3); ok(7); CHECK(result.length==4 && result.data[0]==0x5a);
    ack_out(77,3); CHECK(!ssh_session_take_result(&s,&result));
    response(77,0x100,4); CHECK(s.duplicates==1); ack_out(77,4);
    CHECK(!ssh_session_take_result(&s,&result));
    init(); submit(8,0); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
    response(0,0x100,1); CHECK(!ssh_session_take_result(&s,&result));
    ack_out(0,1); control(SSH_ACK,0,2); ok(8);
    /* The incoming response's SEQ=0 does not ACK host SEQ=0. */
}
static void retry_timeouts(void) {
    init(); submit(1,0); CHECK(ssh_session_take_tx(&s,first,sizeof(first),0)==18);
    CHECK(!ssh_session_take_tx(&s,tx,sizeof(tx),9));
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),10)==18 && !memcmp(tx,first,18));
    control(SSH_NAK,0,11);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),11)==18 && !memcmp(tx,first,18));
    CHECK(s.retransmits==2);
    control(SSH_NAK,0,12); CHECK(!ssh_session_take_tx(&s,tx,sizeof(tx),12));
    status(1,SSH_RESULT_ACK_TIMEOUT);
    init(); submit(1,0); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),10)==18);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),20)==18);
    ssh_session_tick(&s,30); status(1,SSH_RESULT_ACK_TIMEOUT);
    init(); submit(2,0); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
    control(SSH_ACK,0,5); control(SSH_NAK,0,6);
    CHECK(!ssh_session_take_tx(&s,tx,sizeof(tx),6));
    ssh_session_tick(&s,54); CHECK(!ssh_session_take_result(&s,&result));
    ssh_session_tick(&s,55); status(2,SSH_RESULT_RESPONSE_TIMEOUT);
    init(); submit(3,0); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
    control(SSH_ACK,0,1); response(5,0x100,52);
    status(3,SSH_RESULT_RESPONSE_TIMEOUT); CHECK(s.ignored_response==1);
    init(); submit(4,0); ssh_session_tick(&s,200); status(4,SSH_RESULT_QUEUE_TIMEOUT);
    init(); submit(5,0); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
    ssh_session_tick(&s,1000); status(5,SSH_RESULT_LIFETIME_TIMEOUT);
}
static void matching_and_copy(void) {
    ssh_request_spec r; unsigned k;
    uint8_t payload[2]={1,2};
    init(); r=spec(1); r.data=payload; r.length=2;
    CHECK(ssh_session_submit(&s,&r,0)); payload[0]=9;
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==20 && tx[16]==1);
    control(SSH_ACK,0,1);
    for(k=0;k<6;k++) {
        data(SSH_DATA_NSQ,0,k==0?0x101:0x100,k==1?2:1,k==2?2:1,
             k==3?0x14:0x13,k==4?1:0,k==5?3:4,2);
        CHECK(!ssh_session_take_result(&s,&result));
    }
    CHECK(s.ignored_response==6);
    response(44,0x100,3); ok(1);
    init(); r=spec(9); r.expect_response=0; CHECK(ssh_session_submit(&s,&r,0));
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
    control(SSH_ACK,0,1); ok(9); CHECK(result.length==0);
}
static void queues_cancel_stop(void) {
    unsigned i;
    init(); for(i=0;i<4;i++) submit(i,0);
    {ssh_request_spec r=spec(10); CHECK(!ssh_session_submit(&s,&r,0));}
    CHECK(ssh_session_cancel(&s,2,1)); status(2,SSH_RESULT_CANCELLED);
    CHECK(!ssh_session_cancel(&s,2,1));
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),1)==18);
    CHECK(ssh_session_cancel(&s,0,2)); status(0,SSH_RESULT_CANCELLED);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),2)==18 && tx[5]==1);
    /* Late ACK/response for cancelled ID must not finish next request. */
    control(SSH_ACK,0,3); response(99,0x100,3);
    CHECK(!ssh_session_take_result(&s,&result)); ack_out(99,3);
    control(SSH_ACK,1,4); response(100,0x101,5); ok(1); ack_out(100,5);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),5)==18);
    ssh_session_stop(&s,SSH_RESULT_STOPPED); status(3,SSH_RESULT_STOPPED);
    ssh_session_stop(&s,SSH_RESULT_STOPPED); CHECK(!ssh_session_take_result(&s,&result));
    {ssh_request_spec r=spec(10); CHECK(!ssh_session_submit(&s,&r,5));}
    response(2,0x103,6); CHECK(!ssh_session_take_tx(&s,tx,sizeof(tx),6));
    init(); for(i=0;i<4;i++) submit(i,0);
    ssh_session_stop(&s,SSH_RESULT_STOPPED);
    CHECK(s.result_count==4 && s.pending_count==0);
    for(i=0;i<4;i++) status(i,SSH_RESULT_STOPPED);
    init(); submit(1,10); ssh_session_tick(&s,9); status(1,SSH_RESULT_CLOCK_ERROR);
    CHECK(s.stopped);
    init(); submit(1,0); CHECK(ssh_session_cancel(&s,1,0));
    {ssh_request_spec r=spec(1); CHECK(!ssh_session_submit(&s,&r,0));}
    status(1,SSH_RESULT_CANCELLED); submit(1,1);
}
static void events_pressure(void) {
    unsigned i;
    init();
    for(i=0;i<8;i++) { data(SSH_DATA_SEQ,(uint8_t)i,1,1,0x15,0,1,4,0); ack_out((uint8_t)i,0); }
    CHECK(s.event_count==8);
    s.separate_hid_events=1;
    data(SSH_DATA_NSQ,0,0x15,2,0x15,0,1,12,0);
    CHECK(s.hid_count==1 && s.event_count==8);
    CHECK(ssh_session_take_hid_event(&s,&event));
    CHECK(!ssh_session_take_hid_event(&s,&event) && s.event_count==8);
    data(SSH_DATA_SEQ,8,1,1,0x15,0,1,4,0);
    CHECK(s.event_overflow==1 && !ssh_session_take_tx(&s,tx,sizeof(tx),0));
    CHECK(ssh_session_take_event(&s,&event));
    data(SSH_DATA_SEQ,8,1,1,0x15,0,1,4,0); ack_out(8,0); CHECK(s.event_count==8);
    while(ssh_session_take_event(&s,&event)) {}
    /* NSQ events may reuse SEQ=0; both must be delivered. */
    data(SSH_DATA_NSQ,0,1,1,0x15,0,1,4,0);
    data(SSH_DATA_NSQ,0,1,1,0x15,0,1,4,0);
    CHECK(s.event_count==2 && !ssh_session_take_tx(&s,tx,sizeof(tx),0));
    init(); response(1,0x111,0); response(1,0x111,0);
    CHECK(s.ack_count==1 && s.duplicates==1);
    for(i=2;i<=16;i++) response((uint8_t)i,0x111,0);
    CHECK(s.ack_count==16);
    response(17,0x111,0); CHECK(s.control_overflow==1);
    ack_out(1,0); response(17,0x111,0); CHECK(s.ack_count==16);
}
static void corrupt_and_fragments(void) {
    uint8_t b[SSH_FRAME_CAPACITY]; size_t n,i,split;
    n=ssh_version_query(4,0x100,b,sizeof(b)); CHECK(n==18);
    /* All splits of a valid incoming response. */
    b[10]=0; b[11]=1; /* change direction and extend with four response bytes below */
    for(split=0;split<=22;split++) {
        uint8_t p[12]={0x80,1,0,1,0,0,1,0x13,1,2,3,4};
        init(); submit(1,0); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==18);
        control(SSH_ACK,0,0); n=ssh_encode(SSH_DATA_SEQ,4,p,sizeof(p),b,sizeof(b));
        CHECK(n==22); ssh_session_feed(&s,b,split,1); ssh_session_feed(&s,b+split,n-split,1);
        ok(1); CHECK(result.data[3]==4); ack_out(4,1);
    }
    init(); n=ssh_version_query(4,0x100,b,sizeof(b)); b[n-1]^=1;
    ssh_session_feed(&s,b,n,0); CHECK(s.nak_pending);
    CHECK(ssh_session_take_tx(&s,tx,9,0)==0 && s.nak_pending);
    CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),0)==10 && tx[2]==SSH_NAK && tx[5]==0);
    CHECK(!s.ack_count);
    init(); for(i=0;i<8;i++) ssh_session_feed(&s,b+i,1,0);
    ssh_session_tick(&s,21); CHECK(!s.parser.used && s.parser.expired==1);
}
static void wraps_and_stress(void) {
    unsigned i; uint64_t now=0; uint16_t id;
    init();
    for(i=0;i<66000;i++) {
        submit(i,now); CHECK(ssh_session_take_tx(&s,tx,sizeof(tx),now)==18);
        CHECK(tx[5]==(uint8_t)i); id=(uint16_t)(tx[13]|((uint16_t)tx[14]<<8));
        control(SSH_ACK,(uint8_t)i,++now); response((uint8_t)i,id,++now);
        ok(i); ack_out((uint8_t)i,now);
        CHECK(result.request_id==SSH_FIRST_REQUEST_ID+i%(0x10000-SSH_FIRST_REQUEST_ID));
        CHECK(s.pending_count+s.result_count<=4 && s.history_count<=8);
    }
    s.next_request=0xffff; submit(900,now); CHECK(s.pending[0].id==0xffff);
    {ssh_request_spec r=spec(901); CHECK(!ssh_session_submit(&s,&r,now));}
    CHECK(ssh_session_cancel(&s,900,now)); status(900,SSH_RESULT_CANCELLED);
    now += config.lifetime_ms;
    submit(901,now); CHECK(s.pending[0].id==SSH_FIRST_REQUEST_ID);
    /* Deterministic hostile RX and host traffic with bounded queues. */
    init();
    {uint32_t rng=1234567;
     for(i=0;i<200000;i++) {
        uint8_t byte;
        rng^=rng<<13; rng^=rng>>17; rng^=rng<<5; byte=(uint8_t)rng;
        ssh_session_feed(&s,&byte,1,i/100);
        if(i%100==0) {ssh_request_spec r=spec(i); (void)ssh_session_submit(&s,&r,i/100);}
        (void)ssh_session_take_tx(&s,tx,sizeof(tx),i/100);
        while(ssh_session_take_result(&s,&result)) {}
        CHECK(s.pending_count+s.result_count<=4 && s.ack_count<=16 && s.event_count<=8);
     }}
    ssh_session_stop(&s,SSH_RESULT_STOPPED);
    CHECK(s.pending_count==0);
}
static void selected_results(void) {
    init();
    for (unsigned i=0;i<3;++i) {
        submit(10+i,0);
        CHECK(ssh_session_cancel(&s,10+i,0));
        CHECK(ssh_session_take_result(&s,&result));
    }
    for (unsigned i=0;i<4;++i) {
        submit(20+i,0);
        CHECK(ssh_session_cancel(&s,20+i,0));
    }
    CHECK(!ssh_session_take_result_for(&s,99,&result));
    CHECK(ssh_session_take_result_for(&s,22,&result) && result.token==22);
    status(20,SSH_RESULT_CANCELLED);
    status(21,SSH_RESULT_CANCELLED);
    status(23,SSH_RESULT_CANCELLED);
}
int main(void) {
    selected_results();
    init();
    CHECK(ssh_session_service_delay(&s, 0) == 0);
    submit(1, 0);
    CHECK(ssh_session_service_delay(&s, 0) == 2);
    CHECK(ssh_session_take_tx(&s, tx, sizeof(tx), 1) > 0);
    CHECK(ssh_session_service_delay(&s, 2) == 7);
    CHECK(ssh_session_service_delay(&s, 11) == 1);
    control(SSH_ACK, tx[5], 3);
    CHECK(ssh_session_service_delay(&s, 4) == 47);
    submit(2, 4);
    CHECK(ssh_session_service_delay(&s, 4) == 47);
    s.config.queue_ms = 8;
    CHECK(ssh_session_service_delay(&s, 4) == 6);
    CHECK(ssh_session_service_delay(&s, 12) == 1);
    ssh_session_tick(&s, 12);
    status(2, SSH_RESULT_QUEUE_TIMEOUT);
    CHECK(s.pending_count == 1);
    validation(); basic(); retry_timeouts(); matching_and_copy(); queues_cancel_stop();
    events_pressure(); corrupt_and_fragments(); wraps_and_stress();
    printf("PASS session: %u assertions, 0 failures\n",checks);
    return 0;
}
