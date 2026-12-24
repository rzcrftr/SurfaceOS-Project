
#include <cassert>
#include <thread>
#include <vector>
#include <cstdint>
#include "GfxAdmission.hpp"
unsigned RenoirAdmission::state;
#include "GfxWakeSync.hpp"

namespace RenoirVm {
struct Epoch { uint64_t value = 1; uint64_t generation() const { return value; } uint64_t available() const { return value; } } hardwareResetEpoch;
}
namespace RenoirDmaUnwire {
struct NativeWakeReference {
    void *hardware = nullptr;
    void *smu = nullptr;
    void *powerPlayOwner = nullptr;
    unsigned *shares = nullptr;
};
enum class DirectParent { None, Denied, Held };
struct WakeControl {
    bool (*required)();
    bool (*acquire)(void *hardware, NativeWakeReference &);
    bool (*ready)(const NativeWakeReference &);
    void (*release)(const NativeWakeReference &);
    RenoirWake::Result (*disabledReady)();
    DirectParent (*directParent)(void *, NativeWakeReference &);
};
void setWakeControl(const WakeControl &control);
class ScopedWakeHold {
public:
    explicit ScopedWakeHold(void *hardware, bool synchronousDirect = false);
    ~ScopedWakeHold();
    ScopedWakeHold(const ScopedWakeHold &) = delete;
    ScopedWakeHold &operator=(const ScopedWakeHold &) = delete;
    NativeWakeReference ownerSnapshot() const { return acquired ? reference : NativeWakeReference{}; }
    NativeWakeReference takeReference();
    NativeWakeReference retainBatchReference(void *hardware) const;
    bool ready() const;
    RenoirWake::Result retirementReadiness() const;

private:
    RenoirAdmission::Producer producer;
    const WakeControl *control;
    NativeWakeReference reference{};
    bool needsReference;
    bool acquired;
    bool borrowed = false;
    unsigned long long holdGeneration = 0;
};
namespace Detail { const WakeControl *wakeControl; }
void setWakeControl(const WakeControl &control) {
    __atomic_store_n(&Detail::wakeControl, &control, __ATOMIC_RELEASE);
}

static DirectParent retainDirectParent(void *, NativeWakeReference &);
#include "ScopedWakeHold.inc"

}

using UInt8 = uint8_t;
using thread_t = int;
int current_thread() { return 1; }
bool vmAckLock = true;
bool enabled;
int table, replacement;
void *owner = &table;
void *cgpgSmuOwner = &owner;
void *callbackOwner(void *smu) { return *static_cast<void **>(smu); }
bool gfxWakeRequired() { return enabled && cgpgSmuOwner; }
bool confirmedWakeOwner(const void *smu) { return enabled && smu && smu == cgpgSmuOwner; }
int gpu;
bool isNativeGfx9Hardware(const void *hardware) { return hardware == &gpu; }
template <typename T>
T schedulerField(const void *object, size_t offset) {
    return *reinterpret_cast<const T *>(static_cast<const UInt8 *>(object) + offset);
}
template <typename Record>
Record *activeVmInvocation(Record *head) { return head; }
template <typename Record>
struct ScopedVmInvocation {
    Record *&head;
    Record *previous;
    ScopedVmInvocation(Record *&head, Record &entry) : head(head), previous(head) { head = &entry; }
    ~ScopedVmInvocation() { head = previous; }
};
void (*originalSchedulerRetry)(void *);
void *schedulerWakeDeferred;
using UInt64 = uint64_t;
using IOReturn = int;
constexpr int kIOReturnNotReady = -1;
bool interruptContext;
bool ml_at_interrupt_context() { return interruptContext; }
namespace RenoirDmaUnwire {
namespace Detail {
struct DirectProducer {
    int thread;
    bool blocked;
    void *heldHardware;
    UInt64 wakeGeneration;
    const ScopedWakeHold *hold;
    DirectProducer *next = nullptr;
};
DirectProducer *directProducers;
bool directAdmissionReady=true;
int eventsLock;
bool locked;
int IOSimpleLockLockDisableInterrupt(int) { assert(!locked); locked=true; return 0; }
void IOSimpleLockUnlockEnableInterrupt(int,int) { assert(locked); locked=false; }
}
bool ready() { return true; }
#include "DirectParent.inc"
}
#include "SchedulerWake.inc"
bool bootRestoreOnly;
constexpr int kIOReturnSuccess=0;
constexpr unsigned VideoSource=16;
UInt64 videoSubmissions;
unsigned sources;
void noteWakeSource(unsigned source) { sources|=source; }
constexpr bool gateTrial=false;
#include "VideoWake.inc"
using namespace RenoirDmaUnwire;
bool acquired, awake, takesReference, resetDuringAcquire, resetDuringReady;
int referenceCount, acquires, releases;
bool acquire(void *hardware, NativeWakeReference &reference) {
    assert(hardware == &gpu);
    ++acquires;
    if (takesReference) {
        reference = {hardware, cgpgSmuOwner, owner};
        ++referenceCount;
    }
    if (resetDuringAcquire) ++RenoirVm::hardwareResetEpoch.value;
    return acquired;
}
void **replaceBinding;
bool replaceOnReady;
bool ready(const NativeWakeReference &) {
    if (replaceBinding) *replaceBinding=&replacement;
    if (resetDuringReady) ++RenoirVm::hardwareResetEpoch.value;
    if (replaceOnReady) owner = &replacement;
    return awake;
}
void release(const NativeWakeReference &) { assert(referenceCount > 0); --referenceCount; ++releases; }
RenoirWake::Result independentReadiness() { return RenoirWake::Result::Unchecked; }

int main() {
    const WakeControl callbacks{gfxWakeRequired, acquire, ready, release, independentReadiness, directParentWake};
    {
        const RenoirAdmission::Enable transition{true};
        assert(transition.ready());
        const ScopedWakeHold denied{&gpu};
        assert(!denied.ready());
        assert(!withSchedulerWake(nullptr, [] { assert(false); return true; }));
    }
    const ScopedWakeHold unpublished{&gpu};
    setWakeControl(callbacks);
    assert(!unpublished.ready());
    const ScopedWakeHold disabled{&gpu};
    assert(disabled.ready());
    enabled = true;
    assert(!disabled.ready());
    enabled = false;
    struct SchedulerFixture { void *prefix[3]{}; void *hardware = &gpu; } scheduler;
    int publications = 0;
    const auto publish = [&] { ++publications; return true; };
    assert(withSchedulerWake(&scheduler, publish));
    assert(publications == 1 && acquires == 0);
    enabled = true;
    vmAckLock = false;
    assert(!withSchedulerWake(&scheduler, publish));
    vmAckLock = true;
    takesReference = true;
    assert(!withSchedulerWake(&scheduler, publish));
    assert(publications == 1 && acquires == 1 && releases == 1 && referenceCount == 0);
    acquired = true;
    assert(!withSchedulerWake(&scheduler, publish));
    assert(publications == 1 && acquires == 2 && releases == 2 && referenceCount == 0);
    awake = true;
    assert(withSchedulerWake(&scheduler, [&] {
        assert(referenceCount == 1 && schedulerWakeReady(&scheduler));
        assert(withMappingWake(&gpu, [] { return true; }, [] { return true; }));
        assert(!withMappingWake(&gpu, [] { return false; }, [] { assert(false); return true; }));
        ScopedWakeHold nested{&gpu,true};
        assert(nested.ready() && referenceCount==1 && !nested.takeReference().hardware);
        assert(!nested.ready());
        int other;
        const ScopedWakeHold foreign{&other,true};
        assert(!foreign.ready());
        owner = &replacement;
        assert(!withSchedulerWake(&scheduler, publish));
        owner = &table;
        void *otherSmu = owner;
        cgpgSmuOwner = &otherSmu;
        assert(!schedulerWakeReady(&scheduler));
        cgpgSmuOwner = nullptr;
        assert(!withSchedulerWake(&scheduler, publish));
        cgpgSmuOwner = &owner;
        scheduler.hardware = &other;
        assert(!withSchedulerWake(&scheduler, publish));
        scheduler.hardware = nullptr;
        assert(!schedulerWakeReady(&scheduler));
        scheduler.hardware = &gpu;
        assert(withSchedulerWake(&scheduler, publish));
        assert(referenceCount == 1);
        ++RenoirVm::hardwareResetEpoch.value;
        assert(!schedulerWakeReady(&scheduler));
        assert(!withSchedulerWake(&scheduler, publish));
        return true;
    }));
    assert(publications == 2 && acquires == 3 && releases == 3 && referenceCount == 0);
    assert(!schedulerWakeReady(&scheduler));

    awake = false;
    retryScheduler(&scheduler);
    assert(schedulerWakeDeferred == &scheduler && referenceCount == 0);
    awake = true;
    originalSchedulerRetry = [](void *owner) { assert(schedulerWakeReady(owner) && referenceCount == 1); };
    retryScheduler(&scheduler);
    assert(referenceCount == 0 && !schedulerWakeReady(&scheduler));
    assert(!schedulerWakeDeferred);
    int unrelated;
    schedulerWakeDeferred = &unrelated;
    retryScheduler(&scheduler);
    assert(schedulerWakeDeferred == &unrelated);
    schedulerWakeDeferred = &scheduler;
    originalSchedulerRetry = [](void *s) {
        assert(!schedulerWakeDeferred);
        schedulerWakeDeferred = s;
    };
    retryScheduler(&scheduler);
    assert(schedulerWakeDeferred == &scheduler);
    replaceOnReady = true;
    assert(!withSchedulerWake(&scheduler, publish));
    assert(referenceCount == 0 && publications == 2);
    replaceOnReady = false;
    owner = &table;
    {
        const ScopedWakeHold wake{&gpu};
        assert(wake.retirementReadiness() == RenoirWake::Result::Ready);
        awake = false;
        assert(wake.retirementReadiness() == RenoirWake::Result::Unchecked);
    }
    assert(referenceCount == 0);
    awake = true;
    {
        ScopedWakeHold held{&gpu};
        auto ref = held.takeReference();
        assert(!held.ready() && referenceCount == 1);
        releaseWakeReference(ref);
    }
    takesReference = false;
    assert(!withSchedulerWake(&scheduler, publish));
    assert(referenceCount == 0 && publications == 2);

    takesReference = true;
    void *accelerator[0x1a40 / sizeof(void *)]{};
    void *queue[0x138 / sizeof(void *)]{};
    void *manager[3]{};
    accelerator[0x1a38 / sizeof(void *)] = &gpu;
    queue[0x128 / sizeof(void *)] = accelerator;
    queue[0x120 / sizeof(void *)] = manager;
    manager[2] = &gpu;
    {
        static int calls;
        static int videoTable;
        static void *video[0x5b0/sizeof(void *)]{};
        videoContextTable=&videoTable;
        video[0]=&videoTable;
        video[0x5a0/8]=&gpu;
        video[0x5a8/8]=accelerator;
        originalVideoSubmit=[](void *ctx,void *in,void *out,UInt64 n,UInt64 *written) {
            assert(ctx==video && in==&gpu && out==&videoTable && n==136 && written);
            if (enabled && video[0]==&videoTable && video[0x5a0/8]) {
                assert(referenceCount==1);
                ScopedWakeHold child{&gpu,true};
                assert(child.ready() && referenceCount==1);
            }
            ++calls;
            *written=42;
            return 37;
        };
        UInt64 written=0;
        auto submit=[&] {return submitVideoData(video,&gpu,&videoTable,136,&written);};
        const int count=acquires;
        awake=false;
        assert(submit()==kIOReturnNotReady && !written && !calls && !referenceCount);
        awake=true;
        assert(submit()==37 && written==42 && calls==1 && !referenceCount);
        assert(withClientWake(accelerator,submit)==37 && calls==2 && !referenceCount);
        assert(acquires==count+3);
        resetDuringAcquire=true;
        assert(submit()==kIOReturnNotReady && calls==2 && !referenceCount);
        resetDuringAcquire=false;
        interruptContext=true;
        assert(submit()==kIOReturnNotReady && calls==2 && !referenceCount);
        interruptContext=false;
        withPowerTransition([&] {assert(submit()==kIOReturnNotReady);});
        video[0]=nullptr;
        assert(submit()==37 && calls==3);
        video[0]=&videoTable;
        enabled=false;
        assert(submit()==37 && calls==4);
        enabled=true;
        assert(acquires==count+4);
        replaceBinding=&video[0x5a0/8];
        assert(submit()==kIOReturnNotReady && calls==4 && !referenceCount);
        replaceBinding=nullptr;
        bootRestoreOnly=true;
        enabled=false;
        assert(submit()==37 && !sources && !videoSubmissions);
        originalVideoSubmit=[](void*,void*,void*,UInt64,UInt64*){return 0;};
        assert(!submit() && sources==VideoSource && videoSubmissions==1);
        video[0]=nullptr;
        assert(!submit() && videoSubmissions==1);
        enabled=true;
        bootRestoreOnly=false;
    }
    assert(!mappedQueueReady(queue));
    auto unreachable = [] { assert(false); return 0; };
    {
        ScopedWakeHold outer{&gpu,true};
        const int initial=acquires;
        Detail::DirectProducer entry{1,false,&gpu,RenoirVm::hardwareResetEpoch.value,&outer};
        Detail::directProducers=&entry;
        {
            ScopedWakeHold inner{&gpu,true};
            assert(inner.ready() && referenceCount==1 && acquires==initial);
            assert(*outer.ownerSnapshot().shares==2);
        }
        assert(*outer.ownerSnapshot().shares==1);
        entry.blocked=true;
        assert(!ScopedWakeHold(&gpu,true).ready());
        entry.blocked=false;
        ++entry.wakeGeneration;
        assert(!ScopedWakeHold(&gpu,true).ready());
        assert(acquires==initial && !Detail::locked);
        Detail::directProducers=nullptr;
    }
    NativeWakeReference batch{};
    const int beforeBatch=acquires;
    assert(withClientWake(accelerator, [&] {
        ScopedWakeHold child{&gpu,true};
        batch=child.retainBatchReference(&gpu);
        assert(batch.hardware && batch.shares && *batch.shares==2);
        assert(!child.retainBatchReference(&replacement).hardware);
        auto extra=child.retainBatchReference(&gpu);
        assert(*batch.shares==3);
        releaseWakeReference(extra);
        interruptContext=true;
        assert(!child.retainBatchReference(&gpu).hardware);
        interruptContext=false;
        return 7;
    })==7);
    assert(referenceCount==1 && acquires==beforeBatch+1 && *batch.shares==1);
    releaseWakeReference(batch);
    assert(!referenceCount);
    const int initialAcquires = acquires;
    withPowerTransition([&] {
        assert(inPowerTransition());
        assert(!withSchedulerWake(&scheduler, unreachable));
        assert(!withMappingWake(&gpu, [] { return true; }, unreachable));
        assert(withClientWake(accelerator, unreachable) == kIOReturnNotReady);
        withPowerTransition([&] { assert(!ScopedWakeHold(&gpu,true).ready()); });
        assert(inPowerTransition());
    });
    assert(!inPowerTransition() && acquires==initialAcquires);
    assert(withSchedulerWake(&scheduler, [&] {
        SchedulerFixture second;
        assert(mappedQueueReady(queue));
        manager[2]=&replacement;
        assert(!mappedQueueReady(queue));
        manager[2]=&gpu;
        interruptContext=true;
        assert(!mappedQueueReady(queue));
        interruptContext=false;
        const auto count = acquires;
        assert(!withSchedulerWake(&second, unreachable));
        assert(withClientWake(accelerator, [&] {
            assert(mappedQueueReady(queue) && referenceCount == 1);
            return 42;
        }) == 42);
        interruptContext = true;
        assert(!withSchedulerWake(&scheduler, unreachable));
        assert(withClientWake(accelerator, unreachable) == kIOReturnNotReady);
        interruptContext = false;
        ++RenoirVm::hardwareResetEpoch.value;
        assert(withClientWake(accelerator, unreachable) == kIOReturnNotReady);
        assert(acquires == count && referenceCount == 1 && !mappedQueueReady(queue));
        return true;
    }));
    assert(!referenceCount && !clientWakeHead && !schedulerWakeHead);
    awake = false;
    assert(withClientWake(accelerator, unreachable) == kIOReturnNotReady);
    assert(!referenceCount && !clientWakeHead);
    awake = true;
    const auto before = acquires;
    assert(withClientWake(accelerator, [&] {
        assert(mappedQueueReady(queue) && referenceCount == 1);
        const ScopedWakeHold direct{&gpu,true};
        assert(direct.ready() && referenceCount==1);
        interruptContext=true;
        assert(!mappedQueueReady(queue) && !schedulerWakeReady(&scheduler));
        assert(!withMappingWake(&gpu, [] { return true; }, unreachable));
        assert(!direct.ready() && !ScopedWakeHold(&gpu,true).ready());
        interruptContext=false;
        assert(direct.ready());
        assert(withMappingWake(&gpu, [] { return true; }, [] { return true; }));
        assert(withSchedulerWake(&scheduler, publish));
        assert(withSchedulerWake(&scheduler, [&] {
            SchedulerFixture replacementScheduler;
            assert(!withSchedulerWake(&replacementScheduler, unreachable));
            assert(mappedQueueReady(queue) && referenceCount==1);
            assert(!withMappingWake(&gpu, [&] {
                scheduler.hardware = &replacement;
                return true;
            }, unreachable));
            assert(!mappedQueueReady(queue));
            scheduler.hardware = &gpu;
            assert(withMappingWake(&gpu, [] { return true; }, [] { return true; }));
            return true;
        }));
        assert(!schedulerWakeHead);
        assert(withClientWake(accelerator, [] { return 17; }) == 17);
        manager[2] = &replacement;
        assert(!mappedQueueReady(queue));
        manager[2] = &gpu;
        owner = &replacement;
        assert(!mappedQueueReady(queue));
        owner = &table;
        ++RenoirVm::hardwareResetEpoch.value;
        assert(!direct.ready() && !ScopedWakeHold(&gpu,true).ready());
        assert(!withMappingWake(&gpu, [] { return true; }, unreachable));
        assert(!mappedQueueReady(queue) && !withSchedulerWake(&scheduler, publish));
        assert(withClientWake(accelerator, unreachable) == kIOReturnNotReady);
        return 31;
    }) == 31);
    assert(acquires == before + 1 && !referenceCount && !clientWakeHead);

    // Publish the parent's last share on a different thread. The holder
    // that observes zero is the only one allowed to release PowerPlay.
    const auto initialReleases=releases;
    NativeWakeReference later[32]{};
    {
        ScopedWakeHold root{&gpu};
        for(auto &share : later) {
            share=root.retainBatchReference(&gpu);
            assert(share.hardware==&gpu && share.shares);
        }
    }
    assert(referenceCount==1 && releases==initialReleases);
    std::vector<std::thread> workers;
    for(auto share : later) workers.emplace_back([share]{releaseWakeReference(share);});
    for(auto &worker : workers) worker.join();
    assert(!referenceCount && releases==initialReleases+1);
    {
        ScopedWakeHold direct{&gpu,true};
        assert(direct.ready());
        ++RenoirVm::hardwareResetEpoch.value;
        assert(!direct.ready() && !direct.retainBatchReference(&gpu).hardware);
    }
    assert(!referenceCount);
    // Ordinary holds can cross a reset inside either native callback,
    // even when the replacement uses identical hardware and SMU pointers.
    for (unsigned phase=0; phase<3; ++phase) {
        const auto before=releases;
        resetDuringAcquire=phase==0;
        {
            ScopedWakeHold root{&gpu};
            resetDuringAcquire=false;
            resetDuringReady=phase==1;
            if (phase==2) {
                assert(root.ready());
                ++RenoirVm::hardwareResetEpoch.value;
            }
            assert(!root.ready());
            resetDuringReady=false;
            assert(!root.ready() && !root.retainBatchReference(&gpu).hardware);
            assert(root.retirementReadiness()==RenoirWake::Result::Unchecked);
        }
        assert(!referenceCount && releases==before+1);
    }
    const auto savedEpoch = RenoirVm::hardwareResetEpoch.value;
    RenoirVm::hardwareResetEpoch.value = 0;
    {
        ScopedWakeHold sealed{&gpu,true};
        assert(!sealed.ready() && !referenceCount);
    }
    RenoirVm::hardwareResetEpoch.value = savedEpoch;
    NativeWakeReference occupied[128]{};
    for(auto &share : occupied) {
        ScopedWakeHold root{&gpu};
        share=root.takeReference();
        assert(share.shares);
    }
    {
        ScopedWakeHold full{&gpu};
        assert(full.ready() && !full.retainBatchReference(&gpu).hardware);
    }
    for(auto &share : occupied) releaseWakeReference(share);
    assert(!referenceCount);
    for(auto &slot : wakeShares) assert(!slot);
}
