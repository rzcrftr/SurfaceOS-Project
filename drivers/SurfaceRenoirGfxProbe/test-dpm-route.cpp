// Host regression. Supply the four local HWLibs slices in the working directory.
#include <string>
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include "RenoirDpm.hpp"
using UInt8=uint8_t;
using UInt32=uint32_t;
using UInt64=uint64_t;
using mach_vm_address_t=uintptr_t;
static bool trial, routed;
static unsigned calls;
static uintptr_t caller;
static const char *names[]={"_PhwRenoir_UpdateDPMFeatureBit","_PhwRenoir_GetDPMTables",
                            "_PP_IRI_InitializeFunctionPointers","_PhwRenoir_Initialize"};
static UInt8 image[4][1024];
static bool gpuTrialOptIn(const char *key) {return trial && !strcmp(key,"SurfaceRenoirDpmCountTrial");}
struct KernelPatcher {
    void clearError() {}
    uintptr_t solveSymbol(size_t,const char *s,uintptr_t,size_t,bool) {
        for (unsigned i=0;i<4;++i) if (!strcmp(names[i],s)) return uintptr_t(image[i]);
        return 0;
    }
};
static UInt32 readField(void *obj,size_t off) {
    UInt32 value; memcpy(&value,static_cast<UInt8 *>(obj)+off,4); return value;
}
static bool traceRoute(KernelPatcher &,size_t,uintptr_t,size_t,unsigned,const char *s,
                       const UInt8 (&entry)[16],void (*)(void *),void (*&original)(void *)) {
    assert(!strcmp(names[0],s) && !memcmp(entry,image[0],16));
    original=[](void *){++calls;};
    return routed=true;
}
#define __builtin_return_address(x) caller
#include "RenoirDpm.inc"
#undef __builtin_return_address
int main() {
    KernelPatcher p;
    auto route=[&] { routed=false; routeRenoirDpm(p,0,uintptr_t(image),sizeof(image)); return routed; };
    for (unsigned i=0;i<4;++i) {
        auto *f=fopen((std::string(names[i])+".slice").c_str(),"rb");
        assert(f && fread(image[i],1,sizeof(image[i]),f)>0 && feof(f)); fclose(f);
    }
    assert(!route());
    trial=true;
    for (unsigned i=0;i<4;++i) {
        auto &b=image[i][i==3 ? 0x276 : 0x20];
        b^=1; assert(!route()); b^=1;
    }
    assert(route() && updateDpmReturn==uintptr_t(image[3])+0x27b);
    struct Phm { UInt32 fields[40]{}; UInt8 *data=nullptr; } phm;
    struct State { UInt32 words[257]{}; } data;
    phm.data=reinterpret_cast<UInt8 *>(&data);
    phm.fields[2]=0x8e; phm.fields[4]=0x91;
    RenoirDpm::Table t{};
    t.dcfCount=t.memoryCount=t.fabricCount=1; t.socCount=2;
    t.dcf[0]=t.soc[0]=t.fabric[0]=t.memory[0]={300,3200}; t.soc[1]={500,3300};
    memcpy(phm.data+0xd4,&t,sizeof(t)); data.words[256]=6;
    auto expected=data;
    updateRenoirDpm(&phm);
    assert(!memcmp(&data,&expected,sizeof(data)));
    caller=updateDpmReturn; phm.fields[4]=0x92; updateRenoirDpm(&phm);
    assert(!memcmp(&data,&expected,sizeof(data)));
    phm.fields[4]=0x91; updateRenoirDpm(&phm);
    expected.words[256]=0x16;
    assert(calls==3 && !memcmp(&data,&expected,sizeof(data)));
}
