#include "GfxAdmission.hpp"
#include <atomic>
#include <cassert>
#include <thread>
#include <optional>
unsigned RenoirAdmission::state;
using namespace RenoirAdmission;

int main() {
    std::optional<Producer> refused;
    {
        Enable enable{true};
        assert(enable.ready());
        refused.emplace();
        assert(!refused->ready());
    }
    assert(!Enable{true}.ready());
    refused.reset();
    assert(Enable{true}.ready());
    {
        Producer arm;
        assert(arm.ready());
        retainOutstanding();
        retainOutstanding();
    }
    std::thread retire([] {
        assert(!Enable{true}.ready());
        releaseOutstanding();
        assert(!Enable{true}.ready());
        releaseOutstanding();
    });
    retire.join();
    assert(Enable{true}.ready());
    std::atomic<unsigned> active{0};
    std::atomic<bool> writing{false};
    auto run = [&] {
        for (int i=0; i<50000; ++i) {
            Producer p;
            if (!p.ready()) continue;
            ++active;
            assert(!writing);
            Producer nested;
            assert(nested.ready());
            --active;
        }
    };
    std::thread a(run), b(run);
    for (int i=0; i<50000; ++i) {
        Enable e{true};
        if (!e.ready()) continue;
        writing=true;
        assert(active==0);
        writing=false;
    }
    a.join();
    b.join();
    assert(state==0);
}
