// 24H241 private GLD host. No Apple system installation or cache edits.
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <dlfcn.h>
typedef uint8_t *P;
typedef uint32_t U;
typedef uint16_t H;
#define AT(p,n,t) (*(t*)((P)(p)+(n)))
#define PTR(p,n) AT(p,n,P)
#define WORD(p,n) AT(p,n,U)
enum { raw, building, ready, published, stopped, dead };
typedef struct {
    H count,cap;
    U *ids;
    P context;
    P *held;
    U limit,used;
    P renderer;
    H n;
    P *handle;
    H *index;
    U *intent;
} List;
typedef struct { U id,cost; P shared; } Slot;
typedef struct {
    P block[17];
    U state,invalid,last,managed;
    U intent[10];
    Slot slot[256], next[256];
    H map[256];
    // Exclusive context ownership. Never refund a mutable command-list value.
    U charged,ceilingKiB;
} Tail;
#define T(r) ((Tail*)((r)+0x31f0))
#define L(r) ((List*)((r)+0x3080))
_Static_assert(offsetof(List,intent)==72 && sizeof(List)==80,"layout");
_Static_assert(sizeof(Tail)<=0x2600,"tail");
extern void init(P,P),term(P),discard(P),config(P,P,P),reset(List*),originalBegin(List*),originalBind(List*,P,U);
extern void originalSubmit(P,U),poolOptions(P,U,U,U,U);
extern uint64_t resident(P);
extern U mercurySubmit(P),add(List*,P,U);
extern P keep(P),allocate(size_t,size_t);
extern void drop(P),dispose(P);
extern uint64_t ledger __attribute__((visibility("hidden")));
typedef int (*Create)(P,P*,P,P,P,P);
typedef int (*Destroy)(P);
static const H sizes[]={291*8,291*2,256*8,0x208,0x208,0x208,0x208,0x208,
    0x1440,0x840,0x1c0,0xa0,0x50,0xf8,0x1040,0x30,0x100};
static void fail(P r) {
    T(r)->invalid=1;
    if(!WORD(r,0x74)) WORD(r,0x74)=0x505;
}
// Bound the software working set by both configured capacities. No free-space query.
static U ceiling(P r){
    P d=PTR(r,8);
    uint64_t a=AT(d,0x2f8,uint64_t), b=AT(d,0x300,uint64_t);
    uint64_t k=(a<b?a:b)>>10;
    return k && k<=524288 ? (U)k : 0;
}
U budget(P r,U mib) {
    return mib==512 ? ceiling(r) : (mib<<10)-524288u;
}
void initialize(P r,P pix) {
    Tail *t=T(r);
    t->managed=WORD(PTR(r,16),0x17c)==512;
    if(t->managed){
        t->ceilingKiB=ceiling(r);
        if(!t->ceilingKiB)return;
    }
    for(U i=0;i<17;i++){
        t->block[i]=allocate(1,sizes[i]);
        if(!t->block[i]){
            while(i) dispose(t->block[--i]);
            return;
        }
    }
    t->intent[0]=0x12800000;
    t->intent[8]=0x3ffff004;
    t->state=building;
    init(r,pix);
    List *l=L(r);
    t->state=(!t->invalid && l->context==r && l->renderer==r && l->n==291 &&
        l->cap==256 && l->held==(P*)t->block[2] && l->handle==(P*)t->block[0] &&
        l->index==(H*)t->block[1] && l->ids && (!t->managed || l->limit==t->ceilingKiB)) ? ready:stopped;
}
P pool(P r){
    P p=T(r)->block[15];
    PTR(p,8)=PTR(r,16);
    AT(p,16,uint64_t)=0x100000000008000ULL;
    poolOptions(p,0x40000,0x40000,0,5);
    return p;
}
void populate(P r,P c,P f){if(T(r)->state==ready) config(r,c,f);}
static void releaseCharge(U);
void terminate(P r){
    Tail *t=T(r);
    if(t->state==dead)return;
    if(t->managed && t->state==published &&
       (L(r)->used!=t->charged || L(r)->limit!=t->ceilingKiB))fail(r);
    if(t->state==published && !t->invalid) term(r);
    else if(t->state!=raw && t->state!=dead) discard(r);
    releaseCharge(t->charged);
    t->charged=0;
    t->state=dead;
}
// All six lazy blitter callers use the same share slot. The native
// interface lock cannot protect construction of the interface itself.
// Initialize it once before Mercury publishes this share group. Teardown
// remains with glrTerminateShareGroup, the existing owner of +0x220.
extern void originalShare(P,P);
extern P makeBlitter(P,P);
void initializeShare(P s,P data){
    originalShare(s,data);
    if(!WORD(s,0x12c) && PTR(s,0x228) && !PTR(s,0x220))
        PTR(s,0x220)=makeBlitter(PTR(s,0x228),s);
}
#include "Compat.inc"
extern int ownerMatches(Create,void *);
int gldCreateContext(P s,P *out,P pix,P cfg,P a,P b){
    if(!out)return 0x271f;
    *out=0;
    if(!s || !PTR(s,0x220))return 0x271f;
    void *h=dlopen("/System/Library/PrivateFrameworks/GPUSupport.framework/Versions/A/Libraries/libGPUSupportMercury.dylib",RTLD_NOLOAD|RTLD_FIRST|RTLD_NOW);
    if(!h) return 0x271f;
    Create create=(Create)dlsym(h,"gldCreateContext");
    Destroy destroy=(Destroy)dlsym(h,"gldDestroyContext");
    P r=0;
    int err=0x271f;
    void *g=dlopen("/System/Library/Frameworks/OpenGL.framework/Versions/A/Libraries/libGLImage.dylib",RTLD_NOLOAD|RTLD_FIRST|RTLD_NOW);
    void *processor=g?dlsym(g,"glgCreateProcessor"):0;
    if(create && destroy && create!=gldCreateContext && processor){
        if(ownerMatches(create,processor))err=create(s,&r,pix,cfg,a,b);
        else if(stockABI(create,processor)){
            Services v;
            void *io=dlopen("/System/Library/PrivateFrameworks/IOAccelerator.framework/Versions/A/IOAccelerator",RTLD_NOLOAD|RTLD_FIRST|RTLD_NOW);
            if(io && resolve(&v,io,g))err=checkedCreate(&v,s,&r,pix,cfg,a,b);
            if(io)dlclose(io);
        }
        if(!err && r && T(r)->state==ready && !T(r)->invalid && PTR(r,16)==s && PTR(r,32)==cfg){
            T(r)->state=published;
            *out=r;
        }else{
            if(r) destroy(r);
            if(!err) err=0x271f;
        }
    }
    if(g) dlclose(g);
    dlclose(h);
    return err;
}
// Called after both stock comparisons and before first commit. Exclusive list.
// All fallible tests precede the successful CAS. Charge only distinct IDs.
static uint64_t priceKiB(uint64_t bytes){
    return (bytes>>10)+!!(bytes&1023);
}
static int charge(List*l,U cost){
    Tail*t=T(l->context);
    if(l->limit!=t->ceilingKiB || l->used!=t->charged)return 0;
    uint64_t old=__atomic_load_n(&ledger,__ATOMIC_RELAXED);
    for(;;){
        U used=(U)old;
        if((used && old>>32!=l->limit) || used>l->limit || cost>l->limit-used)return 0;
        if(!cost)return 1;
        uint64_t next=((uint64_t)l->limit<<32)|(used+cost);
        if(__atomic_compare_exchange_n(&ledger,&old,next,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){
            t->charged+=cost;
            return 1;
        }
    }
}
static void releaseCharge(U amount){
    if(!amount)return;
    uint64_t old=__atomic_load_n(&ledger,__ATOMIC_RELAXED);
    do {
        if((U)old<amount)return; // never wrap or credit an inconsistent list
        uint64_t next=(U)old==amount?0:old-amount;
        if(__atomic_compare_exchange_n(&ledger,&old,next,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED))return;
    }while(1);
}
int reserve(List *l,U id,U cost,P shared,P h){
    Tail *t=T(l->context);
    if(!shared || id>>31 || !keep(h))return 0;
    if(!t->managed)return 1;
    if(l->count>=256 || l->cap!=256 || !charge(l,cost)){drop(h);return 0;}
    t->slot[l->count]=(Slot){id,cost,shared};
    return 1;
}
static U writeBit(List*l,U b){return (l->intent[b/32]>>(b%32))&1;}
extern P mapping(P,P*);
static bool validate(List*l,bool checkPacket){
    Tail*t=T(l->context);
    if(l->used!=t->charged || l->limit!=t->ceilingKiB)return false;
    if(l->count>256 || l->cap!=256 || l->n!=291 || l->used>l->limit) return false;
    U sum=0;
    for(U i=0;i<l->count;i++){
        Slot s=T(l->context)->slot[i];
        if(!l->held[i] || !s.shared || s.cost>l->used-sum) return false;
        P shared=0,client=mapping(l->held[i],&shared);
        if(!client || priceKiB(resident(l->held[i]))>s.cost ||
            shared!=s.shared || WORD(client,256)!=s.id ||
            (checkPacket && (l->ids[i]&0x7fffffff)!=s.id))return false;
        sum+=s.cost;
    }
    for(U b=0;b<291;b++) if(l->handle[b] &&
        (l->index[b]>=l->count || l->held[l->index[b]]!=l->handle[b] ||
         (checkPacket && writeBit(l,b) && !(l->ids[l->index[b]]>>31)))) return false;
    return sum==l->used;
}
static bool valid(List*l){return validate(l,true);}
void submit(P r,U token){
    Tail*t=T(r);
    if(t->managed && (t->invalid || !valid(L(r)) || t->state==building)){
        fail(r);
        return;
    }
    originalSubmit(r,token);
}
U rotate(P r){
    U result=mercurySubmit(r);
    T(r)->last=result;
    if(result && T(r)->managed)fail(r);
    return result;
}
void bind(List*l,P h,U b){
    P r=l->context;
    Tail*t=T(r);
    if(!t->managed){originalBind(l,h,b);return;}
    if(t->invalid || b>=291){fail(r);return;}
    if(l->handle[b]==h) return;
    if(!h){l->handle[b]=0;return;}
    U w=writeBit(l,b);
    U i=add(l,h,w);
    if(i==65535 && t->state==published &&
       (PTR(r,0xd68)!=PTR(r,0x3100) || PTR(r,0x1168)!=PTR(r,0x3108))){
        if(!keep(h)){fail(r);return;}
        submit(r,2);
        if(!t->invalid && !t->last) i=add(l,h,w);
        drop(h);
    }
    if(i>=l->count || l->held[i]!=h){fail(r);return;}
    l->handle[b]=h;
    l->index[b]=i;
}
// Transfer ownership of each surviving slot. Native reset releases only retired
// entries. No re-pricing or extra temporary references, no allocation on renewal.
void begin(List*l){
    Tail*t=T(l->context);
    if(!t->managed){originalBegin(l);return;}
    if(!l->cap){reset(l);return;}
    // The outgoing ID vector belongs to the submitted command buffer.
    if(t->invalid || !validate(l,false)){fail(l->context);return;}
    for(U i=0;i<l->count;i++) t->map[i]=65535;
    U n=0,used=0,prior=l->used;
    for(U b=0;b<291;b++) if(l->handle[b]){
        H old=l->index[b], i=t->map[old];
        if(i==65535){
            t->map[old]=i=n++;
            t->next[i]=t->slot[old];
            used+=t->slot[old].cost;
            l->held[old]=0;
        }
        t->next[i].id|=writeBit(l,b)<<31;
        l->index[b]=i;
    }
    reset(l);
    for(U b=0;b<291;b++) if(l->handle[b]) l->held[l->index[b]]=l->handle[b];
    for(U i=0;i<n;i++){
        Slot s=t->next[i];
        l->ids[i]=s.id;
        s.id&=0x7fffffff;
        t->slot[i]=s;
        __atomic_fetch_add(&WORD(s.shared,24),1,__ATOMIC_SEQ_CST);
    }
    l->count=n;
    l->used=used;
    t->charged=used;
    releaseCharge(prior-used);
}

#include "Writer.inc"

// Draw.s uses these fields before entering the original draw implementation.
_Static_assert(offsetof(List,count)==0 && sizeof(((List *)0)->count)==2,"draw count");
_Static_assert(offsetof(Tail,invalid)==0x8c && offsetof(Tail,managed)==0x94,"draw state");
