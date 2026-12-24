#include "acpi_crs.h"

const surface_crs_gpio *surface_sam_interrupt(const surface_crs *r) {
    const surface_crs_gpio *irq = NULL;
    if (!r || r->uart_count != 1 || r->gpio_count > SURFACE_CRS_GPIOS) return NULL;
    for (unsigned i = 0; i < r->gpio_count; ++i) {
        if (r->gpio[i].type != 0) continue;
        if (irq || r->gpio[i].pin_count != 1) return NULL;
        irq = &r->gpio[i];
    }
    return irq;
}
#include <string.h>
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)u16(p) | ((uint32_t)u16(p+2) << 16); }
static int source_path(const uint8_t *b, size_t n, char *out) {
    size_t i;
    if (!n || n > SURFACE_CRS_PATH || b[n-1] != 0 || n == 1) return 0;
    for (i=0; i+1<n; ++i) {
        uint8_t c=b[i];
        if (!((c>='A' && c<='Z') || (c>='0' && c<='9') ||
              c=='_' || c=='\\' || c=='.' || c=='^')) return 0;
    }
    /* All bytes fit the fixed destination after the explicit check above.
     * A bounded copy also avoids an unverified SDK-generated __memcpy_chk KPI. */
    for (i=0;i<n;++i) out[i]=(char)b[i];
    return 1;
}
static surface_crs_status memory32(const uint8_t *p, size_t n, surface_crs *r) {
    surface_crs_memory *m;
    uint32_t base, length; unsigned i;
    if (n!=9 || (p[0]&~1u)) return SURFACE_CRS_INVALID;
    base=u32(p+1); length=u32(p+5);
    if (!length || (uint64_t)base+length>0x100000000ULL) return SURFACE_CRS_INVALID;
    for (i=0;i<r->memory_count;++i) {
        const surface_crs_memory *old=&r->memory[i];
        if ((uint64_t)base < (uint64_t)old->base+old->length &&
            (uint64_t)old->base < (uint64_t)base+length) return SURFACE_CRS_INVALID;
    }
    if (r->memory_count==SURFACE_CRS_MEMORIES) return SURFACE_CRS_CAPACITY;
    m=&r->memory[r->memory_count++]; m->base=base; m->length=length; m->writable=p[0];
    return SURFACE_CRS_OK;
}
static surface_crs_status irq(const uint8_t *p, size_t n, int extended, surface_crs *r) {
    unsigned i, count;
    if (extended) {
        if (n<2 || !p[1]) return SURFACE_CRS_INVALID;
        count=p[1];
        if (n<2u+4u*count) return SURFACE_CRS_TRUNCATED;
        /* External interrupt resource sources require a resolver not present yet. */
        if (n!=2u+4u*count) return SURFACE_CRS_UNSUPPORTED;
        if (p[0]&0xe0) return SURFACE_CRS_INVALID;
        for (i=0;i<count;++i) {
            surface_crs_irq *v;
            if (r->irq_count==SURFACE_CRS_IRQS) return SURFACE_CRS_CAPACITY;
            v=&r->irq[r->irq_count++];v->number=u32(p+2+4*i);v->flags=p[0];v->extended=1;
        }
    } else {
        uint16_t mask;
        if ((n!=2 && n!=3) || !(mask=u16(p))) return SURFACE_CRS_INVALID;
        if (n==3 && (p[2]&~0x39u)) return SURFACE_CRS_INVALID;
        for (i=0;i<16;++i) if (mask & (1u<<i)) {
            surface_crs_irq *v;
            if (r->irq_count==SURFACE_CRS_IRQS) return SURFACE_CRS_CAPACITY;
            v=&r->irq[r->irq_count++];v->number=i;v->flags=n==3?p[2]:1;v->extended=0;
        }
    }
    return SURFACE_CRS_OK;
}
static surface_crs_status uart(const uint8_t *d, size_t n, surface_crs *r) {
    surface_crs_uart *u=&r->uart; size_t data_length, source;
    if (n<22) return SURFACE_CRS_TRUNCATED;
    if ((d[3]!=1 && d[3]!=2) || d[5]!=3 || d[9]!=1) return SURFACE_CRS_UNSUPPORTED;
    data_length=u16(d+10);
    if (data_length<10 || data_length>n-12) return SURFACE_CRS_INVALID;
    source=12+data_length;
    if (r->uart_count) return SURFACE_CRS_CAPACITY;
    if (!source_path(d+source,n-source,u->source)) return SURFACE_CRS_INVALID;
    u->revision=d[3];u->source_index=d[4];u->general_flags=d[6];u->flags=u16(d+7);
    u->baud=u32(d+12);u->rx_size=u16(d+16);u->tx_size=u16(d+18);
    u->parity=d[20];u->lines=d[21];u->vendor_length=(uint16_t)(data_length-10);
    r->uart_count=1;return SURFACE_CRS_OK;
}
static surface_crs_status gpio(const uint8_t *d, size_t n, surface_crs *r) {
    surface_crs_gpio *g; size_t pins, source, vendor, vendor_length, source_end, count, i;
    if (n<23) return SURFACE_CRS_TRUNCATED;
    if (d[3]!=1 || d[4]>1) return SURFACE_CRS_UNSUPPORTED;
    pins=u16(d+14);source=u16(d+17);vendor=u16(d+19);vendor_length=u16(d+21);
    if (pins<23 || pins>=source || source>=n || (source-pins)%2) return SURFACE_CRS_INVALID;
    count=(source-pins)/2;
    if (count>SURFACE_CRS_PINS || r->gpio_count==SURFACE_CRS_GPIOS) return SURFACE_CRS_CAPACITY;
    if (vendor_length) {
        if (vendor<=source || vendor>n || vendor_length!=n-vendor) return SURFACE_CRS_INVALID;
        source_end=vendor;
    } else {
        if (vendor && vendor!=n) return SURFACE_CRS_INVALID;
        source_end=n;
    }
    g=&r->gpio[r->gpio_count];
    if (!source_path(d+source,source_end-source,g->source)) return SURFACE_CRS_INVALID;
    g->type=d[4];g->general_flags=u16(d+5);g->flags=u16(d+7);g->pin_config=d[9];
    g->drive_strength=u16(d+10);g->debounce=u16(d+12);g->source_index=d[16];
    g->pin_count=(uint8_t)count;g->vendor_length=(uint16_t)vendor_length;
    for (i=0;i<count;++i) g->pins[i]=u16(d+pins+2*i);
    r->gpio_count++;return SURFACE_CRS_OK;
}
static surface_crs_status parse(const uint8_t *b, size_t n, surface_crs *r) {
    size_t pos=0, length, header; surface_crs_status status;
    while (pos<n) {
        uint8_t tag=b[pos];
        if (tag&0x80) {
            if (n-pos<3) return SURFACE_CRS_TRUNCATED;
            header=3;length=u16(b+pos+1);
        } else { header=1;length=tag&7; }
        if (length>n-pos-header) return SURFACE_CRS_TRUNCATED;
        if (tag==0x79) {
            size_t i; unsigned sum=0;
            if (pos+2!=n) return SURFACE_CRS_INVALID;
            if (b[pos+1]) {
                for (i=0;i<n;++i) sum+=b[i];
                if (sum&255) return SURFACE_CRS_CHECKSUM;
            }
            return SURFACE_CRS_OK;
        }
        switch (tag) {
        case 0x22:case 0x23: status=irq(b+pos+header,length,0,r);break;
        case 0x86: status=memory32(b+pos+header,length,r);break;
        case 0x89: status=irq(b+pos+header,length,1,r);break;
        case 0x8c: status=gpio(b+pos,header+length,r);break;
        case 0x8e: status=uart(b+pos,header+length,r);break;
        default:return SURFACE_CRS_UNSUPPORTED;
        }
        if (status!=SURFACE_CRS_OK) return status;
        pos+=header+length;
    }
    return SURFACE_CRS_TRUNCATED;
}
surface_crs_status surface_crs_parse(const uint8_t *b, size_t n, surface_crs *out) {
    surface_crs r;surface_crs_status status;
    if (!out) return SURFACE_CRS_INVALID;
    memset(out,0,sizeof(*out));
    if (!b || n<2 || n>SURFACE_CRS_LIMIT) return SURFACE_CRS_INVALID;
    memset(&r,0,sizeof(r));status=parse(b,n,&r);
    if (status==SURFACE_CRS_OK) *out=r;
    return status;
}
