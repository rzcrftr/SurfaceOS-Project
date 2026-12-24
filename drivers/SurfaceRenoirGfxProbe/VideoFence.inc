// X6000 calls the codec commit after publishing info+0x18 in channel+0x80.
// Completion can interrupt the commit. Do not follow retained addresses
// outside a native channel callback or use the synthetic reset timestamp.
using VcnCommit = UInt32 (*)(void *,void *);
using VcnNotify = void (*)(void *);
VcnCommit originalVcnEncode, originalVcnDecode;
VcnNotify originalVcnTimestamp, originalVcnReset, originalVcnFree;
IOSimpleLock *videoFenceLock;
RenoirVideo::Ledger videoLedger;
bool videoFenceRouted;
UInt64 videoCommits[2], scheduledVideo;
unsigned videoReject;
struct VideoLock {
    IOInterruptState state;
    VideoLock() : state(IOSimpleLockLockDisableInterrupt(videoFenceLock)) {}
    ~VideoLock() { IOSimpleLockUnlockEnableInterrupt(videoFenceLock,state); }
    VideoLock(const VideoLock &)=delete;
    VideoLock &operator=(const VideoLock &)=delete;
};

bool videoDrained() {
    if (!__atomic_load_n(&videoFenceRouted,__ATOMIC_ACQUIRE)) return false;
    VideoLock lock;
    return videoLedger.drained();
}
RenoirVideo::Ledger::Word videoWord(void *channel) {
    // Both timestampUpdated paths consume c0. Require the actual
    // hardware mapping installed by AMDHWChannel::init, never its mirror.
    auto word=schedulerField<RenoirVideo::Ledger::Word>(channel,0xc0);
    const auto addr=reinterpret_cast<uintptr_t>(word);
    return word!=schedulerField<RenoirVideo::Ledger::Word>(channel,0xb0) || !addr || (addr&3) || addr==reinterpret_cast<uintptr_t>(channel)+0x84 ? nullptr : word;
}

template<unsigned codec>
UInt32 vcnCommit(void *channel,void *info) {
    auto native=codec ? originalVcnDecode : originalVcnEncode;
    if (!__atomic_load_n(&videoFenceRouted,__ATOMIC_ACQUIRE) || !info ||
        (schedulerField<UInt8>(info,0)&2) || !schedulerField<UInt32>(info,0x4c))
        return native(channel,info);
    const RenoirAdmission::Producer producer;
    UInt64 ticket=0;
    {
        VideoLock lock;
        ++videoCommits[codec];
        const auto epoch=RenoirVm::hardwareResetEpoch.available();
        auto word=videoWord(channel);
        const auto stamp=schedulerField<UInt32>(info,0x18);
        const auto scheduler=schedulerField<UInt64>(channel,0xe0);
        if (scheduler!=UINT64_MAX) ++scheduledVideo;
        const unsigned reject=(!producer.ready()?1u:0u) | (!epoch?2u:0u) |
            (!word?4u:0u) | (videoLedger.resetting?8u:0u) |
            (stamp!=schedulerField<UInt32>(channel,0x80)?16u:0u);
        if (reject) {
            videoReject|=reject;
            ++videoLedger.faults;
            videoLedger.destroy(channel);
        } else {
            ticket=videoLedger.begin(channel,word,epoch,stamp,*word,codec,scheduler);
            if (!ticket) videoReject|=32;
        }
    }
    // The native submission has already committed its bookkeeping.
    // No software guard can safely reject this call at this layer.
    const auto result=native(channel,info);
    if (ticket) {
        VideoLock lock;
        const auto prior=videoLedger.completed;
        videoLedger.finish(channel,ticket,RenoirVm::hardwareResetEpoch.available(),result);
        if (videoLedger.completed!=prior) noteWakeSource(32u<<codec);
    }
    return result;
}

UInt64 videoLifetime=1;
unsigned videoJoined,videoJoinMiss;
void vcnTimestamp(void *channel) {
    RenoirVideo::Ledger::Channel proof{};
    UInt64 lifetime=0,serial=0;
    if (__atomic_load_n(&videoFenceRouted,__ATOMIC_ACQUIRE)) {
        VideoLock lock;
        auto *entry=videoLedger.find(channel);
        if (entry) {
            auto word=videoWord(channel);
            const auto epoch=RenoirVm::hardwareResetEpoch.available();
            if (entry->scheduler!=schedulerField<UInt64>(channel,0xe0) || !word || entry->word!=word || !epoch || entry->generation!=epoch || videoLedger.resetting)
                videoLedger.discard(*entry);
            else {
                const auto stamp=*word;
                if (gateTrial && stamp==entry->stamp && entry->scheduler<32 &&
                    __atomic_load_n(&queueOwnershipRouted,__ATOMIC_ACQUIRE) && schedulerWritebackLock) {
                    proof=*entry;
                    lifetime=videoLifetime;
                }
                const auto bit=32u<<entry->codec;
                const auto prior=videoLedger.completed;
                videoLedger.observe(channel,word,RenoirVm::hardwareResetEpoch.available(),stamp);
                if (videoLedger.completed!=prior) noteWakeSource(bit);
            }
        }
    }
    if (proof.channel) {
        const auto irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
        serial=writebackBindings.sample(channel);
        IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
    }
    originalVcnTimestamp(channel);
    if (!proof.channel || !serial) return;
    // The ledger saw this exact hardware word advance from a distinct
    // value at commit. A second scheduler sample may see an already
    // advanced consumer. Require native consumption, never the mirror alone.
    UInt32 submitted=0,consumed=0,physical=0;
    {
        VideoLock lock;
        if (!lifetime || lifetime!=videoLifetime || videoLedger.resetting || videoLedger.faults ||
            videoLedger.invalidated || videoLedger.find(channel) ||
            proof.generation!=RenoirVm::hardwareResetEpoch.available() ||
            videoWord(channel)!=proof.word || schedulerField<UInt64>(channel,0xe0)!=proof.scheduler)
            return;
        submitted=schedulerField<UInt32>(channel,0x80);
        consumed=schedulerField<UInt32>(channel,0x84);
        physical=__atomic_load_n(proof.word,__ATOMIC_ACQUIRE);
    }
    const auto irq=IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    if (serial==writebackBindings.sample(channel) &&
        lifetime==__atomic_load_n(&videoLifetime,__ATOMIC_ACQUIRE) &&
        proof.generation==RenoirVm::hardwareResetEpoch.available()) {
        const auto result=dispatchOwners.retireVideo(channel,proof.word,proof.generation,serial,
                                                    proof.stamp,submitted,consumed,physical);
        if (!result) __atomic_fetch_add(&videoJoined,1u,__ATOMIC_RELAXED);
        else __atomic_fetch_or(&videoJoinMiss,result,__ATOMIC_RELAXED);
    }
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock,irq);
}

template<bool reset>
void vcnInvalidate(void *channel) {
    {
        VideoLock lock;
        __atomic_fetch_add(&videoLifetime,1ULL,__ATOMIC_RELEASE);
        videoLedger.destroy(channel);
        if (reset) ++videoLedger.resetting;
    }
    if (reset) originalVcnReset(channel);
    else originalVcnFree(channel);
    if (reset) {
        VideoLock lock;
        --videoLedger.resetting;
    }
}
