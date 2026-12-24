#include <cassert>
#include <cstddef>
#include <cstdint>
#include "QueueOwnership.hpp"
#include "RenoirResetEpoch.hpp"
unsigned RenoirAdmission::state;
using UInt8 = uint8_t;
static bool locked;
int schedulerWritebackLock;
int IOSimpleLockLockDisableInterrupt(int) { assert(!locked); locked=true; return 0; }
void IOSimpleLockUnlockEnableInterrupt(int,int) { assert(locked); locked=false; }
template<class T> T &schedulerField(void *q, size_t off) {
    return *reinterpret_cast<T *>(static_cast<unsigned char *>(q)+off);
}
bool eligible = true;
bool mappedQueueReady(void *) { return eligible; }
void noteFirst(unsigned long long &v){if(!v)v=1;}
#include "MappedQueue.inc"
using namespace RenoirAdmission;
int main() {
    alignas(void *) unsigned char q[0x120]{};
    originalCompleteUserQueue=[](void *queue) {
        assert(!locked && !Enable{true}.ready());
        schedulerField<void *>(queue,0xd0)=nullptr;
        schedulerField<UInt8>(queue,0x118)=0;
    };
    originalPrepareUserQueue=[](void *queue) {
        assert(!locked && !Enable{true}.ready());
        schedulerField<UInt8>(queue,0x118)=1;
        completeUserQueue(queue);
        assert(!Enable{true}.ready());
        return false;
    };
    assert(!prepareUserQueue(q) && !state);
    originalPrepareUserQueue=[](void *queue) {
        assert(!locked && !Enable{true}.ready());
        schedulerField<UInt8>(queue,0x118)=1;
        schedulerField<void *>(queue,0xd0)=queue;
        return true;
    };
    {
        Enable changing{true};
        assert(changing.ready() && !prepareUserQueue(q));
    }
    auto &reset=RenoirVm::hardwareResetEpoch;
    // First observed after native manager publication or doorbell mapping.
    for (unsigned field=0; field<2; ++field) {
        if (field) schedulerField<void *>(q,0xd0)=q;
        else schedulerField<UInt8>(q,0x118)=1;
        assert(prepareUserQueue(q) && !mappingsCurrent(reset.available()));
        assert(prepareUserQueue(q) && !mappingsCurrent(reset.available()));
        completeUserQueue(q);
        assert(mappingsCurrent(reset.available()) && !state);
    }
    const auto cleanup=originalCompleteUserQueue;
    originalCompleteUserQueue=[](void *queue) {
        assert(!locked && !Enable{true}.ready());
        schedulerField<void *>(queue,0xd0)=nullptr;
    };
    schedulerField<UInt8>(q,0x118)=1;
    completeUserQueue(q);
    assert(!mappingsCurrent(reset.available()) && state==1 && !Enable{true}.ready());
    originalCompleteUserQueue=cleanup;
    completeUserQueue(q);
    assert(mappingsCurrent(reset.available()));
    eligible=false;
    assert(!prepareUserQueue(q) && !state);
    eligible=true;
    assert(prepareUserQueue(q) && prepareUserQueue(q) && state==1);
    assert(!Enable{true}.ready() && outstanding[MappedDoorbell]==1);
    alignas(void *) unsigned char second[0x120]{};
    assert(prepareUserQueue(second) && state==1);
    completeUserQueue(q);
    assert(state==1 && !Enable{true}.ready());
    assert(prepareUserQueue(q));
    completeUserQueue(second);
    assert(state==1 && !Enable{true}.ready());
    assert(mappingsCurrent(reset.available()));
    reset.enter();
    assert(!mappingsCurrent(reset.available()));
    reset.leave();
    assert(!mappingsCurrent(reset.available()));
    assert(prepareUserQueue(q) && !mappingsCurrent(reset.available()));
    completeUserQueue(q);
    assert(mappingsCurrent(reset.available()) && prepareUserQueue(q));
    assert(mappingsCurrent(reset.available()));
    completeUserQueue(q);
    completeUserQueue(q);
    assert(!state && !locked && Enable{true}.ready());
    assert(!outstanding[MappedDoorbell]);
    // A failed native prepare can leave only the direct mapping alive.
    originalPrepareUserQueue=[](void *queue) {
        schedulerField<void *>(queue,0xd0)=queue;
        return false;
    };
    assert(!prepareUserQueue(q) && !Enable{true}.ready());
    completeUserQueue(q);
    assert(!state && Enable{true}.ready());
}
