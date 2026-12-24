#include "RenoirRestoreOwnership.hpp"
#include <cassert>
#include <thread>
using R = RenoirRlc::RestoreOwnership;
int main() {
    int owner{}, other{};
    using namespace RenoirVm;
    auto &epoch=hardwareResetEpoch;
    const auto first=epoch.available();
    {
        RlcAccess image{first};
        assert(image.held && !RlcAccess{first}.held);
        std::thread engine([&] {
            ScopedReset attempt{ScopedReset::Entry::Engine};
            assert(!attempt.generation && !epoch.tryEnterExclusive());
        });
        engine.join();
        assert(epoch.available()==first);
        { ScopedReset channel; assert(!epoch.available()); }
        assert(epoch.available()!=first && !epoch.tryEnterEngine());
    }
    assert(!RlcAccess{first}.held);
    {
        ScopedReset engine{ScopedReset::Entry::Engine};
        assert(engine.generation && !RlcAccess{engine.generation}.held);
        assert(!epoch.available() && epoch.active()==1);
    }
    assert(epoch.available() && !epoch.active());
    {
        ScopedReset exclusive{ScopedReset::Entry::Exclusive};
        assert(exclusive.ownsExclusiveEpoch() && !epoch.tryEnterEngine());
        assert(!RlcAccess{exclusive.generation}.held);
    }
    assert(RlcAccess{epoch.available()}.held);
    for (unsigned point=0; point<=5; ++point) {
        R r;
        auto reset=[&](unsigned i) {
            if (i==point) { RenoirVm::ScopedReset transition; assert(!r.current(&owner,R::Verified)); }
        };
        r.reserve(&owner);
        reset(0);
        r.reserved(true);
        reset(1);
        assert(r.begin(&owner)==(point>1));
        reset(2);
        r.published(&owner,true);
        reset(3);
        r.check(&owner);
        r.verify(&owner,true);
        reset(4);
        assert(r.current(&owner,R::Verified)==(point==5));
        assert(!r.current(&other,R::Verified));
        r.reserve(&owner);
        r.reserved(true);
        assert(!r.begin(&owner) && !r.current(&owner,R::Verified));
    }
    for (unsigned mode=0; mode<7; ++mode) {
        R r;
        r.reserve(&owner);
        r.reserved(true);
        assert(r.begin(&owner));
        r.published(&owner,true);
        assert(r.exposed() && !r.program(&other));
        assert(r.program(&owner) && !r.check(&owner) && !r.program(&owner));
        if (mode==1) r.revoke();
        if (mode==2) { ScopedReset reset; }
        r.programmed(&owner,mode!=3);
        if (mode==4) r.verify(&owner,true);
        if (mode==5) { assert(r.program(&owner)); r.programmed(&other,true); }
        assert(r.check(&owner)==(mode==0 || mode==6));
        assert(!r.program(&owner));
        if (mode==6) { ScopedReset reset; }
        r.verify(&owner,true);
        assert(r.current(&owner,R::Verified)==(mode==0));
        assert(!r.program(&owner));
    }
    for (unsigned failure=0; failure<4; ++failure) {
        R r;
        r.reserve(&owner);
        r.reserved(failure!=0);
        assert(r.begin(failure==1 ? &other : &owner)==(failure>=2));
        r.published(&owner,failure!=2);
        r.check(&owner);
        r.verify(&owner,failure!=3);
        assert(!r.current(&owner,R::Verified));
    }
    R r;
    r.reserve(&owner);
    r.reserved(true);
    assert(r.begin(&owner));
    r.published(&owner,true);
    assert(r.check(&owner));
    std::thread disable([&]{r.revoke();});
    r.verify(&owner,true);
    disable.join();
    assert(!r.current(&owner,R::Verified));
}
