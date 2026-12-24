#include "sam/battery_sample.h"
#include <cassert>
#include <cstring>
using namespace SurfaceGauge;
static void put(uint8_t *p,uint32_t n) { for(unsigned i=0;i<4;++i) p[i]=uint8_t(n>>(8*i)); }
int main() {
    Info i{}; Status s{};
    uint8_t bix[119]={},bst[16]={};
    put(bix+5,48000); put(bix+9,44000); put(bix+17,11000); put(bix+29,321);
    memcpy(bix+61,"Surface",7); memcpy(bix+82,"123",3); memcpy(bix+93,"LION",4);
    memcpy(bix+98,"OEM",3);
    assert(i.decode(bix) && i.cycles==321 && !strcmp(i.model,"Surface") && !strcmp(i.manufacturer,"OEM"));
    put(bst,1); put(bst+4,5500); put(bst+8,22000); put(bst+12,10000);
    assert(s.decode(bst) && s.direction()==-1 && s.current(i)==550 && s.power(i)==5500 && i.charge(s.remaining)==2000 && s.minutes(i,false)==240);
    put(bix+1,1); put(bix+9,5000); assert(i.decode(bix)); put(bst,2); put(bst+4,1000); put(bst+8,4000);
    assert(s.decode(bst) && s.direction()==1 && s.current(i)==1000 && s.power(i)==10000 && s.minutes(i,true)==60 && s.minutes(i,false)==-1);
    put(bst+4,unknown); assert(s.decode(bst) && s.current(i)==unknown && s.power(i)==unknown && s.minutes(i,true)==-1);
    put(bst+4,0); assert(s.decode(bst) && s.minutes(i,true)==-1);
    put(bst,3); assert(s.decode(bst) && s.direction()==0);
    put(bst+8,unknown); assert(!s.decode(bst));
    put(bix+1,0); put(bix+17,0); assert(!i.decode(bix));
    assert(scale(UINT32_MAX-1,1000,1)==unknown);
}
