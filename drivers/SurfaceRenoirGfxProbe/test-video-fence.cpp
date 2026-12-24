#include "RenoirVideoFence.hpp"
#include <cassert>
#include <thread>
#include <mutex>
using RenoirVideo::Ledger;
int main() {
    int c[17]{};
    uint32_t w{},other{};
    Ledger l;
    auto a=l.begin(c,&w,1,0,UINT32_MAX);
    l.observe(c,&w,1,0); assert(!l.drained());
    l.finish(c,a,1,0); assert(l.drained());
    for (unsigned i=1;i<=3;++i) {
        auto id=l.begin(c,&w,1,i,0);
        l.finish(c,id,1,i);
        assert(l.pending==i);
    }
    l.observe(c,&w,1,2);assert(l.pending==3);
    l.observe(c,&w,1,3);assert(l.drained() && l.completed==4);
    for(int f=0;f<9;f++){
        Ledger x;
        auto id=x.begin(c,&w,1,7,6);
        if(f==0)x.destroy(c);
        if(f==1)x.observe(c,&other,1,7);
        if(f==2)x.observe(c,&w,2,7);
        if(f==3)x.begin(c,&w,1,8,6);
        if(f==4)++x.resetting;
        if(f==5)x.finish(c,id,1,8);
        if(f==6)x.finish(c,id,0,7);
        if(f==7)x.observe(c,nullptr,1,7);
        if(f==8){ x.destroy(c);x.begin(c,&w,1,7,6); }
        x.observe(c,&w,1,7);x.finish(c,id,1,7);
        assert(!x.drained() && !x.completed && x.faults);
    }
    Ledger full;
    for(int i=0;i<16;++i)assert(full.begin(c+i,&w,1,2,1));
    assert(!full.begin(c+16,&w,1,2,1));
    assert(!Ledger::ahead(7,7) && !Ledger::ahead(1,2) && !Ledger::ahead(0x80000000,0));
    std::mutex lock;
    for(unsigned i=0;i<64;i++){
        auto id=l.begin(c,&w,1,i+1,i);
        std::thread irq([&]{std::lock_guard<std::mutex> g(lock);l.observe(c,&w,1,i+1);});
        {std::lock_guard<std::mutex> g(lock);l.finish(c,id,1,i+1);}
        irq.join();assert(l.drained());
    }
}
