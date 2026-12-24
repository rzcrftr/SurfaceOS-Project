#include <cstddef>
#include "GfxAdmission.hpp"
unsigned RenoirAdmission::state;

#include <cassert>
#include <cstdint>
using UInt8 = uint8_t;
using UInt64 = uint64_t;
template <typename T> T &field(void *p, size_t off) { return *reinterpret_cast<T *>(static_cast<char *>(p)+off); }
bool locked, awake, wakeRequired=true;
int references, acquired; bool sealed; void (*onAcquire)();
int view;
int eventsLock;
int IOSimpleLockLockDisableInterrupt(int) { assert(!locked); locked=true; return 0; }
void IOSimpleLockUnlockEnableInterrupt(int,int) { assert(locked); locked=false; }
struct NativeWakeReference { void *hardware=nullptr, *smu=nullptr, *powerPlayOwner=nullptr; };
void releaseWakeReference(const NativeWakeReference &wake) { assert(!locked); if(wake.hardware) --references; }
bool interrupted;
bool ml_at_interrupt_context() { return interrupted; }
struct ScopedWakeHold {
    NativeWakeReference ownerSnapshot() const { return {&view}; }
    bool ready() const { assert(!locked); if (onAcquire) onAcquire(); return awake; }
    NativeWakeReference retainBatchReference(void *hardware) const {
        assert(!locked);
        ++acquired;
        if (!ready()) return {};
        ++references;
        return {hardware};
    }
} parentHold;
struct Event {
    NativeWakeReference blitWake;
    bool stopping=false, vmids=false;
    void *blitWakeManager=nullptr;
    UInt64 blitPublication = 0;
    UInt64 blitWakeStamp=0, blitWakeGeneration=0;
    bool hasVmidRetirements() const { return vmids; }
    unsigned blitWakeReleases=0;
    void notifyCloseProgress() {assert(locked);}
    void retain() {}
    void release() {}
    bool endBlitBatch() { assert(locked); return true; }
} event;
Event *findEvent(void *) { assert(locked); return &event; }
bool unlinkDetachedEvent(Event *) { assert(locked); return false; }
bool ready() { return true; }
bool directAdmissionReady=true;
namespace RenoirVm {
struct Epoch { UInt64 epoch=1; UInt64 available() const { return sealed?0:epoch; } bool blocksRecoveryPublication() const { return sealed; } } hardwareResetEpoch;
}
void (*duringEnd)(void *,UInt64);
auto originalEndBlitBatch=[](void *m, UInt64 stamp) {
    assert(!locked && references==1);
    if(duringEnd) duringEnd(m,stamp);
};

using RetirementEvent=Event;
using UInt32=uint32_t;
bool nativeWakeRequired() { return wakeRequired; }
int current_thread() { return 1; }
struct DirectProducer {
    void *accelerator, *manager;
    int thread=1;
    bool blocked=false;
    const void *heldHardware=&view;
    UInt64 wakeGeneration=1;
    DirectProducer *next=nullptr;
    const ScopedWakeHold *hold=&parentHold;
};
DirectProducer *directProducers;
int claims;
bool originalGetBlitBuffer(void *, void *, UInt32, const void *) {
    assert(!locked);
    ++claims;
    return true;
}
#include "BlitAdmission.inc"
#include "BlitEnd.inc"

int main() {
    alignas(void *) char accelerator[0x1a40]{};
    alignas(void *) char manager[0x30]{};
    auto &hw=field<void *>(accelerator,0x1a38);
    hw=&view;
    field<void *>(manager,0x10)=accelerator;
    auto &batch=field<UInt8>(manager,0x28);
    auto &stamp=field<UInt64>(manager,0x20);
    batch=1;
    stamp=35;
    DirectProducer producer{accelerator,manager};
    directProducers=&producer;
    auto claim=[&] { return getBlitBuffer(manager,nullptr,0,nullptr); };
    {
        const RenoirAdmission::Enable transition{true};
        assert(transition.ready());
        wakeRequired=false;
        assert(!claim() && !claims);
        wakeRequired=true;
    }
    RenoirAdmission::retainOutstanding();
    assert(!claim() && references==0);
    awake=true;
    onAcquire=[] { ++event.blitPublication; };
    assert(!claim() && references==0);
    onAcquire=[] { sealed=true; };
    assert(!claim() && references==0);
    onAcquire=nullptr;
    sealed=false;
    onAcquire=[] { ++RenoirVm::hardwareResetEpoch.epoch; };
    assert(!claim() && !references);
    onAcquire=nullptr;
    assert(!claim());
    producer.wakeGeneration=RenoirVm::hardwareResetEpoch.epoch;
    assert(!holdBlitBatchWake(manager,accelerator,34,&parentHold));
    assert(claim() && references==1);
    const int held=acquired;
    onAcquire=[] { ++event.blitPublication; };
    assert(!claim() && references==1);
    onAcquire=nullptr;
    event.blitWake.powerPlayOwner=&view;
    assert(!claim());
    event.blitWake.powerPlayOwner=nullptr;
    interrupted=true;
    assert(!claim() && references==1);
    interrupted=false;
    producer.hold=nullptr;
    assert(!claim() && references==1);
    producer.hold=&parentHold;
    event.vmids=true;
    assert(!claim() && !holdBlitBatchWake(manager,accelerator,35,&parentHold));
    event.vmids=false;
    sealed=true;
    assert(!claim() && !holdBlitBatchWake(manager,accelerator,35,&parentHold));
    sealed=false;
    event.stopping=true;
    assert(!claim());
    event.stopping=false;
    hw=&acquired;
    assert(!claim());
    hw=&view;
    stamp=36;
    assert(!holdBlitBatchWake(manager,accelerator,35,&parentHold));
    awake=false;
    assert(!claim() && references==1 && event.blitWakeStamp==35);
    awake=true;
    assert(claim() && references==1 && event.blitWakeStamp==36 && acquired==held+2);
    duringEnd=[](void *m, UInt64 stamp) {
        assert(!event.blitWake.hardware && event.blitWakeReleases==1);
        RenoirAdmission::retainOutstanding();
        assert(holdBlitBatchWake(m,field<void *>(m,0x10),stamp,&parentHold));
        assert(references==2);
    };
    endBlitBatch(manager,36);
    duringEnd=nullptr;
    assert(event.blitWake.hardware==hw && references==1 && !event.blitWakeReleases);
    assert(!RenoirAdmission::Enable{true}.ready());
    ++RenoirVm::hardwareResetEpoch.epoch;
    producer.wakeGeneration=RenoirVm::hardwareResetEpoch.epoch;
    assert(!claim() && references==1);
    endBlitBatch(manager,36);
    assert(RenoirAdmission::Enable{true}.ready());
    assert(references==0 && !event.blitWake.hardware && !event.blitWakeReleases);
    batch=0;
    producer.heldHardware=nullptr;
    assert(!claim());
    producer.heldHardware=&view;
    producer.accelerator=nullptr;
    assert(!claim());
    producer.accelerator=accelerator;
    sealed=true;
    assert(!claim());
    sealed=false;
    event.vmids=true;
    assert(!claim());
    event.vmids=false;
    assert(claim() && claims==3);
}
