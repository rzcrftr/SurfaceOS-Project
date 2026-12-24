#include <cassert>
#include <cstdint>
#include "GfxAdmission.hpp"
#include "RenoirResetEpoch.hpp"
unsigned RenoirAdmission::state;
using UInt16 = uint16_t;
using UInt32 = uint32_t;
void *startupSmuOwner, *disabledCgpgSmuOwner, *cgpgSmuOwner;
#include "GfxPolicy.inc"
bool eligible = true;
template <typename Send>
UInt16 observeNativeCgpg(void *self, UInt32 parameter, bool startup, bool serialized, Send send) {
    return observeNativeCgpg(self,parameter,startup,serialized,send,[]{
        assert(PolicyTransaction::busy);
        assert(!RenoirVm::hardwareResetEpoch.tryEnterEngine());
        assert(!RenoirVm::hardwareResetEpoch.tryEnterExclusive());
        return eligible;
    });
}
int main() {
    int smu, other, calls=0;
    auto success=[&]() -> UInt16 { ++calls; return 1; };
    auto pending=[&]() -> UInt16 {
        assert(gfxWakeRequired() && !confirmedWakeOwner(&smu));
        return success();
    };
    assert(!gfxWakeRequired());
    assert(observeNativeCgpg(&smu,0,true,false,[]{return 0xff;})==0xff);
    assert(gfxWakeRequired() && !confirmedWakeOwner(&smu) && !startupSmuOwner);
    assert(observeNativeCgpg(&smu,0,true,false,pending)==1 && !gfxWakeRequired());
    {
        const RenoirAdmission::Producer outer, inner;
        assert(outer.ready() && inner.ready());
        assert(observeNativeCgpg(&smu,1,false,true,success)==0xff);
        assert(!gfxWakeRequired() && calls==1);
    }
    eligible = false;
    const auto before = calls;
    assert(observeNativeCgpg(&smu,1,false,true,success)==0xff);
    eligible = true;
    assert(observeNativeCgpg(&smu,1,false,false,success)==0xff);
    assert(before==calls && !gfxWakeRequired());
    assert(observeNativeCgpg(&other,1,false,true,success)==1 && !gfxWakeRequired());
    assert(observeNativeCgpg(&smu,1,false,true,[&] {
        const RenoirAdmission::Producer denied;
        assert(!denied.ready());
        assert(observeNativeCgpg(&smu,0,false,true,success)==0xff);
        assert(observeNativeCgpg(&other,0,true,false,success)==0xff);
        return pending();
    })==1);
    assert(!RenoirAdmission::state);
    assert(confirmedWakeOwner(&smu) && gfxWakeRequired());
    assert(observeNativeCgpg(&smu,0,false,true,pending)==1 && !gfxWakeRequired());
    assert(observeNativeCgpg(&smu,1,false,true,[&] {pending();return 0xff;})==0xff);
    assert(gfxWakeRequired() && !confirmedWakeOwner(&smu));
    assert(observeNativeCgpg(&smu,0,false,false,pending)==1 && gfxWakeRequired());
    assert(observeNativeCgpg(&smu,0,false,true,pending)==1 && !gfxWakeRequired());
    assert(observeNativeCgpg(&smu,2,false,true,pending)==1 && gfxWakeRequired());
    assert(!confirmedWakeOwner(&smu) && calls==8);
    assert(observeNativeCgpg(&smu,0,false,true,success)==1);
    assert(sampleDisabledOwner(&smu, [] { return true; }));
    assert(!sampleDisabledOwner(&other, [] { assert(false); return true; }));
    assert(!sampleDisabledOwner(&smu, [] { return false; }));
    assert(!sampleDisabledOwner(&smu, [&] {
        assert(observeNativeCgpg(&smu,1,false,true,success)==1);
        assert(observeNativeCgpg(&smu,0,false,true,success)==1);
        return true;
    }));
    assert(sampleDisabledOwner(&smu, [] { return true; }));
    assert(!sampleDisabledOwner(&smu, [&] {
        assert(observeNativeCgpg(&other,0,true,false,success)==1);
        return true;
    }));
    const auto epoch=RenoirVm::hardwareResetEpoch.available();
    {
        RenoirVm::RlcAccess copy{epoch};
        assert(copy.held);
        const auto before=calls;
        assert(observeNativeCgpg(&other,1,false,true,success)==0xff && before==calls);
    }
    assert(observeNativeCgpg(&other,1,false,true,[]() -> UInt16 {
        assert(!RenoirVm::hardwareResetEpoch.tryEnterEngine());
        assert(!RenoirVm::hardwareResetEpoch.tryEnterExclusive());
        return 1;
    })==1);
    assert(observeNativeCgpg(&other,0,false,true,success)==1);
    auto resetReply=[]() -> UInt16 {
        RenoirVm::hardwareResetEpoch.enter();
        RenoirVm::hardwareResetEpoch.leave();
        return 1;
    };
    assert(observeNativeCgpg(&other,1,false,true,resetReply)==1);
    assert(gfxWakeRequired() && !confirmedWakeOwner(&other));
    assert(observeNativeCgpg(&other,0,false,true,resetReply)==1);
    assert(gfxWakeRequired() && !sampleDisabledOwner(&other,[]{ return true; }));
    assert(observeNativeCgpg(&other,0,false,true,success)==1 && !gfxWakeRequired());
    RenoirVm::hardwareResetEpoch.enter();
    assert(observeNativeCgpg(&other,1,false,true,[]{ assert(false); return 1; })==0xff);
    RenoirVm::hardwareResetEpoch.leave();
    assert(gfxWakeRequired() && !sampleDisabledOwner(&other,[]{ assert(false); return true; }));
    assert(observeNativeCgpg(&other,0,false,true,success)==1);
    assert(!sampleDisabledOwner(&other,[&]{ resetReply(); return true; }));
    assert(gfxWakeRequired());
    assert(observeNativeCgpg(&other,1,false,true,success)==1 && confirmedWakeOwner(&other));
    resetReply();
    assert(!confirmedWakeOwner(&other) && gfxWakeRequired());
    assert(observeNativeCgpg(&other,0,false,true,success)==1 && !gfxWakeRequired());
}
