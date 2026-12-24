#include <initializer_list>
#include "RenoirGc93.hpp"
#include <cassert>
using namespace RenoirGc93;
int main() {
    // A readback flipping only GFX_POWER_GATING_ENABLE must invalidate publication.
    static_assert(((0x60001u ^ 0x60000u) & PowerPolicyMask) == 1u);
    static_assert(PowerPolicyMask == 0x68001u);
    for(unsigned pg=0;pg<0x80000;pg++) {
        const bool common=(pg&0x20000) && (pg&0x40000) && !(pg&0x8000);
        assert(powerPolicy(pg,true)==(common && (pg&1)));
        assert(powerPolicy(pg,false)==(common && !(pg&1)));
    }
    assert(!powerPolicy(UINT32_MAX,true) && !powerPolicy(UINT32_MAX,false));
    const uint64_t base=0x100000000;
    assert(clearStateAddress(base,4096,2048,2048,0,2048)==base+2048);
    assert(clearStateAddress(base,4096,0,2048,2048,2048)==base);
    assert(!clearStateAddress(base,4096,2044,2048,0,2048));
    assert(!clearStateAddress(base,4096,2048,2052,0,2048));
    assert(!clearStateAddress(base,4096,2048,0,0,2048));
    assert(!clearStateAddress(base,4096,~0ULL,2048,0,2048));
    assert(!clearStateAddress(base,4096,2048,2048,~0ULL,2048));
    assert(!clearStateAddress((1ULL<<48)-1,4096,2048,2048,0,2048));
    uint32_t ctrl=0x40000458, lo=0x458, hi=Offset, high=1, low=0x2000, length=256;
    uint32_t mecLo=0, mecHi=0x450, bytes=1024;
    uint64_t mc=0x100002000;
    unsigned reads=0;
    auto sample=[&] {
        reads=0;
        return check(mecLo,mecHi,mc,bytes,[&](uint32_t reg) {
            ++reads;
            switch(reg) {
                case Ring:return ctrl;
                case Lower:return lo;
                case Upper:return hi;
                case CsbHigh:return high;
                case CsbLow:return low;
                case CsbLength:return length;
                default:assert(false);return 0u;
            }
        });
    };
    assert(sample()==Complete && reads==6);
    ctrl|=0x80000000;
    assert(sample()==Complete);
    for(auto bad:{0x458u,0x4000045au,0x40000450u,0xffffffffu}) {
        ctrl=bad;
        assert(sample()==(Mec|ClearState));
    }
    ctrl=0x40000460;
    hi=0x45c;
    assert(sample()==(Mec|ClearState));
    hi=Offset;
    mecHi=0x44c;
    assert(sample()==(Graphics|ClearState));
    mecHi=0xffffffff;
    assert(sample()==(Graphics|ClearState));
    mecHi=0x450;
    for (auto *word:{&high,&low,&length}) {
        *word^=4;
        assert(sample()==(Mec|Graphics));
        *word^=4;
    }
    for(auto bad:{0ULL,1ULL,(1ULL<<48)-4,1ULL<<48}) {
        mc=bad;
        assert(sample()==(Mec|Graphics) && reads==3);
    }
    mc=0x100002000;
    bytes=1025;
    assert(sample()==(Mec|Graphics) && reads==3);
}
