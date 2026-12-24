#include <stdlib.h>
// Instrument the actual candidate C. Provide stand-ins for private native callees.
#include "Native.c"
int ownerMatches(Create c,void *p){(void)c;(void)p;return 0;} /* no loader in C unit tests */
int stockABI(Create c,void *p){return 0;}
void originalShare(P a,P b){abort();}
P makeBlitter(P a,P b){abort();}
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
uint64_t ledger;
static U won,lost;
static _Thread_local U fault,attempt,live;
enum { threads=8, cycles=400, cap=24 };
typedef struct { U id,cost,refs,pad[4],gap[57],clientId; } Object;
static Object shared={.id=2,.cost=8,.clientId=2};
P allocate(size_t n,size_t k){
    if(++attempt==fault)return NULL;
    live++;
    P p=calloc(n,k);assert(p);return p;
}
void dispose(P p){assert(p && live);live--;free(p);}
static _Thread_local P reject;
P keep(P h){if(h==reject)return NULL;__atomic_add_fetch(&((Object*)h)->refs,1,__ATOMIC_RELAXED);return h;}
void drop(P h){assert(__atomic_fetch_sub(&((Object*)h)->refs,1,__ATOMIC_RELAXED));}
P mapping(P h,P*out){*out=h;return h;}
uint64_t resident(P h){return ((Object*)h)->cost*1024ull;}
void reset(List*l){
    for(U j=0;j<l->count;j++) if(l->held[j]){drop(l->held[j]);l->held[j]=0;}
    l->count=0;l->used=0;l->cap=256;
    memset(l->ids,0,1024);
}
U add(List*l,P h,U write){
    Object*o=(Object*)h;
    for(U j=0;j<l->count;j++) if((l->ids[j]&0x7fffffff)==o->id){
        l->ids[j]|=write<<31;return j;
    }
    if(l->used+o->cost>l->limit || l->count>=256 || !reserve(l,o->id,o->cost,h,h)) return 65535;
    U i=l->count++;
    l->ids[i]=o->id|(write<<31);
    l->held[i]=h;l->used+=o->cost;
    __atomic_fetch_add(&WORD(h,24),1,__ATOMIC_SEQ_CST);
    return i;
}
void init(P r,P pix){
    Tail*t=T(r);
    List*l=L(r);
    *l=(List){.context=r,.renderer=r,.ids=(U*)(r+1024),.limit=budget(r,512),
       .held=(P*)t->block[2],.n=291,.handle=(P*)t->block[0],.index=(H*)t->block[1],.intent=t->intent};
    begin(l);
}
void discard(P r){reset(L(r));for(U i=0;i<17;i++)dispose(T(r)->block[i]);}
void term(P r){discard(r);}
void config(P r,P c,P f){}
void originalBegin(List*l){abort();}
void originalBind(List*l,P p,U i){abort();}
void originalSubmit(P r,U i){abort();}
U mercurySubmit(P r){abort();}
void poolOptions(P r,U i,U j,U k,U m){}
static void *work(void *unused){
    P r=malloc(0x6ff0),dev=calloc(1,1024);assert(r && dev);
    WORD(dev,0x17c)=512;
    AT(dev,0x2f8,uint64_t)=512ull<<20;
    AT(dev,0x300,uint64_t)=cap<<10;
    for(U i=0;i<cycles;i++){
        AT(dev,0x300,uint64_t)=(i%2?cap:cap-8)<<10;
        memset(r,0,0x6ff0);
        PTR(r,8)=PTR(r,16)=dev;
        attempt=0;fault=i<17?i+1:0;
        initialize(r,0);
        if(fault){assert(!live && !T(r)->state);continue;}
        assert(T(r)->state==ready && live==17);
        T(r)->state=published;
        List*l=L(r);
        if(i%3==0)pair(l,(P)&shared,28,(P)&shared);
        else if(i%3==1)writer(l,(P)&shared,28);
        else bind(l,(P)&shared,28);
        if(!T(r)->invalid){
            __atomic_fetch_add(&won,1,__ATOMIC_RELAXED);
            bind(l,(P)&shared,272);
            for(U k=0;k<6;k++){
                sched_yield();begin(l);
                assert(l->used==8 && l->count==1 && valid(l));
            }
            l->handle[27]=l->handle[28]=l->handle[272]=0;
            begin(l);
            assert(!l->used && !l->count);
        }else{
            __atomic_fetch_add(&lost,1,__ATOMIC_RELAXED);
            assert(!l->handle[28] && !l->count && !l->used);
        }
        uint64_t snap=__atomic_load_n(&ledger,__ATOMIC_RELAXED);
        assert(!snap || ((snap>>32==cap || snap>>32==cap-8) && (U)snap<=snap>>32));
        if(l->used)assert(snap>>32==l->limit && (U)snap>=l->used);
        terminate(r);assert(!live);
    }
    free(dev);free(r);return NULL;
}
static U partial(P r,P unused){
    PTR(r,0xd68)+=8;
    fail(r);
    return 5;
}
static void rollback(void){
    P r=calloc(1,0x6ff0),dev=calloc(1,1024);
    PTR(r,8)=PTR(r,16)=dev;
    WORD(dev,0x17c)=512;
    AT(dev,0x2f8,uint64_t)=AT(dev,0x300,uint64_t)=cap<<10;
    Object other={.id=3,.cost=8,.clientId=3};
    initialize(r,0);T(r)->state=published;
    reject=(P)&other;
    assert(!pair(L(r),(P)&shared,28,reject));
    assert(!ledger && !shared.refs && !other.refs && !L(r)->count);
    terminate(r);assert(!live);reject=NULL;
    memset(r,0,0x6ff0);PTR(r,8)=PTR(r,16)=dev;
    initialize(r,0);T(r)->state=published;
    P status=dev+512,owner=dev+768;
    PTR(status,0)=owner;PTR(owner,0)=r;
    PTR(r,0xd58)=PTR(r,0xd68)=PTR(status,40)=PTR(status,48)=dev;
    PTR(r,0xd60)=dev+68;
    WORD(status,12)=16;
    assert(requestSpace(dev,status,16,1)==dev);
    assert(!requestSpace(dev,status,17,1) && T(r)->invalid);
    assert(!requestSpace(dev,status,1,1));
    assert(!space(owner,1537));
    terminate(r);assert(!live);
    memset(r,0,0x6ff0);PTR(r,8)=PTR(r,16)=dev;
    initialize(r,0);T(r)->state=published;
    PTR(r,0xd68)=dev;
    assert(runUBM(r,0,r,partial)==3 && PTR(r,0xd68)==dev);
    assert(space((P)&r,1536)==r+0x57f0);
    terminate(r);assert(!live);free(r);free(dev);
}
P stockSpace(P s,U w){abort();}
int main(void){
    rollback();
    pthread_t th[threads];
    for(U i=0;i<threads;i++)assert(!pthread_create(&th[i],NULL,work,NULL));
    for(U i=0;i<threads;i++)assert(!pthread_join(th[i],NULL));
    assert(!ledger && !shared.refs && won && won+lost==threads*(cycles-17) && shared.pad[3]==won*7);
    printf("PASS %d threads, %u admitted, %u refused, %u shared increments, refs=%u ledger=%u\n",
       threads,won,lost,shared.pad[3],shared.refs,(U)ledger);
}
P createBuffer(P s,U n,U a,U b){return NULL;}
uint64_t gpuAddress(P p){return 0;}
void releaseBuffer(P p){abort();}
U ownsSpace(P p){return 1;}
P deviceSpace(P d,P s,U n){return PTR(s,48);}
