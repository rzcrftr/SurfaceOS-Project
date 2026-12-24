#include "dw_uart.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { checks++; if(!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); exit(1); } } while(0)
typedef struct {
    unsigned reads, writes, rbr, width, shift, fail_at, clear_errors;
    uint32_t lcr, lsr, msr; uint8_t value;
    size_t last_offset;
} model;
static int read_io(void *ctx,size_t off,unsigned width,uint32_t *value) {
    model *m=ctx; unsigned reg=(unsigned)(off>>m->shift);
    CHECK(width==m->width && off==((size_t)reg<<m->shift));
    m->reads++; m->last_offset=off;
    if(m->reads==m->fail_at) return 0;
    switch(reg) {
    case 3:*value=m->lcr;break;
    case 5:*value=m->lsr;if(m->clear_errors) m->lsr &= ~0x1eu;break;
    case 6:*value=m->msr;break;
    case 0:CHECK(m->lsr&1);m->rbr++;*value=m->value++;break;
    default:CHECK(0);
    }
    return 1;
}
static int write_io(void *ctx,size_t off,unsigned width,uint32_t value) {
    model *m=ctx; CHECK(off==0 && width==m->width && value<=255);
    CHECK((m->lsr&0x20) && (m->msr&0x10) && !(m->lcr&0x80));
    m->writes++; return m->writes!=m->fail_at;
}
static void setup(dw_uart *u,model *m,unsigned shift,unsigned width) {
    memset(u,0,sizeof(*u));memset(m,0,sizeof(*m));
    u->mapped_length=4096;u->reg_shift=(uint8_t)shift;u->access_width=(uint8_t)width;
    u->verified=1;u->read=read_io;u->write=write_io;u->context=m;
    m->width=width;m->shift=shift;m->lsr=0x21;m->msr=0x10;
}
int main(void) {
    dw_uart u;model m;uint8_t b[128]={0};size_t n;uint16_t divisor=0;unsigned width;
    for(width=1;width<=4;width+=3) {
        setup(&u,&m,width==1?0:2,width);
        CHECK(dw_uart_receive(&u,b,sizeof(b),&n)==DW_PIO_OK && n==64);
        CHECK(m.rbr==64 && u.received==64 && b[63]==63);
        CHECK(dw_uart_transmit(&u,b,sizeof(b),&n)==DW_PIO_OK && n==64 && m.writes==64);
    }
    setup(&u,&m,2,4);u.verified=0;
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_UNVERIFIED && !m.reads);
    u.verified=1;m.lcr=0x80;
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_DLAB && !m.rbr);
    CHECK(dw_uart_transmit(&u,b,1,&n)==DW_PIO_DLAB && !m.writes);
    setup(&u,&m,2,4);m.lsr=0;
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_OK && !n && !m.rbr);
    m.lsr=0x21;m.msr=0;
    CHECK(dw_uart_transmit(&u,b,1,&n)==DW_PIO_OK && !n && !m.writes);
    m.msr=0x10;m.lsr=1;
    CHECK(dw_uart_transmit(&u,b,1,&n)==DW_PIO_OK && !n && !m.writes);
    setup(&u,&m,2,4);m.lsr=0x1f;
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_OK && !n && m.rbr==64);
    CHECK(u.overruns==64 && u.parity==64 && u.framing==64 && u.breaks==64);
    setup(&u,&m,2,4);m.fail_at=3;
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_ACCESS && !n && u.access_errors==1);
    setup(&u,&m,2,4);m.fail_at=1;
    CHECK(dw_uart_transmit(&u,b,1,&n)==DW_PIO_ACCESS && !m.writes);
    setup(&u,&m,2,4);u.mapped_length=27;
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_INVALID && !m.reads);
    setup(&u,&m,0,4);
    CHECK(dw_uart_transmit(&u,b,1,&n)==DW_PIO_INVALID && !m.writes && !m.reads);
    setup(&u,&m,2,4);m.lsr=0x25;m.clear_errors=1;
    CHECK(dw_uart_transmit(&u,b,1,&n)==DW_PIO_OK && n==1 && u.saved_lsr_errors==4);
    CHECK(dw_uart_receive(&u,b,1,&n)==DW_PIO_OK && n==1 && m.rbr==2 && u.parity==1);
    CHECK(dw_uart_integer_divisor(48000000,3000000,&divisor) && divisor==1);
    CHECK(!dw_uart_integer_divisor(48000001,3000000,&divisor));
    CHECK(!dw_uart_integer_divisor(1000000,3000000,&divisor));
    CHECK(!dw_uart_integer_divisor(UINT64_MAX,1,&divisor));
    CHECK(!dw_uart_integer_divisor(0,3000000,&divisor));
    CHECK(!dw_uart_integer_divisor(48000000,0,&divisor));
    CHECK(!dw_uart_integer_divisor(48000000,3000000,0));
    printf("PASS UART model: %u assertions, 0 failures\n",checks);return 0;
}
