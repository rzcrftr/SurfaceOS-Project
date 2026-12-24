#include "QueueOwnership.hpp"
#include <cassert>
#include "DispatchOwnership.hpp"
unsigned RenoirAdmission::state;
using namespace RenoirAdmission;
int main() {
    QueueOwnership current;
    int queue{};
    current.beginObserved(&queue, 1, [] { return true; });
    current.beginObserved(&queue, 1, [] { assert(false); return false; });
    current.finish(&queue, [] { assert(false); return false; });
    current.finish(&queue, [] { return true; });
    assert(current.mappingEpoch()==1 && !state);
    current.destroying(&queue);
    QueueOwnership owners;
    int channels[129]{};
    auto bound=[] { return true; };
    auto detached=[] { return false; };
    auto blocked=[] { return !Enable{true}.ready(); };
    owners.begin(channels);
    assert(blocked());
    owners.finish(channels,bound);
    assert(!blocked());
    owners.begin(channels);
    owners.begin(channels);
    owners.finish(channels,[] { assert(false); return false; });
    assert(state==1);
    owners.finish(channels,bound);
    assert(!blocked());
    DispatchOwnership work;
    int context{}, writeback{};
    work.submitted(&context,channels,&writeback,7,1,4,6);
    assert(blocked());
    work.observe(&context,channels,&writeback,7,1,&context,1,4,2,1,2);
    assert(blocked());
    work.observe(&context,channels,&writeback,7,1,&context,1,4,2,2,2);
    assert(!blocked());
    owners.begin(channels+1);
    owners.finish(channels+1,bound);
    owners.begin(channels);
    owners.finish(channels,detached);
    assert(!blocked());
    owners.begin(channels+1);
    owners.finish(channels+1,detached);
    assert(!blocked());
    for (auto &ch: channels) {
        owners.begin(&ch);
        owners.finish(&ch,bound);
        owners.destroying(&ch);
    }
    assert(!blocked() && !state);
    work.submitted(&context,channels,&writeback,7,2,6,7);
    owners.destroying(channels);
    assert(state==1);
    work.observe(&context,channels,&writeback,7,2,&context,1,6,1,1,1);
    assert(!state);
    for(auto &ch: channels) {
        owners.begin(&ch);
        owners.finish(&ch,bound);
    }
    for(auto &ch: channels) {
        owners.begin(&ch);
        owners.finish(&ch,detached);
    }
    assert(blocked() && state==1);
    QueueOwnership raced;
    raced.begin(channels);
    raced.begin(channels+1);
    raced.destroying(channels);
    assert(state==3);
    raced.finish(channels+1,detached);
    raced.begin(channels);
    raced.finish(channels,[] {assert(false); return true;});
    assert(blocked() && state==2);
}
