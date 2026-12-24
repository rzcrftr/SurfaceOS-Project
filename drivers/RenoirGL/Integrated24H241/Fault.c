#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Native.c"
static int stage,count,acquired,buffers,queues,locks;
P allocate(size_t n,size_t bytes){
    if(++count==stage)return NULL;
    P x=calloc(n,bytes);assert(x);buffers++;return x;
}
void dispose(P x){assert(x&&buffers>0);buffers--;free(x);}
static P make(P x){if(stage==4)return 0;acquired++;return x;}
static void release(P x){assert(acquired==1);acquired--;}
static int side(P ac,P *p,uint64_t*n){*p=ac;*n=256;return stage==5;}
static int fences(P ac,P *p,uint64_t *n,P *q,uint64_t *k){*p=*q=ac;*n=4096;*k=stage==6?31:4096;return stage==7;}
static P queue(const char *label,P attr){assert(!strcmp(label,"GLImageWork"));if(stage==8)return 0;queues++;return attr;}
static void width(P p,long n){assert(p&&n==16);}
static P group(void){return stage==9?NULL:(P)1;}
static void dropQ(P p){assert(p&&queues==1);queues--;}
static void freeProcessor(P p){dropQ(PTR(p,0x70));dispose(p);}
static int lock(P p){locks++;return 1;}
U mercurySubmit(P r){assert(PTR(r,0x98)&&PTR(r,0x11a8));return stage==10;}
static int check(P a,P b){return 0;}
void init(P a,P b){abort();}
void discard(P p){abort();}
void term(P p){abort();}
void config(P a,P b,P c){abort();}
uint64_t ledger;
int main(void){
    Services s={.make=make,.release=release,.side=side,.fences=fences,.queue=queue,.width=width,.group=group,.drop=dropQ,.freeProcessor=freeProcessor,.lock=lock,.concurrent=(P)1};
    _Alignas(16) unsigned char d[1024]={0},lib[256]={0},sg[512]={0},pix[256]={0},proc[128]={0};
    PTR(sg,8)=d;PTR(sg,0)=PTR(d,0)=lib;AT(lib,0x58,uint64_t)=0x6ff0;
    PTR(sg,0x28)=d;PTR(sg,0x20)=proc;PTR(proc,0x20)=lib;
    WORD(d,0x2f4)=0x1d01;WORD(d,0x23c)=WORD(pix,0x34)=1;
    PTR(d,0x20)=(P)initialize;PTR(d,0x28)=(P)terminate;PTR(d,0x100)=(P)populate;PTR(d,0xf8)=(P)check;
    WORD(sg,0x124)=1;
    for(stage=1;stage<=11;stage++){
        count=0;P out=(P)1;
        int e=checkedCreate(&s,sg,&out,pix,d,d,d);
        assert(!out&&e==(stage==4?0x2714:0x271f));
        assert(!acquired&&!queues&&!buffers&&WORD(sg,0x124)==1);
        printf("failure %d status %#x outstanding 0\n",stage,e);
    }
    assert(locks==1);
}
