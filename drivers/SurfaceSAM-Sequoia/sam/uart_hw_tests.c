#include "dw_uart_hw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); exit(1); } } while (0)
typedef struct { uint32_t ctr,cpr,ucv,dlf,usr,lsr,lcr,ier,mcr,dll,dlh; unsigned calls,fail,writes,forbidden; } device;
static int read_io(void *context, size_t at, unsigned width, uint32_t *value) {
    device *d = context;
    CHECK(width==1 || width==4);
    if (++d->calls == d->fail) return 0;
    switch (at) {
    case 0xfc:*value=d->ctr;break; case 0xf4:*value=d->cpr;break; case 0xf8:*value=d->ucv;break;
    case 0xc0:*value=d->dlf;break; case 0x7c:*value=d->usr;break; case 20:*value=d->lsr;break;
    case 12:*value=d->lcr;break; case 16:*value=d->mcr;break;
    case 0:CHECK(d->lcr&0x80);*value=d->dll;break;
    case 4:*value=(d->lcr&0x80)?d->dlh:d->ier;break;
    default: CHECK(0);
    }
    return 1;
}
static int write_io(void *context, size_t at, unsigned width, uint32_t value) {
    device *d=context;
    CHECK(width==1 || width==4);
    if (++d->calls == d->fail) return 0;
    ++d->writes;
    switch (at) {
    case 0:CHECK(d->lcr&0x80);d->dll=value;break;
    case 4:if(d->lcr&0x80)d->dlh=value;else d->ier=value;break;
    case 12:d->lcr=value;break; case 16:d->mcr=value;break;
    default:d->forbidden++;CHECK(0);
    }
    return 1;
}
static void setup(dw_uart *u,device *d) {
    memset(u,0,sizeof(*u));memset(d,0,sizeof(*d));
    u->mapped_length=4096;u->reg_shift=2;u->access_width=1;u->verified=1;
    u->read=read_io;u->write=write_io;u->context=d;
    d->ctr=0x44570110;d->cpr=0x000f1012;d->ucv=0x3430302a;d->lsr=0x60;
    d->lcr=3;d->mcr=3;d->ier=0;d->dll=26;d->dlh=1;
}
int main(void) {
    dw_uart u;device d;dw_uart_saved saved;unsigned calls;
    setup(&u,&d);
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_OK);
    calls=d.calls;
    CHECK(saved.active && d.dll==1 && d.dlh==0 && d.lcr==3 && d.mcr==0x23 && !d.ier);
    CHECK(dw_uart_hw_interrupts(&u,1,1) && d.ier==15);
    CHECK(dw_uart_hw_interrupts(&u,1,0) && d.ier==13);
    CHECK(dw_uart_hw_interrupts(&u,0,0) && d.ier==0);
    unsigned writes = d.writes;
    d.usr = 1;
    CHECK(dw_uart_hw_restore_status(&u,&saved)==DW_SETUP_BUSY && d.writes==writes);
    CHECK(saved.touched && saved.dll==26 && saved.dlh==1);
    d.usr = 0;
    CHECK(dw_uart_hw_restore(&u,&saved));
    CHECK(d.dll==26 && d.dlh==1 && d.lcr==3 && d.mcr==3 && !d.ier && !d.forbidden);
    for(unsigned fail=1;fail<=calls;fail++) {
        setup(&u,&d);d.fail=fail;
        CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)!=DW_SETUP_OK);
        CHECK(d.calls<100 && !d.forbidden);
        CHECK(d.dll==26 && d.dlh==1 && d.lcr==3 && d.mcr==3 && !d.ier);
    }
    setup(&u,&d);d.ctr=0;
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_COMPONENT && !d.writes);
    setup(&u,&d);d.usr=1;
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_BUSY && !d.writes);
    setup(&u,&d);d.lsr=0x61;
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_BUSY && !d.writes);
    setup(&u,&d);d.dlf=1;
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_FRACTIONAL && !d.writes);
    setup(&u,&d);d.lcr=0x83;
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_FORMAT && !d.writes);
    setup(&u,&d);u.verified=0;
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,3000000)==DW_SETUP_PROFILE && !d.calls);
    setup(&u,&d);
    CHECK(dw_uart_hw_prepare(&u,&saved,48000000,2999999)==DW_SETUP_PROFILE && !d.calls);
    printf("PASS UART setup: %u checks; modeled MMIO, no hardware proof\n",checks);
    return 0;
}
