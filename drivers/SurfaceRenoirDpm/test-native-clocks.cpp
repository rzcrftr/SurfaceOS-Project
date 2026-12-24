#include <cassert>
#include "NativeClocks.hpp"
int main() {
    RenoirDisplay::NativeClocks c;
    c.settingsGfx.record(721);
    c.settingsFabric.record(~0u);
    assert(c.settingsGfx.raw==721 && !c.settingsFabric.raw && c.settingsFabric.invalid==1);
    c.settingsGfx.record(0);
    assert(c.settingsGfx.calls==2 && !c.settingsGfx.raw && !c.queries && !c.paired);
    unsigned pair[]={400,800};
    c.sample(1,pair,0);
    assert(c.gfx==400 && !c.paired);
    c.display(1,1);
    c.sample(1,pair,1);
    assert(c.paired && c.fabric==800);
    c.display(0,1);
    assert(!c.paired);
    c.sample(1,pair,1);
    assert(!c.paired);
    c.sample(1,pair,2);
    assert(c.paired && !c.displays);
    pair[1]=0;
    c.sample(1,pair,2);
    assert(!c.paired && !c.gfx && c.invalid==1);
    c.sample(2,nullptr,2);
    assert(c.invalid==2);
    c.display(1,2);
    pair[1]=800;
    c.sample(1,pair,3);
    assert(!c.paired && c.queries==7);
}
