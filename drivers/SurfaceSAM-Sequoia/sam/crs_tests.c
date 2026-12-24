#include "acpi_crs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { checks++; if(!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(1); } } while(0)
static uint8_t uart[4096],gpio[4096],sam[4096],bad[4096];
static surface_crs output;
static size_t load(const char *dir,const char *name,uint8_t *b) {
    char path[1024];FILE *f;size_t n;
    CHECK(snprintf(path,sizeof(path),"%s/%s",dir,name)>0);
    f=fopen(path,"rb");CHECK(f!=0);n=fread(b,1,4096,f);CHECK(feof(f) && !ferror(f));fclose(f);return n;
}
static int zeroed(const surface_crs *r) {
    const uint8_t *p=(const uint8_t *)r;size_t i;
    for(i=0;i<sizeof(*r);i++) if(p[i]) return 0;
    return 1;
}
static void rejects(const uint8_t *b,size_t n) {
    memset(&output,0xaa,sizeof(output));
    CHECK(surface_crs_parse(b,n,&output)!=SURFACE_CRS_OK);CHECK(zeroed(&output));
}
static void truncated(const uint8_t *b,size_t n) {size_t i;for(i=0;i<n;i++)rejects(b,i);}
int main(int argc,char **argv) {
    size_t nu,ng,ns,i,j;uint32_t rng=0x87654321;unsigned sum;
    CHECK(argc==2);
    nu=load(argv[1],"uart-crs.bin",uart);ng=load(argv[1],"gpio-crs.bin",gpio);ns=load(argv[1],"sam-sbuf.bin",sam);
    CHECK(surface_crs_parse(uart,nu,&output)==SURFACE_CRS_OK);
    CHECK(output.memory_count==2 && output.irq_count==1 && !output.uart_count && !output.gpio_count);
    CHECK(output.memory[0].base==0xfedc9000 && output.memory[1].base==0xfedc7000);
    CHECK(output.memory[0].length==4096 && output.memory[0].writable==1);
    CHECK(output.irq[0].number==3 && output.irq[0].flags==1 && !output.irq[0].extended);
    CHECK(surface_crs_parse(gpio,ng,&output)==SURFACE_CRS_OK);
    CHECK(output.memory_count==2 && output.irq_count==1 && output.irq[0].number==7);
    CHECK(output.memory[0].base==0xfed81500 && output.memory[0].length==0x300);
    CHECK(output.memory[1].base==0xfed81200 && output.memory[1].length==0x100);
    CHECK(output.irq[0].extended && output.irq[0].flags==0x0d);
    CHECK(surface_crs_parse(sam,ns,&output)==SURFACE_CRS_OK);
    CHECK(output.uart_count==1 && output.gpio_count==2);
    CHECK(surface_sam_interrupt(&output)==&output.gpio[0]);
    { surface_crs swapped=output; swapped.gpio[0]=output.gpio[1]; swapped.gpio[1]=output.gpio[0];
      CHECK(surface_sam_interrupt(&swapped)==&swapped.gpio[1]);
      swapped.gpio[0]=swapped.gpio[1]; CHECK(!surface_sam_interrupt(&swapped)); }
    CHECK(!strcmp(output.uart.source,"\\_SB.FUR0") && output.uart.baud==0);
    CHECK(output.uart.revision==2 && output.uart.general_flags==2 && output.uart.flags==0x35);
    CHECK(output.uart.rx_size==32 && output.uart.tx_size==32 && output.uart.lines==0xc0 && !output.uart.parity);
    CHECK(output.gpio[0].type==0 && output.gpio[0].flags==0x19 && output.gpio[0].pin_count==1 && output.gpio[0].pins[0]==7);
    CHECK(output.gpio[1].type==1 && output.gpio[1].flags==9 && output.gpio[1].pins[0]==7);
    CHECK(!strcmp(output.gpio[0].source,"\\_SB.GPIO") && output.gpio[0].pin_config==3);
    /* Static SBUF's baud=0 is not the _INI-initialized runtime value. */
    memcpy(bad,sam,ns);bad[12]=0xc0;bad[13]=0xc6;bad[14]=0x2d;
    CHECK(surface_crs_parse(bad,ns,&output)==SURFACE_CRS_OK && output.uart.baud==3000000);
    truncated(uart,nu);truncated(gpio,ng);truncated(sam,ns);
    rejects(0,ns);rejects(sam,4097);CHECK(surface_crs_parse(sam,ns,0)==SURFACE_CRS_INVALID);
    memcpy(bad,sam,ns);bad[1]=255;bad[2]=255;rejects(bad,ns);
    memcpy(bad,sam,ns);bad[10]=9;rejects(bad,ns);
    memcpy(bad,sam,ns);bad[10]=255;bad[11]=255;rejects(bad,ns);
    memcpy(bad,sam,ns);bad[3]=9;rejects(bad,ns);
    memcpy(bad,sam,ns);bad[5]=1;rejects(bad,ns);
    memcpy(bad,sam,ns);bad[31]=1;rejects(bad,ns); /* no terminal NUL */
    memcpy(bad,sam,ns);bad[24]=0;rejects(bad,ns); /* embedded NUL */
    memcpy(bad,sam,ns);bad[32+14]=22;rejects(bad,ns); /* pin table in header */
    memcpy(bad,sam,ns);bad[32+17]=24;rejects(bad,ns); /* odd pin table size */
    memcpy(bad,sam,ns);bad[32+21]=1;rejects(bad,ns); /* vendor region absent */
    memcpy(bad,sam,ns);bad[32+19]=10;rejects(bad,ns); /* vendor header overlap */
    memcpy(bad,sam,ns);bad[32+4]=2;rejects(bad,ns); /* unsupported connection */
    memcpy(bad,sam,ns);bad[ns]=0;rejects(bad,ns+1); /* trailing bytes */
    memcpy(bad,uart,nu);bad[0]=0x30;rejects(bad,nu); /* alternative dependencies */
    memcpy(bad,uart,nu);bad[4+4]=0xff;bad[4+5]=0xff;bad[4+6]=0xff;bad[4+7]=0xff;
    rejects(bad,nu); /* 32-bit memory range overflows */
    memcpy(bad,uart,nu);memcpy(bad+16,bad+4,12);rejects(bad,nu); /* aliases */
    memcpy(bad,uart,nu);sum=0;for(i=0;i<nu-1;i++)sum+=bad[i];bad[nu-1]=(uint8_t)(0u-sum);
    CHECK(surface_crs_parse(bad,nu,&output)==SURFACE_CRS_OK);
    bad[nu-1]=(uint8_t)(bad[nu-1]==1?2:1);rejects(bad,nu);
    memcpy(bad,sam,32);memcpy(bad+32,sam,32);bad[64]=0x79;bad[65]=0;
    CHECK(surface_crs_parse(bad,66,&output)==SURFACE_CRS_CAPACITY && zeroed(&output));
    {const uint8_t many_irqs[]={0x22,0xff,0xff,0x79,0};
     CHECK(surface_crs_parse(many_irqs,sizeof(many_irqs),&output)==SURFACE_CRS_CAPACITY && zeroed(&output));}
    /* Every individual bit mutation, with failure output isolation. */
    for(i=0;i<ns;i++)for(j=0;j<8;j++) {
        surface_crs_status status;memcpy(bad,sam,ns);bad[i]^=(uint8_t)(1u<<j);
        status=surface_crs_parse(bad,ns,&output);
        CHECK(status==SURFACE_CRS_OK || zeroed(&output));
    }
    for(i=0;i<100000;i++) {
        size_t n=(i%128)+1;surface_crs_status status;
        for(j=0;j<n;j++){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;bad[j]=(uint8_t)rng;}
        status=surface_crs_parse(bad,n,&output);
        CHECK(status==SURFACE_CRS_OK || zeroed(&output));
    }
    printf("PASS CRS: %u assertions, 0 failures (captured constant buffers + malformed fixtures)\n",checks);
    return 0;
}
