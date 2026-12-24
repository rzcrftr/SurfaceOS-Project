#pragma once
namespace RenoirDisplay {
// Counts of native queries only. Intervals between queries have unknown residency.
struct NativeClocks {
    unsigned version=2, routes=0, lost=0, queries=0, invalid=0;
    unsigned displayCalls=0, displayStatus=0, displays=0;
    unsigned paired=0, gfx=0, fabric=0, displaySequence=0;
    // Independent frequency helper returns from GetCurrentPerformanceSettings.
    // Do not pair across callbacks, or substitute these for a display sample.
    struct Reading {
        unsigned calls=0, invalid=0, raw=0;
        void record(unsigned value) {
            ++calls;
            raw=value==~0u?0:value;
            if(!raw) ++invalid;
        }
    } settingsGfx, settingsFabric;
    unsigned unboundLevels=0,unboundDisplays=0,unboundSettings=0;
    void display(unsigned count,unsigned status) {
        ++displayCalls;
        displayStatus=status;
        displays=status==1?count:0;
        paired=0;
    }
    void sample(unsigned status,const unsigned *values,unsigned before) {
        ++queries;
        paired=gfx=fabric=displaySequence=0;
        // Both inner SMU reads can return zero with outer result 1.
        if(status!=1 || !values || !values[0] || !values[1] ||
           values[0]==~0u || values[1]==~0u) { ++invalid; return; }
        gfx=values[0];
        fabric=values[1];
        if(displayStatus==1 && before==displayCalls && before) {
            paired=1;
            displaySequence=before;
        }
    }
};
static_assert(sizeof(NativeClocks)==84);
}
