// Called from the statically linked writer sites. No rollover after partial
// encoding. Leave old slots charged until the native batch owner retires them.
extern P mapping(P,P*);

static void report(P r){if(!WORD(r,0x74)) WORD(r,0x74)=0x505;}
static int attemptBind(List*l,P h,U b){
    if(T(l->context)->invalid || b>=291 || !h) return 0;
    if(l->handle[b]==h) return l->index[b]<l->count && l->held[l->index[b]]==h;
    U i=add(l,h,writeBit(l,b));
    if(i>=l->count || l->held[i]!=h)return 0;
    l->handle[b]=h;
    l->index[b]=i;
    return 1;
}
int writer(List*l,P h,U b){
    if(!T(l->context)->managed){originalBind(l,h,b);return 1;}
    if(attemptBind(l,h,b))return 1;
    fail(l->context);return 0;
}
// Root clear preflight precedes edits, no temporary resource ownership.
int earlyClear(List*l,P h,U b){
    if(attemptBind(l,h,b))return 1;
    report(l->context);return 0;
}
// Adjacent two-input binds: validate, retain, reserve once, commit both.
// Keep IDs, owner arrays, writes, and both handles untouched on failure.
typedef struct {P h,shared;U cost,id,b,i;bool fresh;} Plan;
static int plan(List*l,Plan*p,Plan*prev,U*n,U*total){
    if(!p->h)return 0;
    P client=mapping(p->h,&p->shared);
    if(!client || !p->shared)return 0;
    p->id=WORD(client,256);
    if(p->id>>31)return 0;
    for(U i=0;i<l->count;i++) if((l->ids[i]&0x7fffffff)==p->id){
        p->i=i;
        return p->h==l->held[i];
    }
    if(prev && p->id==prev->id){p->i=prev->i;return p->h==prev->h;}
    uint64_t k=priceKiB(resident(p->h));
    if(*n>=l->cap || k>l->limit-*total)return 0;
    p->cost=k;*total+=k;
    p->i=(*n)++;
    p->fresh=true;
    return 1;
}
static void commit(List*l,Plan*p){
    U i=p->i;
    if(p->fresh){
        l->ids[i]=p->id;
        l->held[i]=p->h;
        T(l->context)->slot[i]=(Slot){p->id,p->cost,p->shared};
        __atomic_fetch_add(&WORD(p->shared,24),1,__ATOMIC_SEQ_CST);
    }
    l->ids[i]|=writeBit(l,p->b)<<31;
    l->index[p->b]=i;
    l->handle[p->b]=p->h;
}
int pair(List*l,P h,U b,P other){
    P r=l->context;
    if(!T(r)->managed){originalBind(l,h,b);return 1;}
    Plan a={.h=h,.b=b},d={.h=other,.b=55-b};
    U n=l->count,total=l->used;
    if(T(r)->invalid || !valid(l) || (b!=27 && b!=28) ||
       !plan(l,&a,0,&n,&total) || !plan(l,&d,&a,&n,&total))goto error;
    if(a.fresh && !keep(h))goto error;
    if(d.fresh && !keep(other))goto first;
    if(!charge(l,total-l->used)){
        if(d.fresh)drop(other);
        goto first;
    }
    commit(l,&a);commit(l,&d);
    l->count=n;l->used=total;
    return 1;
first:
    if(a.fresh)drop(h);
error:
    fail(r);return 0;
}
int ubmFail(P r){fail(r);return 0;}
// Enter under the provider's existing UBM lock. The raw blitter may obtain
// command space before invoking AddHandle. Its callback has no checked result.
// Limit rewind to the same unsubmitted generation. Keep list entries owned
// through discard. Preserve the native unlock/clear path on every return.
typedef U (*Blit)(P,P);
U runUBM(P device,P info,P r,Blit op){
    Tail*t=T(r);
    if(!t->managed)return op(device,info);
    if(t->invalid)return 3;
    P base=PTR(r,0xd58),cursor=PTR(r,0xd68),start=PTR(r,0x30f8);
    P data=PTR(r,0x1178),side=PTR(r,0x1168);
    U serial=WORD(r,0x94);
    U result=op(device,info);
    if(!t->invalid && !result)return result;
    // No retry without a native guarantee of progress or completion.
    fail(r);
    if(WORD(r,0x94)==serial && PTR(r,0xd58)==base && PTR(r,0x1178)==data){
        PTR(r,0xd68)=cursor;PTR(r,0x30f8)=start;PTR(r,0x1168)=side;
    }
    return 3; // native UBM error, unlike 5 cannot cause submit and retry
}

// Replace release-before-create for shader scratch. The private ring and
// share group each own one reference. The list takes its separate retain.
extern P createBuffer(P,U,U,U);
extern void releaseBuffer(P);
extern uint64_t gpuAddress(P);
P stageRing(P r,P ring,U bytes){
    P share=PTR(r,16);
    if(T(r)->invalid)return 0;
    P next=createBuffer(share,bytes,1,0);
    if(!next){fail(r);return 0;}
    if(!keep(next)){releaseBuffer(next);fail(r);return 0;}
    uint64_t address=gpuAddress(next);
    if(!writer(L(r),next,25)){
        drop(next);releaseBuffer(next);return 0;
    }
    P old=PTR(ring,0),other=PTR(share,0x560);
    PTR(ring,0)=next;
    AT(ring,8,uint64_t)=address;
    PTR(share,0x560)=next;
    if(old)releaseBuffer(old);
    if(other)releaseBuffer(other);
    return next;
}

// Native UBM consumers use the returned pointer without a null check.
// All six wrappers preflight 0x1800 bytes. Quarantine later writes up to
// that size in private memory. Never rotate a partially encoded operation.
extern P stockSpace(P,U);
static bool fits(P,uintptr_t,uint64_t);
P space(P status,U words){
    P r=PTR(status,0);
    if(!T(r)->managed)return stockSpace(status,words);
    uintptr_t cur=AT(r,0xd68,uintptr_t);
    if(!T(r)->invalid && fits(r,cur,4ull*words))
        return stockSpace(status,words);
    fail(r);
    if(words<=0x1800/4)return r+0x57f0;
    // Never lend the active buffer to a failed writer. The caller gates
    // reject null before a store. EndVerifiedCmdSpace ignores the result.
    return 0;
}

void checkedClear(List*l,U b){
    if(b<291) l->handle[b]=0;
    else fail(l->context);
}

// ContextStatus belongs to BltDevice. Its first field points to the UBM
// callback state. Do not interpret a foreign callback state as an AMD object.
extern U ownsSpace(P);
extern P deviceSpace(P,P,U);
static bool fits(P r,uintptr_t cur,uint64_t bytes){
    uintptr_t base=AT(r,0xd58,uintptr_t),end=AT(r,0xd60,uintptr_t);
    return base && base<=cur && cur<end && !((cur-base)&3) && bytes<end-cur;
}
// 49e9 previously subtracted unsigned pointers before establishing ordering.
// Avoid returning 5 when even a fresh buffer cannot accommodate a request.
U verifySpace(P status,P info){
    P r=PTR(status,0);
    uintptr_t cur=AT(r,0xd68,uintptr_t),end=AT(r,0xd60,uintptr_t);
    U words=WORD(info,0);
    if(T(r)->managed && (T(r)->invalid || !fits(r,cur,4ull*words))){
        fail(r);
        return 3;
    }
    if(words>(end-cur)/4)return 5;
    WORD(status,8)=(U)((end-cur)/4);
    return 0;
}
// The verified window advances independently of UBMGetCmdSpace. Validate both
// native bounds before the original accessor moves either cursor.
P requestSpace(P device,P status,U words,U minimum){
    uint64_t bytes=4ull*words;
    P owner=PTR(status,0);
    P r=owner && ownsSpace(device)?PTR(owner,0):0;
    bool managed=r && T(r)->managed;
    uintptr_t aux=AT(status,64,uintptr_t);
    if(words<minimum || (managed && T(r)->invalid))goto error;
    if(aux){
        if(words>WORD(status,72) || bytes>UINTPTR_MAX-aux)goto error;
    }else if(WORD(status,12)){
        uintptr_t start=AT(status,40,uintptr_t),cur=AT(status,48,uintptr_t);
        uint64_t size=4ull*WORD(status,12);
        if(!start || cur<start || cur-start>size || bytes>size-(cur-start) ||
           bytes>UINTPTR_MAX-cur || ((cur-start)&3))goto error;
        if(managed && (start!=AT(r,0xd68,uintptr_t) || !fits(r,cur,bytes)))goto error;
    }else if(managed && !fits(r,AT(r,0xd68,uintptr_t),bytes))goto error;
    P out=deviceSpace(device,status,words);
    if(out)return out;
error:
    if(managed)fail(r);
    return 0;
}

// Packet capacity belongs to the current command mapping. The old inline
// writers reloaded the cursor after a void submission without checking if
// it had advanced or whether the new mapping had actually been obtained.
P statePacket(P r,U bytes){
    uintptr_t cur=AT(r,0xd68,uintptr_t);
    if(T(r)->invalid)return 0;
    if(fits(r,cur,bytes))return (P)cur;
    uintptr_t base=AT(r,0xd58,uintptr_t),end=AT(r,0xd60,uintptr_t);
    if(!base || base>cur || cur>=end || ((cur-base)&3))goto bad;
    submit(r,2);
    cur=AT(r,0xd68,uintptr_t);
    if(!T(r)->invalid && !T(r)->last && fits(r,cur,bytes))return (P)cur;
bad:
    fail(r);
    return 0;
}
