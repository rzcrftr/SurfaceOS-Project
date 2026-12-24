// Private GLD host only, archived x86_64h 24H241 ABI. Do not patch dyld.
// ShareGroup has a fully initialized GLImage processor. Its +0x20 points
// at the dispatch_once shared table. No second copy of that global state.
extern int stockABI(Create,void *);
typedef struct {
    P (*make)(P);
    void (*release)(P);
    int (*side)(P,P*,uint64_t*);
    int (*fences)(P,P*,uint64_t*,P*,uint64_t*);
    P (*queue)(const char*,P);
    void (*width)(P,long);
    P (*group)(void);
    void (*drop)(P);
    void (*freeProcessor)(P);
    void (*takeLock)(P,int);
    int (*lock)(P),(*unlock)(P);
    P concurrent;
} Services;
static int resolve(Services *v,void *io,void *g){
#define LOAD(h,field,key) if(!(v->field=dlsym(h,#key)))return 0
    LOAD(io,make,IOAccelGLContextCreate);
    LOAD(io,release,IOAccelGLContextRelease);
    LOAD(io,side,IOAccelGLContextGetSidebandBuffer);
    LOAD(io,fences,IOAccelGLContextGetFenceBuffer);
    LOAD(g,freeProcessor,glgDestroyProcessor);
    LOAD(g,takeLock,glgSetTakeLock);
    LOAD(RTLD_DEFAULT,queue,dispatch_queue_create);
    LOAD(RTLD_DEFAULT,width,dispatch_queue_set_width);
    LOAD(RTLD_DEFAULT,group,dispatch_group_create);
    LOAD(RTLD_DEFAULT,drop,dispatch_release);
    LOAD(RTLD_DEFAULT,concurrent,_dispatch_queue_attr_concurrent);
    LOAD(RTLD_DEFAULT,lock,pthread_mutex_lock);
    LOAD(RTLD_DEFAULT,unlock,pthread_mutex_unlock);
#undef LOAD
    return 1;
}
static P processorFor(Services *v,P shared){
    if(!shared || !PTR(shared,0x20))return 0;
    P p=allocate(1,128);
    if(!p)return 0;
    PTR(p,0x20)=PTR(shared,0x20);
    P queue=v->queue("GLImageWork",v->concurrent);
    if(!queue){dispose(p);return 0;}
    v->width(queue,16);
    P group=v->group();
    if(!group){v->drop(queue);dispose(p);return 0;}
    PTR(p,0x70)=queue;
    PTR(p,0x78)=group;
    return p;
}
static void formatFields(P r,P pix){
    U a=WORD(pix,12),b=WORD(pix,16),c=WORD(pix,20);
    r[0x49]=r[0x1239]=!!(b&8);
    r[0x4b]=!!(a&0x2000);
    r[0x4f]=!!(a&8);
    r[0x123e]=r[0x123b]=1;
    WORD(r,0x70)=3;
    uint64_t f=((a<<2)&0x2000) | ((b&8)?0xc00:0x800);
    AT(r,0x1248,uint64_t)=f&0xc00;
    if(b&16)f|=1ULL<<32;
    if(b&2)f|=16;
    if(c&0xfffffc){
        if(c&0x3fc0)f|=3;
        else if(c&0xe0000)f|=15;
        else if(c&0x1c000)f|=4;
        else if(c&0x3f00000)f|=11;
    }else if(c&0x3000000)f|=12;
    else if(c&0xc000000)f|=13;
    if(WORD(pix,28)!=1)f|=64;
    if(WORD(pix,32)!=1)f|=128;
    H mode=AT(pix,38,H);
    if(mode==1||mode==2)f|=(U)mode<<8;
    if(AT(pix,40,int16_t)>0)f|=4096;
    if(a&8)f|=0x800000;
    if(a&16)f|=1ULL<<33;
    AT(r,0x60,uint64_t)=f;
}
static int checkedCreate(Services *v,P s,P *out,P pix,P cfg,P state,P data){
    *out=0;
    if(!s||!pix||!cfg||!state||!data)return 0x271f;
    P d=PTR(s,8),lib=PTR(s,0);
    if(!d || !lib || PTR(d,0)!=lib || AT(lib,0x58,uint64_t)!=0x6ff0 ||
       !PTR(s,0x28)||!PTR(s,0x20)||WORD(d,0x2f4)!=0x1d01)return 0x271f;
    if(PTR(d,0x20)!=(P)initialize || PTR(d,0x28)!=(P)terminate ||
       PTR(d,0x100)!=(P)populate || !PTR(d,0xf8))return 0x271f;
    int err=((int(*)(P,P))PTR(d,0xf8))(d,pix);
    if(err)return err;
    U mask=WORD(pix,0x34);
    if(!mask || (mask&~WORD(d,0x23c)))return 0x2716;
    P r=allocate(1,0x6ff0);
    if(!r)return 0x271f;
    P ac=v->make(PTR(s,0x28));
    if(!ac){dispose(r);return 0x2714;}
    PTR(r,0x40)=ac;
    if(v->side(ac,&PTR(r,0x1178),&AT(r,0x1180,uint64_t)) || !PTR(r,0x1178))goto fail;
    if(v->fences(ac,&PTR(r,0x1198),&AT(r,0x11a0,uint64_t),&PTR(r,0x1188),&AT(r,0x1190,uint64_t)))goto fail;
    uint64_t count=AT(r,0x1190,uint64_t)>>6;
    if(count<32 || (count&31) || !PTR(r,0x1188))goto fail;
    AT(r,0x11b0,uint64_t)=count;
    // Acquire fallible CPU allocations before initial buffer submission.
    PTR(r,0x11a8)=allocate(1,count>>3);
    if(!PTR(r,0x11a8))goto fail;
    PTR(r,0x98)=processorFor(v,PTR(s,0x20));
    if(!PTR(r,0x98))goto fail;
    WORD(r,0x1164)=16;
    PTR(r,8)=d;
    if(mercurySubmit(r) || WORD(r,0x74) || r[0x4c])goto fail;
    if(v->lock(s+0x30))goto fail;
    if(WORD(s,0x124)==UINT32_MAX){v->unlock(s+0x30);goto fail;}
    if(++WORD(s,0x124)>=3){s[0x120]=1;v->takeLock(PTR(s,0x20),1);}
    v->unlock(s+0x30);
    WORD(r,0x50)=WORD(s,0x128);
    AT(r,0x58,uint64_t)=AT(d,0x2f8,uint64_t);
    const U cpu=*(volatile U*)0x7fffffe00020ULL;
    r[0x48]=cpu&32?64:cpu&64?128:32;
    PTR(r,0)=lib;PTR(r,16)=s;PTR(r,24)=state;PTR(r,40)=data;
    formatFields(r,pix);
    initialize(r,pix);
    WORD(cfg,0x78)=r[0x50]&128?1:3;
    populate(r,cfg,pix);
    PTR(r,32)=cfg;
    *out=r;
    return 0;
fail:
    if(PTR(r,0x98))v->freeProcessor(PTR(r,0x98));
    if(PTR(r,0x11a8))dispose(PTR(r,0x11a8));
    v->release(ac);
    dispose(r);
    return 0x271f;
}
