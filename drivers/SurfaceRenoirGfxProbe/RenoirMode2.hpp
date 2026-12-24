#pragma once

#include <Headers/kern_api.hpp>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <mach-o/loader.h>

#include "RenoirResetEpoch.hpp"

namespace RenoirMode2 {

using GetContext = const void *(*)(const void *);

struct AppleBindings {
    GetContext getDevice;
    GetContext getIpi;
    GetContext getSmu;
    mach_vm_address_t smuDispatcher;
    bool mode2ArgumentVerified;
};

// The caller owns adapter-wide serialization, submission admission and all
// mapping holds.
// Stop closes and drains native publication before the adapter stops PM4.
// Ready confirms physical graphics and register access after BGM and SMU
// recovery and before GVM accesses the hubs. Reconcile then confirms the
// restored client translations and makes any page-table writes visible.
// The final system-domain invalidation finishes before Apple restores
// the remaining IPs. CompleteRetirements runs only after that walk succeeds
// and the engines are still quiescent. Keep submission closed throughout.
// GartDeadline supplies the absolute clock deadline for an incomplete ACK.
// The caller owns the exclusive epoch across this call and verifies its
// saved work and scheduler readiness before releasing the publication seal.
using Stop = bool (*)(void *owner);
using Ready = bool (*)(void *owner);
struct ClientTranslations {
    // Native VM registers, in order: control, root low/high, start low/high,
    // end low/high. VMID 0 belongs to the system domain.
    static constexpr unsigned HubCount = 2;
    static constexpr unsigned ClientCount = 15;
    static constexpr unsigned RegisterCount = 7;
    UInt32 registers[HubCount][ClientCount][RegisterCount]{};
};
using Reconcile = bool (*)(void *owner, const void *gvm, const ClientTranslations &saved);
using CompleteRetirements = bool (*)(void *owner, uint64_t generation);
using GartDeadline = UInt64 (*)(void *owner);

// Serialize the complete Mode 2 command with all live MP1 transactions,
// including separate PowerPlay argument reads. Scope this to the firmware
// dispatch so Apple's pre-reset and post-reset callbacks can take their own
// native power-management locks.
struct MailboxExclusion {
    bool (*acquire)(void *owner, const void *smu);
    void (*release)(void *owner, const void *smu);
};

enum class Result : unsigned {
    Unavailable,
    Busy,
    StopRejected,
    PreResetRejected,
    MailboxUnavailable,
    DispatchRejected,
    PostResetRejected,
    ReadinessRejected,
    ReconciliationRejected,
    GartInvalidateRejected,
    RestartRejected,
    Complete,
    ChannelResetRejected,
    UserQueueSuspendRejected,
    UserQueueResumeRejected,
};

namespace Detail {

struct Invocation;
using NativeEngineOwnerFailures = UInt32 (*)(const void *hardware, const void *services);
inline NativeEngineOwnerFailures nativeEngineOwnerFailures;
using StopNativePm4 = bool (*)(const void *hardware);
inline StopNativePm4 stopNativePm4;
using Pm4BindingOperation = bool (*)(Invocation &);
using CapturePm4Binding = UInt32 (*)(Invocation &, bool);
inline CapturePm4Binding captureNativePm4;
inline Pm4BindingOperation resumeNativePm4;
inline Pm4BindingOperation suspendNativeUserQueues, resumeNativeUserQueues;
inline void (*releaseNativeUserQueues)(Invocation &);
inline UInt32 selectedResetMode = UINT32_MAX;

using StatusFunction = UInt32 (*)(const void *);
using FlagFunction = bool (*)(const void *);
using VmRead = UInt32 (*)(const void *, UInt32, UInt32, UInt32);
using VmWrite = void (*)(void *, UInt32, UInt32, UInt32, UInt32);
using InvalidateHub = UInt32 (*)(const void *, UInt32, UInt32);
using SdmaRead = UInt32 (*)(const void *, UInt32, UInt32, UInt32);
using MediaRead = UInt32 (*)(const void *, UInt32, UInt32);
using GcRead = UInt32 (*)(const void *, UInt32, UInt32);

struct TtlEvent {
    UInt32 id;
    UInt32 data;
};

using EventSequence = bool (*)(const void *, const TtlEvent *);
using IpiEntry = bool (*)(const void *, UInt32, UInt32, const TtlEvent *);

constexpr UInt32 PreReset = 10;
constexpr UInt32 PostReset = 11;
constexpr UInt32 PostResetSequence = 7;
constexpr UInt32 BootGraphicsManager = 3;
constexpr UInt32 GraphicsVirtualMemory = 5;
constexpr UInt32 SystemManagement = 8;
constexpr UInt32 Graphics = 7;
constexpr UInt32 SystemDma = 2;
constexpr UInt32 VideoCodec = 9;
constexpr UInt32 Jpeg = 15;
constexpr UInt32 AppleMode2 = 3;
constexpr UInt32 AppleGcResetFailure = 3;
constexpr UInt32 GfxHub = 1;
constexpr UInt32 MmHub = 2;
constexpr UInt32 BothHubs = GfxHub | MmHub;
constexpr UInt32 VmContextControl = 0;
constexpr UInt32 VmPageTableBaseLow = 1;
constexpr UInt32 VmPageTableBaseHigh = 2;
constexpr UInt32 SystemContext = 0;
constexpr UInt32 VmContextCount = 16;
constexpr UInt32 InvalidateEngine = 0;
constexpr UInt32 InvalidateRangeLow = 0x3c;
constexpr UInt32 InvalidateRangeHigh = 0x3d;
constexpr UInt32 InvalidateRequest = 0x3e;
constexpr UInt32 InvalidateAck = 0x3f;
constexpr UInt32 SystemVmidMask = 1;
constexpr UInt32 AllVmidMask = (1u << VmContextCount) - 1;

inline AppleBindings apple{};
inline GetContext getTls, getExtServices, getGc, getGvm, getSdma, getVcn;
inline GetContext getJpeg;
inline MediaRead readVcn, readJpeg;
inline SdmaRead readSdma;
inline GcRead readGc;
inline mach_vm_address_t vcnEngineInit;
inline StatusFunction resetAdapter, smuReset, getResetMode;
inline FlagFunction isSriovVf, isSriovPf;
inline StatusFunction originalGcReset;
inline EventSequence originalEventSequence;
inline IpiEntry originalIpiEntry;
inline VmRead readVm;
inline VmWrite originalWriteVm;
inline InvalidateHub invalidateHub;
inline mach_vm_address_t amdTtlServicesVtable, nativeGcReset, originalSmuMailbox, gmmCallback;
inline mach_vm_address_t preResetReturn, postResetReturn, gcResetReturn, ipiEntryReturn;
inline mach_vm_address_t nativeGvmEvent, nativeVmEvent, rootLowReturn, rootHighReturn;
inline mach_vm_address_t invalidateWriteReturn, invalidateOrderReturn;
inline mach_vm_address_t verifiedResetCallback;
inline bool installed;
inline const MailboxExclusion *mailboxExclusion;

constexpr size_t NootedRedResetOffset = 0x36140;
constexpr size_t NootedRedMailboxOffset = NootedRedResetOffset + 14 + 0x2f4302;
constexpr UInt8 RenoirResetCallback[] = {
    0x55, 0x48, 0x89, 0xe5, 0x8b, 0x56, 0x04, 0x48, 0x8b, 0x05, 0x02,
    0x43, 0x2f, 0x00, 0xbe, 0x1e, 0x00, 0x00, 0x00, 0x5d, 0xff, 0xe0
};

struct Owners {
    const void *device;
    const void *tls;
    const void *ipi;
    const void *gc;
    const void *gvm;
    const void *smu;
    mach_vm_address_t smuCallback;
    const void *gcContext;
    const void *smuContext;
    const void *gvmContext;
    const void *vmContext;

    bool operator==(const Owners &other) const {
        return device == other.device && tls == other.tls && ipi == other.ipi &&
               gc == other.gc && gvm == other.gvm && smu == other.smu &&
               smuCallback == other.smuCallback && gcContext == other.gcContext &&
               smuContext == other.smuContext && gvmContext == other.gvmContext && vmContext == other.vmContext;
    }
};

struct UserQueueEvidence {
    const char *blocker = nullptr;
    const char *transportBlocker = nullptr;
    UInt32 registered = 0;
    UInt32 resident = 0;
    UInt32 pending = 0;
    UInt32 mapped = 0;
};

struct Invocation {
    const void *services;
    const void *ttl;
    Owners native;
    void *owner;
    const void *hardware;
    Ready ready;
    Reconcile reconcile;
    GartDeadline gartDeadline;
    MailboxExclusion mailbox;
    uint64_t resetGeneration = 0;
    bool pm4StopVerified = false;
    const TtlEvent *postEvent = nullptr;
    UInt32 postIpCount = 0;
    UInt32 postIpIndex = 0;
    bool preResetEntered = false;
    bool nativePreReset = false;
    bool firmwareDispatched = false;
    bool firmwareAccepted = false;
    bool restoringGart = false;
    UInt32 rootLow = 0;
    UInt32 rootHigh = 0;
    unsigned capturedRoot = 0;
    bool invalidRoot = false;
    UInt32 invalidatingHub = 0;
    UInt32 invalidateValue = 0;
    bool invalidateOrdered = false;
    bool reconciled = false;
    ClientTranslations clients{};
    Result result = Result::PreResetRejected;
    struct {
        void *engine = nullptr;
        const void *scheduler = nullptr;
        const void *cail = nullptr;
        const void *kiq = nullptr;
        const void *userQueues = nullptr;
        UInt32 userQueueProcesses = 0;
        UserQueueEvidence userQueueEvidence;
        bool kiqInitialized = false;
        bool binding = false;
        bool kiqMapped = false;
        void *runlistLock = nullptr;
        void *rosterLock = nullptr;
        void *hiq = nullptr;
        UInt32 runlistIndex = 0;
        UInt64 runlistToken = 0;
        struct Ring {
            const void *object;
            mach_vm_address_t table;
            UInt64 base;
            UInt64 readPointer;
            UInt32 size;
            UInt64 queueAddress;
        } rings[6]{};
    } pm4{};
};

// Only the thread holding this token can read or dereference the stack record.
inline thread_t activeThread;
inline Invocation *activeInvocation;

template <typename Value>
Value field(const void *object, size_t offset) {
    Value value;
    __builtin_memcpy(&value, static_cast<const UInt8 *>(object) + offset, sizeof(value));
    return value;
}

template <size_t Size>
bool matches(mach_vm_address_t base, size_t size, mach_vm_address_t address,
             const UInt8 (&signature)[Size]) {
    return address >= base && address - base <= size && Size <= size - (address - base) &&
           memcmp(reinterpret_cast<const void *>(address), signature, Size) == 0;
}

inline bool checkedTopology(const void *tls, const void *ttl, const void *ipi) {
    if (!tls || field<const void *>(tls, 0) != ttl || field<const void *>(tls, 8) != ipi)
        return false;
    const auto count = field<UInt32>(tls, 0x10);
    const auto *ids = reinterpret_cast<const UInt32 *>(static_cast<const UInt8 *>(tls) + 0x14);
    if (count < 6 || count > 32 || ids[0] != BootGraphicsManager || ids[1] != SystemManagement ||
        ids[2] != GraphicsVirtualMemory)
        return false;

    UInt32 engines = 0;
    for (UInt32 index = 0; index < count; ++index) {
        const auto id = ids[index];
        if (!id || id > 16 || (engines & (1u << id)))
            return false;
        engines |= 1u << id;
    }
    constexpr UInt32 required = (1u << Graphics) | (1u << SystemDma) | (1u << VideoCodec);
    return (engines & required) == required;
}

inline bool getLiveOwners(const void *services, const void *ttl, Owners &owners) {
    if (!ttl || field<const void *>(services, 0x38) != ttl)
        return false;
    const auto *device = apple.getDevice(ttl);
    const auto *descriptor = device ? field<const void *>(device, 0xe8) : nullptr;
    const auto *policy = descriptor ? field<const UInt8 *>(descriptor, 0x38) : nullptr;
    if (!policy || field<UInt64>(descriptor, 0) != 0x8e || (*policy & 0x44) != 0x40 ||
        isSriovVf(ttl) || isSriovPf(ttl))
        return false;

    const auto *ipi = apple.getIpi(ttl);
    const auto *tls = getTls(ttl);
    if (!ipi || field<const void *>(ipi, 0) != ttl || !checkedTopology(tls, ttl, ipi))
        return false;
    const auto *ext = getExtServices(ttl);
    if (!ext || field<const void *>(ext, 0x258) != services ||
        field<mach_vm_address_t>(ext, 0x2c0) != gmmCallback)
        return false;

    const auto *smu = apple.getSmu(ipi);
    const auto *gc = getGc(ipi);
    const auto *gvm = getGvm(ipi);
    if (!smu || !gc || !gvm || field<const void *>(smu, 0) != ipi ||
        field<mach_vm_address_t>(smu, 0x40) != apple.smuDispatcher ||
        field<mach_vm_address_t>(gc, 0xc8) != nativeGcReset)
        return false;
    const auto *smuContext = field<const void *>(smu, 0x28);
    const auto *gcContext = field<const void *>(gc, 0x28);
    const auto *gvmContext = field<const void *>(gvm, 0x28);
    const auto *vmContext = gvmContext ? field<const void *>(gvmContext, 0xe88) : nullptr;
    const auto *registerCallbacks = gvmContext ? field<const void *>(gvmContext, 0xe48) : nullptr;
    if (!smuContext || !gcContext || !vmContext || !registerCallbacks ||
        field<mach_vm_address_t>(gvm, 0x30) != nativeGvmEvent ||
        field<const void *>(vmContext, 0) != gvmContext || !field<const void *>(vmContext, 0x510) ||
        field<mach_vm_address_t>(vmContext, 0x518) != nativeVmEvent ||
        !field<mach_vm_address_t>(registerCallbacks, 0x38) || !field<mach_vm_address_t>(registerCallbacks, 0x40))
        return false;

    const auto callback = field<mach_vm_address_t>(smuContext, 0x6e8);
    const auto *code = reinterpret_cast<const void *>(callback);
    if (!callback || callback != __atomic_load_n(&verifiedResetCallback, __ATOMIC_ACQUIRE) ||
        memcmp(code, RenoirResetCallback, sizeof(RenoirResetCallback)) != 0 ||
        field<mach_vm_address_t>(code, NootedRedMailboxOffset - NootedRedResetOffset) != originalSmuMailbox)
        return false;
    owners = {device, tls, ipi, gc, gvm, smu, callback, gcContext, smuContext, gvmContext, vmContext};
    return true;
}

inline bool verifyResetOwners(const Invocation &entry) {
    Owners live{};
    return getLiveOwners(entry.services, entry.ttl, live) && live == entry.native;
}

inline bool pm4Quiescent(const Owners &owners) {
    const auto *callbacks = field<const void *>(owners.gcContext, 8);
    if (!callbacks || !field<const void *>(callbacks, 8) || !field<mach_vm_address_t>(callbacks, 0x40))
        return false;

    // Native gc_reg_offset uses the first GC segment for CP_DMA and GRBM.
    constexpr UInt32 RenoirGcBase = 0x2000;
    constexpr UInt32 GcAccess = 0xb;
    constexpr UInt32 BackendClean = (1u << 12) | (1u << 13);
    constexpr UInt32 CommandFetchPending = (1u << 7) | (1u << 8);
    constexpr UInt32 GdsDmaPending = 1u << 9;
    constexpr UInt32 PipelineBusy = 0xf7ffc000;
    constexpr UInt32 CpDmaBusy = 1u << 31;
    if (field<UInt32>(owners.gcContext, 0xec) != RenoirGcBase)
        return false;
    const auto status = readGc(owners.gcContext, RenoirGcBase + 4, GcAccess);
    const auto cpDma = readGc(owners.gcContext, RenoirGcBase + 0x1a0, GcAccess);
    return status != UINT32_MAX && cpDma != UINT32_MAX &&
        (status & BackendClean) == BackendClean && !(status & (CommandFetchPending | GdsDmaPending | PipelineBusy)) &&
        !(cpDma & CpDmaBusy);
}

struct MediaIdleSample {
    UInt32 power = UINT32_MAX;
    UInt32 fsm = UINT32_MAX;
    UInt32 status = UINT32_MAX;
};

inline const char *vcnIdleBlocker(const Owners &owners, MediaIdleSample &sample) {
    const auto *vcn = getVcn(owners.ipi);
    if (!vcn || field<const void *>(vcn, 0) != owners.ipi || field<UInt32>(vcn, 0x28) != 1)
        return "topology";
    const auto *instance = field<const void *>(vcn, 0x30);
    const auto *engine = instance ? field<const void *>(instance, 8) : nullptr;
    const auto *metadata = engine ? field<const void *>(engine, 0x10) : nullptr;
    const auto *callbacks = engine ? field<const void *>(engine, 0) : nullptr;
    const auto *queueManager = engine ? field<const void *>(engine, 0x18) : nullptr;
    if (!metadata || field<mach_vm_address_t>(metadata, 0x3f0) != vcnEngineInit ||
        !callbacks || !field<const void *>(callbacks, 8) || !field<mach_vm_address_t>(callbacks, 0x40) ||
        !queueManager)
        return "binding";
    if (field<UInt32>(queueManager, 0))
        return "active_queue_count";
    for (size_t index = 0; index < 7; ++index) {
        const auto *queue = field<const void *>(queueManager, 0x20 + index * sizeof(void *));
        if (queue && (field<const void *>(queue, 8) != engine || field<UInt32>(queue, 0x10) != index + 1 ||
            (field<UInt32>(queue, 0) & 1)))
            return "queue_owner_or_active";
    }
    // Apple uses UVD_STATUS for an awake engine and waits for all VCN
    // power domains to reach the gated state when shutting it down.
    sample.power = readVcn(engine, 1, 4);
    if (sample.power == UINT32_MAX)
        return "power_register";
    if ((sample.power & 3u) == 1) {
        sample.fsm = readVcn(engine, 1, 1);
        return sample.fsm != UINT32_MAX && (sample.fsm & 0xfffffu) == 0xaaaaau &&
            readVcn(engine, 1, 4) == sample.power ? nullptr : "power_fsm";
    }
    sample.status = readVcn(engine, 1, 0x26f);
    return sample.status == 2 && readVcn(engine, 1, 4) == sample.power ? nullptr : "engine_status";
}

inline const char *jpegIdleBlocker(const Owners &owners, MediaIdleSample &sample) {
    const auto *jpeg = getJpeg(owners.ipi);
    const auto count = field<UInt32>(owners.tls, 0x10);
    bool registered = false;
    for (UInt32 index = 0; index < count; ++index)
        registered |= field<UInt32>(owners.tls, 0x14 + index * sizeof(UInt32)) == Jpeg;
    if (!jpeg)
        return registered ? "topology" : nullptr;
    if (!registered || field<const void *>(jpeg, 0) != owners.ipi)
        return "topology";

    const auto *engine = field<const void *>(jpeg, 0x28);
    const auto *metadata = engine ? field<const void *>(engine, 0x10) : nullptr;
    const auto *callbacks = engine ? field<const void *>(engine, 0) : nullptr;
    const auto *queues = engine ? field<const void *>(engine, 0x18) : nullptr;
    if (!metadata || !callbacks || !field<const void *>(callbacks, 8) ||
        !field<mach_vm_address_t>(callbacks, 0x40) || !queues)
        return "binding";
    const auto version = field<UInt32>(metadata, 0x278);
    if (version != 0x20000 && version != 0x20002)
        return "version";
    if (field<UInt32>(queues, 0))
        return "active_queue_count";
    for (UInt32 index = 0; index < 2; ++index) {
        const auto *queue = field<const void *>(queues, 0x10 + index * sizeof(void *));
        if (queue && (field<const void *>(queue, 8) != engine || field<UInt32>(queue, 0x10) != (index ? 8u : 2u) ||
            (field<UInt32>(queue, 0) & 1)))
            return "queue_owner_or_active";
    }
    sample.power = readJpeg(engine, 1, 0xa);
    if (sample.power == UINT32_MAX)
        return "power_register";
    if (sample.power & 1u) {
        sample.fsm = readJpeg(engine, 1, 1);
        return sample.fsm != UINT32_MAX && (sample.fsm & 0xc00000u) == 0x800000u &&
            readJpeg(engine, 1, 0xa) == sample.power ? nullptr : "power_fsm";
    }
    for (UInt32 index = 0; index < 2; ++index) {
        const auto ring = 0x100 + index * 0x20;
        const auto write = readJpeg(engine, 0, ring);
        const auto read = readJpeg(engine, 0, ring + 0xa);
        const auto status = readJpeg(engine, 0, ring + 9);
        if (read == UINT32_MAX || write != read || status == UINT32_MAX || !(status & 1))
            return index ? "encode_ring" : "decode_ring";
    }
    return readJpeg(engine, 1, 0xa) == sample.power ? nullptr : "power_changed";
}

inline bool mediaQuiescent(const Owners &owners) {
    MediaIdleSample vcn, jpeg;
    return !vcnIdleBlocker(owners, vcn) && !jpegIdleBlocker(owners, jpeg);
}

inline const char *sdmaQuiescenceBlocker(const Owners &owners, UInt64 *binding = nullptr) {
    const auto *sdma = getSdma(owners.ipi);
    if (!sdma || field<const void *>(sdma, 0) != owners.ipi ||
        field<UInt32>(sdma, 0x2c) != 1 || field<UInt32>(sdma, 0x30) > 1 || field<UInt32>(sdma, 0x34) != 0)
        return "sdma_topology";

    constexpr UInt32 RenoirSdmaBase = 0x1260;
    constexpr UInt32 RenoirNativeSdmaAccess = 0x23;
    const auto *dmaQueue = field<const void *>(sdma, 0x40);
    const auto *pagingQueue = field<UInt32>(sdma, 0x30) ? field<const void *>(sdma, 0x48) : nullptr;
    const auto *dma = dmaQueue ? field<const void *>(dmaQueue, 8) : nullptr;
    const auto *paging = pagingQueue ? field<const void *>(pagingQueue, 8) : nullptr;
    if (!dma || (field<UInt32>(sdma, 0x30) && !paging))
        return "sdma_queue_owner";

    const auto access = [&](const void *queue, bool pagingRing) {
        const auto *callbacks = field<const void *>(queue, 8);
        const bool context = callbacks && field<const void *>(callbacks, 8);
        const bool reader = callbacks && field<mach_vm_address_t>(callbacks, 0x40);
        const auto base = field<UInt32>(queue, 0x44);
        const auto mode = field<UInt32>(queue, 0x18);
        if (context && reader && base == RenoirSdmaBase && (mode < 3 || mode == RenoirNativeSdmaAccess))
            return true;
        if (binding)
            *binding = (static_cast<UInt64>(base) << 32) |
                (static_cast<UInt64>(mode) << 4) | (pagingRing ? 4u : 0u) |
                (reader ? 2u : 0u) | (context ? 1u : 0u);
        return false;
    };
    if (!access(dma, false) || (paging && !access(paging, true)))
        return "sdma_register_binding";

    const auto read = [](const void *queue, UInt32 reg) {
        return readSdma(queue, reg, 0, field<UInt32>(queue, 0x18));
    };
    const auto ringIdle = [&](const void *queue, UInt32 rptr, UInt32 contextStatus, UInt32 ringStatus, bool pagingRing) -> const char * {
        const auto context = read(queue, contextStatus);
        const auto status = read(queue, ringStatus);
        if (context == UINT32_MAX || status == UINT32_MAX)
            return pagingRing ? "sdma_paging_register_read" : "sdma_dma_register_read";
        if (!(context & 4u))
            return pagingRing ? "sdma_paging_context" : "sdma_dma_context";
        if (status & 0x100u)
            return pagingRing ? "sdma_paging_ring_status" : "sdma_dma_ring_status";
        for (UInt32 word = 0; word < 2; ++word) {
            const auto rp = read(queue, rptr + word);
            if (rp == UINT32_MAX || rp != read(queue, rptr + word + 2))
                return pagingRing ? "sdma_paging_ring_pointers" : "sdma_dma_ring_pointers";
        }
        return nullptr;
    };
    if (const auto *blocker = ringIdle(dma, 0x83, 0x91, 0xa8, false))
        return blocker;
    if (paging) {
        if (const auto *blocker = ringIdle(paging, 0xe3, 0xf1, 0x108, true))
            return blocker;
    } else {
        const auto pagingControl = read(dma, 0xe0);
        if (pagingControl == UINT32_MAX || (pagingControl & 1u))
            return "sdma_paging_control";
    }

    constexpr UInt32 EngineIdle = 1u;
    constexpr UInt32 InsideIndirectBuffer = 1u << 9;
    constexpr UInt32 MemoryWriteIdle = 1u << 13;
    constexpr UInt32 MemoryReadIdle = 1u << 19;
    constexpr UInt32 required = EngineIdle | MemoryWriteIdle | MemoryReadIdle;
    const auto status = read(dma, 0x25);
    if (status == UINT32_MAX)
        return "sdma_engine_register_read";
    return (status & (required | InsideIndirectBuffer)) == required ? nullptr : "sdma_engine_status";
}

inline bool sdmaQuiescent(const Owners &owners) {
    return sdmaQuiescenceBlocker(owners) == nullptr;
}

inline bool allEnginesQuiescent(const Invocation &entry) {
    return !nativeEngineOwnerFailures(entry.hardware, entry.services) && pm4Quiescent(entry.native) &&
        sdmaQuiescent(entry.native) && mediaQuiescent(entry.native);
}

inline Invocation *invocationForCurrentThread() {
    const auto thread = __atomic_load_n(&activeThread, __ATOMIC_ACQUIRE);
    return thread && thread == current_thread() ? activeInvocation : nullptr;
}

inline void writeVm(void *vm, UInt32 hubs, UInt32 vmid, UInt32 reg, UInt32 value) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (caller == rootLowReturn || caller == rootHighReturn) {
        auto *entry = invocationForCurrentThread();
        if (entry && entry->restoringGart) {
            const bool low = caller == rootLowReturn;
            const unsigned bit = low ? 1 : 2;
            if (vm == entry->native.vmContext && hubs == BothHubs && vmid == SystemContext &&
                reg == (low ? VmPageTableBaseLow : VmPageTableBaseHigh) && value != UINT32_MAX &&
                !(entry->capturedRoot & bit)) {
                (low ? entry->rootLow : entry->rootHigh) = value;
                entry->capturedRoot |= bit;
            } else {
                entry->invalidRoot = true;
            }
        }
    }
    Invocation *invalidate = nullptr;
    if (caller == invalidateWriteReturn) {
        auto *entry = invocationForCurrentThread();
        if (entry && hubs == entry->invalidatingHub && vm == entry->native.vmContext &&
            vmid == InvalidateEngine && reg == InvalidateRequest && (value & AllVmidMask) == SystemVmidMask) {
            // The native helper builds an all-address VMID-0 request.
            // Retire stale client translations before their IDs can be
            // assigned again after this adapter reset.
            value = (value & ~AllVmidMask) | AllVmidMask;
            invalidate = entry;
        }
    }
    originalWriteVm(vm, hubs, vmid, reg, value);
    if (invalidate)
        invalidate->invalidateValue = value;
}

inline UInt32 observeVmRead(const void *vm, UInt32 hub, UInt32 index, UInt32 reg) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const UInt32 value = readVm(vm, hub, index, reg);
    if (caller == invalidateOrderReturn) {
        auto *entry = invocationForCurrentThread();
        if (entry && hub == entry->invalidatingHub && vm == entry->native.vmContext &&
            index == InvalidateEngine && reg == InvalidateRequest)
            entry->invalidateOrdered = entry->invalidateValue && value == entry->invalidateValue;
    }
    return value;
}

inline bool verifyRestoredGart(const Invocation &entry) {
    if (entry.invalidRoot || entry.capturedRoot != 3 || !(entry.rootLow & 1) || !verifyResetOwners(entry))
        return false;

    const auto *vm = entry.native.vmContext;
    for (UInt32 hub = GfxHub; hub <= MmHub; ++hub) {
        if (readVm(vm, hub, SystemContext, VmPageTableBaseLow) != entry.rootLow ||
            readVm(vm, hub, SystemContext, VmPageTableBaseHigh) != entry.rootHigh)
            return false;
        const auto system = readVm(vm, hub, SystemContext, VmContextControl);
        if (system == UINT32_MAX || (system & 0x1ff) != 0x81)
            return false;
    }
    return true;
}

inline bool readClientTranslations(const void *vm, ClientTranslations &saved) {
    for (UInt32 hub = GfxHub; hub <= MmHub; ++hub) {
        const auto system = readVm(vm, hub, SystemContext, VmContextControl);
        if (system == UINT32_MAX || !(system & 1))
            return false;
        for (UInt32 vmid = 1; vmid < VmContextCount; ++vmid) {
            auto &registers = saved.registers[hub - GfxHub][vmid - 1];
            const auto control = readVm(vm, hub, vmid, VmContextControl);
            if (control == UINT32_MAX)
                return false;
            registers[VmContextControl] = control;
            if (!(control & 1))
                continue;
            for (UInt32 reg = 1; reg < ClientTranslations::RegisterCount; ++reg)
                registers[reg] = readVm(vm, hub, vmid, reg);
            if (readVm(vm, hub, vmid, VmContextControl) != control ||
                registers[VmPageTableBaseLow] == UINT32_MAX || registers[VmPageTableBaseHigh] == UINT32_MAX)
                return false;
        }
    }
    return true;
}

inline bool verifyClientTranslations(const void *vm, const ClientTranslations *saved) {
    for (UInt32 hub = GfxHub; hub <= MmHub; ++hub) {
        for (UInt32 vmid = 1; vmid < VmContextCount; ++vmid) {
            const auto control = readVm(vm, hub, vmid, VmContextControl);
            const auto *registers = saved ? saved->registers[hub - GfxHub][vmid - 1] : nullptr;
            if (control == UINT32_MAX || (control & 1) != (registers ? registers[VmContextControl] & 1 : 0))
                return false;
            if (!(control & 1))
                continue;
            if (control != registers[VmContextControl])
                return false;
            for (UInt32 reg = 1; reg < ClientTranslations::RegisterCount; ++reg) {
                if (readVm(vm, hub, vmid, reg) != registers[reg])
                    return false;
            }
        }
    }
    return true;
}

inline bool verifyRestoredTranslations(const Invocation &entry) {
    return verifyRestoredGart(entry) && verifyClientTranslations(entry.native.vmContext, &entry.clients);
}

inline bool invalidateRestoredGart(Invocation &entry) {
    if (!verifyResetOwners(entry))
        return false;
    const auto *vm = entry.native.vmContext;
    // Apple's Renoir handler skips GFXHUB when this access-inhibit bit is set.
    if (field<UInt8>(vm, 0xd) & 0x40)
        return false;
    const UInt32 gfxFlush = 1 + ((field<UInt32>(vm, 0xc) >> 15) & 1);
    const auto inGeneration = [&entry] {
        return RenoirVm::hardwareResetEpoch.activeGeneration() == entry.resetGeneration;
    };
    UInt64 deadline = 0;
    for (UInt32 hub = GfxHub; hub <= MmHub; ++hub) {
        if (!inGeneration() || readVm(vm, hub, InvalidateEngine, InvalidateRequest) == UINT32_MAX)
            return false;
        entry.invalidatingHub = hub;
        entry.invalidateValue = 0;
        entry.invalidateOrdered = false;
        UInt32 ack = invalidateHub(vm, hub, hub == GfxHub ? gfxFlush : 0);
        entry.invalidatingHub = 0;
        if (!entry.invalidateOrdered)
            return false;
        while (ack != UINT32_MAX && (ack & AllVmidMask) != AllVmidMask) {
            if (!deadline)
                deadline = entry.gartDeadline(entry.owner);
            if (!inGeneration() || !deadline || mach_absolute_time() >= deadline)
                return false;
            __builtin_ia32_pause();
            ack = readVm(vm, hub, InvalidateEngine, InvalidateAck);
        }
        // The native helper programs an all-address range before writing the
        // request. Keep the ACK tied to that request and range on this hub.
        if (ack == UINT32_MAX || readVm(vm, hub, InvalidateEngine, InvalidateRangeHigh) != 0x1f ||
            readVm(vm, hub, InvalidateEngine, InvalidateRangeLow) != UINT32_MAX ||
            readVm(vm, hub, InvalidateEngine, InvalidateRequest) != entry.invalidateValue || !inGeneration())
            return false;
    }
    return true;
}

inline UInt32 resetGc(const void *gc) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    auto *entry = invocationForCurrentThread();
    if (!entry || caller != gcResetReturn)
        return originalGcReset(gc);

    if (!entry->nativePreReset || entry->firmwareDispatched || gc != entry->native.gcContext ||
        RenoirVm::hardwareResetEpoch.generation() != entry->resetGeneration ||
        !verifyResetOwners(*entry) || getResetMode(entry->ttl) != AppleMode2)
        return AppleGcResetFailure;
    if (!entry->mailbox.acquire(entry->owner, entry->native.smu)) {
        entry->result = Result::MailboxUnavailable;
        return AppleGcResetFailure;
    }
    if (RenoirVm::hardwareResetEpoch.generation() != entry->resetGeneration ||
        !verifyResetOwners(*entry) || getResetMode(entry->ttl) != AppleMode2) {
        entry->mailbox.release(entry->owner, entry->native.smu);
        return AppleGcResetFailure;
    }
    entry->firmwareDispatched = true;
    const auto status = smuReset(entry->native.smu);
    entry->mailbox.release(entry->owner, entry->native.smu);
    if (status != 0)
        return AppleGcResetFailure;
    entry->firmwareAccepted = true;
    entry->result = Result::PostResetRejected;
    return 0;
}

inline bool executeEvent(const void *tls, const TtlEvent *event) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    auto *entry = invocationForCurrentThread();
    if (!entry || (caller != preResetReturn && caller != postResetReturn))
        return originalEventSequence(tls, event);

    if (tls != entry->native.tls || !event ||
        RenoirVm::hardwareResetEpoch.generation() != entry->resetGeneration || !verifyResetOwners(*entry))
        return false;
    const auto mode = getResetMode(entry->ttl);
    if (caller == preResetReturn)
        __atomic_store_n(&selectedResetMode, mode, __ATOMIC_RELEASE);
    if (mode != AppleMode2)
        return false;
    if (caller == preResetReturn) {
        if (event->id != PreReset || entry->preResetEntered)
            return false;
        entry->preResetEntered = true;
        if (!originalEventSequence(tls, event))
            return false;
        entry->nativePreReset = true;
        entry->result = Result::DispatchRejected;
        return true;
    }

    if (event->id != PostReset || !entry->firmwareAccepted || entry->postEvent || entry->reconciled)
        return false;
    entry->postIpCount = field<UInt32>(tls, 0x10);
    entry->postEvent = event;
    const bool completed = originalEventSequence(tls, event);
    entry->postEvent = nullptr;
    return completed && entry->reconciled && entry->postIpIndex == entry->postIpCount;
}

inline bool executeIpiEntry(const void *ipi, UInt32 id, UInt32 sequence, const TtlEvent *event) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    auto *entry = invocationForCurrentThread();
    if (!entry || (ipi != entry->native.ipi && (!entry->postEvent || event != entry->postEvent)))
        return originalIpiEntry(ipi, id, sequence, event);
    if (sequence != PostResetSequence && (!event || event->id != PostReset) &&
        (!entry->postEvent || event != entry->postEvent))
        return originalIpiEntry(ipi, id, sequence, event);

    if (!entry->postEvent || caller != ipiEntryReturn || ipi != entry->native.ipi ||
        RenoirVm::hardwareResetEpoch.generation() != entry->resetGeneration ||
        sequence != PostResetSequence || event != entry->postEvent ||
        event->id != PostReset || entry->postIpIndex >= entry->postIpCount ||
        id != field<UInt32>(entry->native.tls, 0x14 + sizeof(UInt32) * entry->postIpIndex))
        return false;
    if (id == GraphicsVirtualMemory) {
        if (entry->reconciled || !verifyResetOwners(*entry) ||
            getResetMode(entry->ttl) != AppleMode2)
            return false;
        entry->result = Result::ReadinessRejected;
        if (!entry->ready(entry->owner) || !allEnginesQuiescent(*entry))
            return false;
        // Native GVM restores saved GART partitions after its VMID-0 flush.
        // Check all retained translations after that restore has returned.
        entry->result = Result::ReconciliationRejected;
        entry->restoringGart = true;
        const bool restored = originalIpiEntry(ipi, id, sequence, event);
        entry->restoringGart = false;
        if (!restored || !verifyRestoredGart(*entry) || !verifyClientTranslations(entry->native.vmContext, nullptr) ||
            !entry->reconcile(entry->owner, entry->native.gvm, entry->clients) ||
            !verifyRestoredGart(*entry) || RenoirVm::hardwareResetEpoch.activeGeneration() != entry->resetGeneration)
            return false;
        entry->result = Result::GartInvalidateRejected;
        if (!invalidateRestoredGart(*entry) || RenoirVm::hardwareResetEpoch.generation() != entry->resetGeneration)
            return false;
        entry->result = Result::ReconciliationRejected;
        if (!verifyRestoredTranslations(*entry))
            return false;
        entry->reconciled = true;
        entry->result = Result::RestartRejected;
        ++entry->postIpIndex;
        return true;
    }
    if (!entry->reconciled && id != BootGraphicsManager && id != SystemManagement)
        return false;
    if (!originalIpiEntry(ipi, id, sequence, event))
        return false;
    ++entry->postIpIndex;
    return true;
}

} // namespace Detail

inline bool bindNootedRedImage(mach_vm_address_t base, size_t size) {
    using namespace Detail;
    static constexpr UInt8 releaseUuid[] = {
        0x8b, 0xc4, 0x52, 0x74, 0x45, 0xbc, 0x34, 0x01, 0xb2, 0x46, 0x8e, 0x1c, 0xfa, 0x57, 0x93, 0xc6
    };
    if (!base || size < NootedRedMailboxOffset + sizeof(mach_vm_address_t) || base > UINTPTR_MAX - size)
        return false;
    const auto *image = reinterpret_cast<const void *>(base);
    const auto header = field<mach_header_64>(image, 0);
    if (header.magic != MH_MAGIC_64 || header.sizeofcmds > size - sizeof(header))
        return false;
    const size_t limit = sizeof(header) + header.sizeofcmds;
    size_t offset = sizeof(header);
    for (UInt32 index = 0; index < header.ncmds; ++index) {
        if (limit - offset < sizeof(load_command))
            return false;
        const auto command = field<load_command>(image, offset);
        if (command.cmdsize < sizeof(command) || command.cmdsize > limit - offset)
            return false;
        if (command.cmd == LC_UUID && command.cmdsize == sizeof(uuid_command)) {
            const auto uuid = field<uuid_command>(image, offset);
            const auto callback = base + NootedRedResetOffset;
            if (memcmp(uuid.uuid, releaseUuid, sizeof(releaseUuid)) != 0 ||
                !matches(base, size, callback, RenoirResetCallback))
                return false;
            __atomic_store_n(&verifiedResetCallback, callback, __ATOMIC_RELEASE);
            return true;
        }
        offset += command.cmdsize;
    }
    return false;
}

inline bool isBoundNootedRedCallback(mach_vm_address_t callback) {
    return callback && callback == __atomic_load_n(&Detail::verifiedResetCallback, __ATOMIC_ACQUIRE);
}

inline bool install(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size,
                    const AppleBindings &bindings) {
    using namespace Detail;
    if (!bindings.mode2ArgumentVerified || !bindings.getDevice || !bindings.getIpi ||
        !bindings.getSmu || !bindings.smuDispatcher)
        return false;

    const auto solve = [&](const char *symbol) {
        patcher.clearError();
        return patcher.solveSymbol(id, symbol, base, size, true);
    };
    const auto adapter = solve("_TtlRtsResetAdapter");
    const auto event = solve("_TlsExecuteEventSeq");
    const auto ipWalk = solve("_TlsExecuteIpEntrySeq");
    const auto ipEntry = solve("_IpiExecuteSwipEntryPoint");
    const auto gcReset = solve("_gc_soft_reset");
    const auto gcHardwareInit = solve("_gc_hw_init");
    const auto ipiGcReset = solve("_ipiGcSoftReset");
    const auto ipiGcHardwareInit = solve("_ipi_gc_hw_init");
    const auto gvmEvent = solve("_ipi_gvm_notify_event");
    const auto gvmNotify = solve("_gvm_event_notification");
    const auto vmNotify = solve("_vm_event_notification");
    const auto renoirVmNotify = solve("_vm_9_3_0_event_notification");
    const auto initializeRoots = solve("_vm_9_0_initialize_page_table_registers");
    const auto vmRead = solve("_vm_9_x_read_register");
    const auto vmWrite = solve("_vm_9_x_write_register");
    const auto vmRegisterOffset = solve("_vm_9_x_get_register_offset");
    const auto invalidateAll = solve("_vm_9_0_invalidate_all_tlbs_and_caches");
    const auto invalidatePerHub = solve("_vm_9_0_invalidate_all_tlbs_and_caches_per_ip");
    const auto enableSystem = solve("_vm_9_0_enable_system_domain_per_ip");
    const auto tls = solve("_ttlGetTls");
    const auto extServices = solve("_ttlGetExtSvcs");
    const auto gc = solve("_IpiGetGcContext");
    const auto gvm = solve("_IpiGetGvmContext");
    const auto gcRead = solve("_gc_cgs_read_register");
    const auto gcDmaIdle = solve("_gc_is_cp_dma_idle_9_0");
    const auto vcn = solve("_IpiGetVcnContext");
    const auto vcnEvent = solve("_ipi_vcn_notify_event");
    const auto vcnIdle = solve("_vcn_is_engine_2_0_idle");
    const auto vcnRead = solve("_internal_cgs_read_register");
    const auto vcnGate = solve("_engine_2_0_enable_power_gating");
    const auto vcnInit = solve("_engine_init_pfn_ptr");
    const auto vcnStop = solve("_vcn_stop_queue");
    const auto vcnValidateQueue = solve("_validate_queue_handle");
    const auto jpeg = solve("_IpiGetJpegContext");
    const auto jpegStop = solve("_ipiJpegStopQueue");
    const auto jpegQuery = solve("_jpeg_query_queue_status");
    const auto jpegRead = solve("_jpeg_internal_cgs_read_register");
    const auto jpegGate = solve("_jpeg_engine_2_0_enable_power_gating");
    const auto jpegEngineStop = solve("_jpeg_stop_queue");
    const auto jpegVersion = solve("_jpeg_get_ip_version");
    const auto jpegDecode = solve("_queue_jpeg_decode_2_0_query_status");
    const auto jpegEncode = solve("_queue_jpeg_encode_2_0_query_status");
    const auto sdma = solve("_IpiGetSdmaContext");
    const auto sdmaRead = solve("_sdma_cgs_read_register");
    const auto sdmaEvent = solve("_ipi_sdma_notify_event");
    const auto smu = solve("_ipiSmuPerformFullAsicReset");
    const auto mailbox = solve("_smu_9_0_send_message_with_parameter");
    const auto mode = solve("_ttlDevGetAsicResetMode");
    const auto setMode = solve("_ttlDevSetAsicResetMode");
    const auto vf = solve("_ttlDevIsSriovVf");
    const auto pf = solve("_ttlDevIsSriovPf");
    const auto gmm = solve("__ZN14AmdTtlServices16gmmCbEventNotifyEPv14_TtlGmmEventId");
    const auto notifyGmm = solve("_IpiNotifyGMM");
    const auto servicesVtable = solve("__ZTV14AmdTtlServices");

    // Signatures from the 24H241 system collection. The call-site signatures
    // include the rel32 operands to pin the complete native call chain.
    static constexpr UInt8 preResetCall[] = {0x4c, 0x8d, 0x75, 0xd0, 0x49, 0xc7, 0x06, 0x0a, 0, 0, 0,
        0x48, 0x89, 0xdf, 0xe8, 0xe9, 0xe3, 0xff, 0xff, 0x48, 0x89, 0xc7, 0x4c, 0x89, 0xf6,
        0xe8, 0x79, 0x58, 0, 0, 0x41, 0xbe, 0x04, 0, 0, 0, 0x84, 0xc0, 0x74, 0x5c};
    static constexpr UInt8 selectMode[] = {0x41, 0x83, 0xce, 0x02, 0x48, 0x89, 0xdf, 0x44, 0x89, 0xf6,
        0xe8, 0xe4, 0x67, 0x01, 0};
    static constexpr UInt8 storeMode[] = {0x89, 0x98, 0xe4, 0, 0, 0};
    static constexpr UInt8 postResetCall[] = {0x4c, 0x8d, 0x7d, 0xd0, 0x41, 0xc7, 0x07, 0x0b, 0, 0, 0,
        0x48, 0x89, 0xdf, 0xe8, 0x99, 0xe3, 0xff, 0xff, 0x48, 0x89, 0xc7, 0x4c, 0x89, 0xfe,
        0xe8, 0x29, 0x58, 0, 0, 0x84, 0xc0, 0x74};
    static constexpr UInt8 ravenResetCall[] = {0xe8, 0xf4, 0xc0, 0, 0, 0x48, 0x89, 0xc7,
        0xe8, 0xb3, 0xcf, 0, 0, 0x85, 0xc0, 0x41, 0x0f, 0x94, 0xc7};
    static constexpr UInt8 ipiGcCall[] = {0x48, 0x85, 0xff, 0x74, 0x1d, 0x55, 0x48, 0x89, 0xe5,
        0x48, 0x89, 0xf8, 0x48, 0x8b, 0x7f, 0x28, 0xff, 0x90, 0xc8, 0, 0, 0};
    static constexpr UInt8 gcResetEntry[] = {0x55, 0x48, 0x89, 0xe5, 0xb8, 3, 0, 0, 0, 0x48, 0x85, 0xff};
    static constexpr UInt8 gcResetAssignment[] = {0x48, 0x8d, 0x05, 0x0f, 0x08, 0, 0, 0x49, 0x89, 0x46, 0x60};
    static constexpr UInt8 ipiGcCallbacksCopy[] = {0x48, 0x8d, 0x7b, 0x70, 0x4c, 0x8d, 0xb5, 0x18, 0xff, 0xff,
        0xff, 0xba, 0x60, 0, 0, 0, 0x4c, 0x89, 0xf6, 0xe8, 0x7b, 0xf3, 0x9a, 0xfb};
    static constexpr UInt8 smuOwnerToMode[] = {0x49, 0x8b, 0x06, 0x48, 0x8b, 0x38, 0xe8, 0x6e, 0x49, 0, 0};
    static constexpr UInt8 executeEventEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53,
        0x49, 0x89, 0xf6, 0x48, 0x89, 0xfb, 0x8b, 0x06};
    static constexpr UInt8 eventToIpWalk[] = {0x48, 0x98, 0x48, 0x8d, 0x0d, 0x73, 0x89, 0x4e, 0,
        0x8b, 0x34, 0x81, 0x48, 0x89, 0xdf, 0x4c, 0x89, 0xf2, 0xe8, 0x04, 0xfb, 0xff, 0xff};
    static constexpr UInt8 resetSequences[] = {6, 0, 0, 0, 7, 0, 0, 0};
    static constexpr UInt8 ipWalkCheck[] = {0x41, 0xf6, 0xc4, 1, 0x0f, 0x84, 0xa2, 1};
    static constexpr UInt8 ipEntryCall[] = {0x49, 0x8b, 0x7e, 8, 0x43, 0x8b, 0x74, 0xae, 0x14,
        0x44, 0x89, 0xfa, 0x48, 0x89, 0xd9, 0xe8, 0x1f, 0x1a, 0, 0, 0x41, 0x89, 0xc4, 0x84, 0xc0, 0x74, 0x18};
    static constexpr UInt8 ipEntryEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x54, 0x53, 0x45, 0x31, 0xff, 0xff, 0xce, 0x83, 0xfe, 0x0f};
    static constexpr UInt8 gvmEntry[] = {0x48, 0x89, 0xdf, 0xe8, 0xd0, 0x3a, 0, 0, 0x48, 0x89,
        0xc7, 0x4c, 0x89, 0xf6, 0x5b, 0x41, 0x5c, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xe9, 0xd6, 0x3d, 0, 0};
    static constexpr UInt8 gvmEntryTable[] = {0x57, 0xf8, 0xff, 0xff};
    static constexpr UInt8 gvmPost[] = {0x48, 0x8b, 0x7b, 0x28, 0xbe, 9, 0, 0, 0, 0xff, 0x53, 0x30,
        0x41, 0x89, 0xc6, 0x85, 0xc0, 0x75, 0xde, 0x4c, 0x89, 0xff, 0xbe, 1, 0, 0, 0, 0x41, 0xff, 0xd4};
    static constexpr UInt8 vmNotifyDispatch[] = {0x48, 0x8b, 0xbf, 0x88, 0x0e, 0, 0, 0x48, 0x85, 0xff, 0x74, 0x0f,
        0x48, 0x8b, 0x87, 0x18, 0x05, 0, 0, 0x48, 0x85, 0xc0, 0x74, 3, 0x5d, 0xff, 0xe0};
    static constexpr UInt8 renoirVmRestore[] = {0x48, 0x89, 0xdf, 0xe8, 0x50, 0x4f, 0xff, 0xff,
        0x48, 0x89, 0xdf, 0xe8, 0xcb, 0x52, 0xff, 0xff, 0x48, 0x89, 0xdf, 0xe8, 0x56, 0x43, 0xff, 0xff};
    static constexpr UInt8 writeRootLow[] = {0x48, 0x89, 0xdf, 0xbe, 3, 0, 0, 0, 0x31, 0xd2,
        0xb9, 1, 0, 0, 0, 0xe8, 0xc1, 0xdb, 0xff, 0xff};
    static constexpr UInt8 writeRootHigh[] = {0x48, 0x89, 0xdf, 0xbe, 3, 0, 0, 0, 0x31, 0xd2,
        0xb9, 2, 0, 0, 0, 0x45, 0x89, 0xf8, 0xe8, 0xa6, 0xdb, 0xff, 0xff};
    static constexpr UInt8 vmReadEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xfb,
        0x45, 0x31, 0xf6, 0x83, 0xfe, 1, 0x41, 0x0f, 0x95, 0xc6, 0x41, 0xc1, 0xe6, 4, 0x41, 0x83, 0xce, 0x0b,
        0xe8, 0x20, 0xfd, 0xff, 0xff, 0x48, 0x8b, 0x3b, 0x89, 0xc6, 0x44, 0x89, 0xf2, 0x5b, 0x41, 0x5e, 0x5d};
    static constexpr UInt8 vmWriteEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
        0x41, 0x54, 0x53, 0x50, 0x44, 0x89, 0xc3, 0x41, 0x89, 0xcf, 0x41, 0x89, 0xd4, 0x41, 0x89, 0xf5, 0x49, 0x89, 0xfe};
    static constexpr UInt8 vmClientRegisters[] = {
        0x48, 0x8b, 0x87, 0x10, 0x05, 0, 0, 0x45, 0x31, 0xc0, 0x83, 0xfe, 0x02, 0x41, 0x0f, 0x94,
        0xc0, 0x83, 0xf9, 0x06, 0x77, 0x1d, 0x89, 0xd2, 0x89, 0xc9, 0x49, 0x69, 0xf0, 0x80, 0x03, 0,
        0, 0x48, 0x01, 0xf0, 0x48, 0x6b, 0xd2, 0x38, 0x48, 0x01, 0xc2, 0x8b, 0x1c, 0xca,
    };
    static constexpr UInt8 vmWriteOffsetCall[] = {0xe8, 0xd9, 0xfc, 0xff, 0xff};
    static constexpr UInt8 invalidateBothHubs[] = {0x31, 0xd2, 0x0f, 0xba, 0x67, 0x0c, 0x0f, 0x83, 0xd2, 1,
        0xbe, 1, 0, 0, 0, 0xe8, 0x0c, 0x0b, 0, 0, 0x48, 0x89, 0xdf, 0xbe, 2, 0, 0, 0, 0x31, 0xd2, 0x48,
        0x83, 0xc4, 8, 0x5b, 0x5d, 0xe9, 0xf7, 0x0a, 0, 0};
    static constexpr UInt8 invalidateGfxInhibit[] = {0x41, 0x89, 0xd7, 0x89, 0xf3, 0x49, 0x89, 0xfe, 0x83,
        0xfe, 1, 0x75, 0x0b, 0x41, 0xf6, 0x46, 0x0d, 0x40, 0x0f, 0x85, 0x94, 0, 0, 0};
    static constexpr UInt8 invalidateAndReadAck[] = {0x4c, 0x89, 0xf7, 0x89, 0xde, 0x31, 0xd2, 0xb9, 0x3e, 0, 0, 0,
        0xe8, 0xbc, 0xd1, 0xff, 0xff, 0x4c, 0x89, 0xf7, 0x89, 0xde, 0x31, 0xd2, 0xb9, 0x3e, 0, 0, 0,
        0xe8, 0x79, 0xd1, 0xff, 0xff, 0x4c, 0x89, 0xf7, 0x89, 0xde, 0x31, 0xd2, 0xb9, 0x3f, 0, 0, 0,
        0x48, 0x83, 0xc4, 8, 0x5b, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xe9, 0x5e, 0xd1, 0xff, 0xff};
    static constexpr UInt8 enableVmid0[] = {0x25, 0, 0xfe, 0xff, 0xff, 0x44, 0x8d, 0x80, 0x81, 0, 0, 0,
        0x4c, 0x89, 0xf7, 0x89, 0xde, 0x31, 0xd2, 0x31, 0xc9, 0xe8, 0x0f, 0xce, 0xff, 0xff};
    static constexpr UInt8 ttlGetter[] = {0x48, 0x85, 0xff, 0x74, 0x17, 0x55, 0x48, 0x89, 0xe5,
        0x48, 0x8b, 0x3f, 0x48, 0x85, 0xff, 0x5d, 0x74, 0x0a, 0xbe, 5, 0, 0, 0};
    static constexpr UInt8 extGetter[] = {0x48, 0x85, 0xff, 0x74, 0x17, 0x55, 0x48, 0x89, 0xe5,
        0x48, 0x8b, 0x3f, 0x48, 0x85, 0xff, 0x5d, 0x74, 0x0a, 0xbe, 1, 0, 0, 0};
    static constexpr UInt8 gcGetter[] = {0x55, 0x48, 0x89, 0xe5, 0xbe, 7, 0, 0, 0, 0x5d, 0xe9, 0x0b, 0xa2, 0xff, 0xff};
    static constexpr UInt8 gvmGetter[] = {0x55, 0x48, 0x89, 0xe5, 0xbe, 5, 0, 0, 0, 0x5d, 0xe9, 0xdd, 0xb8, 0xff, 0xff};
    static constexpr UInt8 modeGetter[] = {0x55, 0x48, 0x89, 0xe5, 0xe8, 0x57, 0x7c, 0xfe, 0xff,
        0x48, 0x85, 0xc0, 0x74, 8, 0x8b, 0x80, 0xe4, 0, 0, 0};
    static constexpr UInt8 sriovGate[] = {0xf6, 0x80, 0xa8, 0, 0, 0, 2, 0x74, 0x19};
    static constexpr UInt8 mailboxEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x54, 0x53, 0x89, 0xd3, 0x41, 0x89, 0xf6};
    static constexpr UInt8 gmmNoWork[] = {0x45, 0x31, 0xf6, 0x41, 0x83, 0xff, 8, 0x0f, 0x8c, 0x64, 1, 0, 0};
    static constexpr UInt8 gmmPostEvent[] = {7, 0, 0, 0};

    static constexpr UInt8 gcReadEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x4f, 0x08, 0x48, 0x8b, 0x41, 0x40, 0x48, 0x85, 0xc0, 0x74,
        0x07, 0x48, 0x8b, 0x79, 0x08, 0x5d, 0xff, 0xe0,
    };
    static constexpr UInt8 gcDmaIdleRead[] = {
        0x48, 0x81, 0xc7, 0xc0, 0x00, 0x00, 0x00, 0xbe, 0xa0, 0x01, 0x00, 0x00, 0x31, 0xd2, 0xe8, 0xb9, 0x03, 0x00,
        0x00, 0x48, 0x89, 0xdf, 0x89, 0xc6, 0xba, 0x0b, 0x00, 0x00, 0x00, 0xe8, 0x6a, 0x07, 0x00, 0x00, 0x85, 0xc0,
    };
    static constexpr UInt8 vcnGetter[] = {
        0x55, 0x48, 0x89, 0xe5, 0xbe, 0x09, 0x00, 0x00, 0x00, 0x5d, 0xe9, 0xc4, 0x34, 0xff, 0xff,
    };
    static constexpr UInt8 vcnInstance[] = {0x48, 0x8b, 0x43, 0x30, 0x4a, 0x8b, 0x7c, 0x38, 0x80};
    static constexpr UInt8 vcnIdleRead[] = {
        0x55, 0x48, 0x89, 0xe5, 0xbe, 0x01, 0x00, 0x00, 0x00, 0xba, 0x6f, 0x02, 0x00, 0x00, 0xe8, 0xa1, 0x84,
        0xff, 0xff, 0x83, 0xf8, 0x02, 0x0f, 0x94, 0xc0, 0x5d, 0xc3,
    };
    static constexpr UInt8 vcnRegisterOwner[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x07, 0x48, 0x8b, 0x4f, 0x10, 0x89, 0xf6, 0x03, 0x54, 0xb1, 0x34,
        0x48, 0x8b, 0x78, 0x08, 0x48, 0x8b, 0x40, 0x40, 0x89, 0xd6, 0xba, 0x0c, 0x00, 0x00, 0x00, 0x5d, 0xff, 0xe0,
    };
    static constexpr UInt8 VcnPowerRead[] = {
        0xbe, 1, 0, 0, 0, 0xba, 4, 0, 0, 0, 0xe8, 0x62, 0x7b, 0xff, 0xff, 0x83, 0xe0, 0xfc, 0x8d, 0x48, 1,
    };
    static constexpr UInt8 VcnGatedFsm[] = {
        0x48, 0x89, 0xdf, 0xbe, 1, 0, 0, 0, 0xba, 1, 0, 0, 0, 0xb9, 0xaa, 0xaa, 0x0a, 0,
        0x41, 0xb8, 0xff, 0xff, 0x0f, 0, 0xe8, 0x22, 0x7d, 0xff, 0xff,
    };
    static constexpr UInt8 vcnRenoirEngine[] = {
        0x3d, 0x00, 0x00, 0x02, 0x00, 0x74, 0x0b, 0x3d, 0x02, 0x00, 0x02, 0x00, 0x0f, 0x85, 0xd0, 0x02, 0x00, 0x00,
        0x48, 0x8b, 0x43, 0x10, 0x48, 0x8d, 0x0d, 0x38, 0x71, 0x00, 0x00, 0x48, 0x89, 0x88, 0xf0, 0x03, 0x00, 0x00,
    };
    static constexpr UInt8 VcnQueueCount[] = {0x89, 0x03, 0x48, 0x8b, 0x43, 8, 0x48, 0x8b, 0x40, 0x18, 0xff, 8};
    static constexpr UInt8 VcnQueueSlots[] = {0x8b, 0x4e, 0x10, 0xff, 0xc9, 0x83, 0xf9, 6, 0x77, 0x0f, 0x89, 0xc9,
                                               0x48, 0x8b, 0x57, 0x18, 0x48, 0x39, 0x74, 0xca, 0x20};
    static constexpr UInt8 JpegGetter[] = {0x55, 0x48, 0x89, 0xe5, 0xbe, 0xf, 0, 0, 0, 0x5d, 0xe9, 0x96, 0x1c, 0xff, 0xff};
    static constexpr UInt8 JpegOwner[] = {0x48, 0x8b, 0x7f, 0x28, 0x48, 0x8b, 0x76, 8, 0xff, 0x50, 0x50};
    static constexpr UInt8 JpegQueues[] = {0x48, 0x8b, 0x7f, 0x18, 0x89, 0xf6, 0x48, 0x39, 0x4c, 0xf7, 0x10};
    static constexpr UInt8 JpegVersion[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x47, 0x10, 0x8b, 0x80, 0x78, 2, 0, 0, 0x5d, 0xc3};
    static constexpr UInt8 JpegReadEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 7, 0x48, 0x8b, 0x4f, 0x10, 0x89, 0xf6, 0x03, 0x54, 0xb1, 0x44,
        0x48, 0x8b, 0x78, 8, 0x48, 0x8b, 0x40, 0x40, 0x89, 0xd6, 0xba, 0x0c, 0, 0, 0, 0x5d, 0xff, 0xe0,
    };
    static constexpr UInt8 JpegPowerRead[] = {
        0xbe, 1, 0, 0, 0, 0xba, 0x0a, 0, 0, 0, 0xe8, 0x81, 0xee, 0xff, 0xff, 0x83, 0xc8, 1,
    };
    static constexpr UInt8 JpegGatedFsm[] = {
        0x48, 0x89, 0xdf, 0xbe, 1, 0, 0, 0, 0xba, 1, 0, 0, 0, 0xb9, 0, 0, 0x80, 0,
        0x41, 0xb8, 0, 0, 0xc0, 0, 0xe8, 0x44, 0xf0, 0xff, 0xff,
    };
    static constexpr UInt8 JpegActiveQueueCount[] = {
        0x48, 0x8b, 0x47, 0x18, 0xff, 0x08, 0x48, 0x8b, 0x4f, 0x10, 0x31, 0xc0, 0x83, 0x39, 0, 0x74, 0xc3,
        0x48, 0x8b, 0x4f, 0x18, 0x83, 0x39, 0, 0x75, 0xba,
    };
    static constexpr UInt8 JpegDecodeStatus[] = {
        0x49, 0x8b, 0x7e, 8, 0x45, 0x31, 0xed, 0x31, 0xf6, 0xba, 0x0a, 1, 0, 0, 0xe8, 0x98, 0xe4, 0xff, 0xff,
        0x41, 0x89, 0xc7, 0x49, 0x8b, 0x7e, 8, 0x31, 0xf6, 0xba, 0, 1, 0, 0, 0xe8, 0x85, 0xe4, 0xff, 0xff,
        0x41, 0x89, 0xc4, 0x49, 0x8b, 0x7e, 8, 0x31, 0xf6, 0xba, 9, 1, 0, 0, 0xe8, 0x72, 0xe4, 0xff, 0xff,
    };
    static constexpr UInt8 JpegEncodeStatus[] = {
        0x49, 0x8b, 0x7e, 8, 0x45, 0x31, 0xed, 0x31, 0xf6, 0xba, 0x2a, 1, 0, 0, 0xe8, 0x51, 0xd7, 0xff, 0xff,
        0x41, 0x89, 0xc7, 0x49, 0x8b, 0x7e, 8, 0x31, 0xf6, 0xba, 0x20, 1, 0, 0, 0xe8, 0x3e, 0xd7, 0xff, 0xff,
        0x41, 0x89, 0xc4, 0x49, 0x8b, 0x7e, 8, 0x31, 0xf6, 0xba, 0x29, 1, 0, 0, 0xe8, 0x2b, 0xd7, 0xff, 0xff,
    };
    if (!matches(base, size, gcRead, gcReadEntry) || !matches(base, size, gcDmaIdle + 9, gcDmaIdleRead) ||
        !matches(base, size, vcn, vcnGetter) || !matches(base, size, vcnEvent + 0xe6, vcnInstance) ||
        !matches(base, size, vcnIdle, vcnIdleRead) || !matches(base, size, vcnRead, vcnRegisterOwner) ||
        !matches(base, size, vcnGate + 0x12, VcnPowerRead) || !matches(base, size, vcnGate + 0x4d, VcnGatedFsm) ||
        !matches(base, size, vcnInit + 0x24, vcnRenoirEngine) ||
        !matches(base, size, vcnStop + 0x5f, VcnQueueCount) ||
        !matches(base, size, vcnValidateQueue + 0x13, VcnQueueSlots) ||
        !matches(base, size, jpeg, JpegGetter) || !matches(base, size, jpegStop + 0xc, JpegOwner) ||
        !matches(base, size, jpegQuery + 0x3a, JpegQueues) ||
        !matches(base, size, jpegRead, JpegReadEntry) || !matches(base, size, jpegVersion, JpegVersion) ||
        !matches(base, size, jpegGate + 0x13, JpegPowerRead) || !matches(base, size, jpegGate + 0x4d, JpegGatedFsm) ||
        !matches(base, size, jpegEngineStop + 0x7f, JpegActiveQueueCount) ||
        !matches(base, size, jpegDecode + 0x42, JpegDecodeStatus) ||
        !matches(base, size, jpegEncode + 0x42, JpegEncodeStatus))
        return false;

    static constexpr UInt8 sdmaGetter[] = {
        0x55, 0x48, 0x89, 0xe5, 0xbe, 0x02, 0x00, 0x00, 0x00, 0x5d, 0xe9, 0x19, 0x93, 0xff, 0xff,
    };
    static constexpr UInt8 sdmaReadEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x4c, 0x8b, 0x47, 0x08, 0x49, 0x8b, 0x40, 0x40, 0x48, 0x85, 0xc0, 0x74, 0x14,
        0x83, 0xf9, 0x03, 0x74, 0x06, 0x89, 0xd2, 0x03, 0x74, 0x97, 0x44, 0x49, 0x8b, 0x78, 0x08, 0x89, 0xca,
        0x5d, 0xff, 0xe0,
    };
    static constexpr UInt8 dmaArray[] = {0x48, 0x8b, 0x43, 0x40, 0x4a, 0x8b, 0x7c, 0x20, 0x08};
    static constexpr UInt8 pagingArray[] = {0x48, 0x8b, 0x43, 0x48, 0x4a, 0x8b, 0x7c, 0x20, 0x08};
    static constexpr UInt8 computeCount[] = {0x83, 0x7b, 0x34, 0x00, 0x0f, 0x84, 0x91, 0x00, 0x00, 0x00};
    if (!matches(base, size, sdma, sdmaGetter) || !matches(base, size, sdmaRead, sdmaReadEntry) ||
        !matches(base, size, sdmaEvent + 0x7d, dmaArray) ||
        !matches(base, size, sdmaEvent + 0x16c, pagingArray) ||
        !matches(base, size, sdmaEvent + 0x1d8, computeCount))
        return false;

    if (!adapter || !event || !ipWalk || !ipEntry || !gcReset || !gcHardwareInit ||
        !ipiGcReset || !ipiGcHardwareInit || !gvmEvent || !gvmNotify || !vmNotify || !renoirVmNotify ||
        !initializeRoots || !vmRead || !vmWrite || !vmRegisterOffset || !invalidateAll || !invalidatePerHub || !enableSystem ||
        !tls || !extServices || !gc || !gvm || !smu || !mailbox || !mode || !vf || !pf ||
        !gmm || !notifyGmm || !servicesVtable ||
        !matches(base, size, adapter + 0x1af, selectMode) || !matches(base, size, setMode + 0x12, storeMode) ||
        !matches(base, size, adapter + 0x206, preResetCall) || !matches(base, size, adapter + 0x256, postResetCall) ||
        !matches(base, size, adapter + 0x2ce, ravenResetCall) || !matches(base, size, ipiGcReset, ipiGcCall) ||
        !matches(base, size, gcReset, gcResetEntry) || !matches(base, size, event, executeEventEntry) ||
        !matches(base, size, gcHardwareInit + 0xcf, gcResetAssignment) ||
        !matches(base, size, ipiGcHardwareInit + 0x1b7, ipiGcCallbacksCopy) ||
        !matches(base, size, smu + 0x2d, smuOwnerToMode) ||
        !matches(base, size, event + 0x24, eventToIpWalk) || !matches(base, size, event + 0x4e89c4, resetSequences) ||
        !matches(base, size, ipWalk + 0x59, ipWalkCheck) ||
        !matches(base, size, ipWalk + 0xba, ipEntryCall) || !matches(base, size, ipEntry, ipEntryEntry) ||
        !matches(base, size, ipEntry + 0x154, gvmEntry) || !matches(base, size, ipEntry + 0x8f0, gvmEntryTable) ||
        !matches(base, size, gvmEvent + 0x1c9, gvmPost) ||
        !matches(base, size, vmNotify + 4, vmNotifyDispatch) ||
        !matches(base, size, renoirVmNotify + 0x2e, renoirVmRestore) ||
        !matches(base, size, initializeRoots + 0x82, writeRootLow) ||
        !matches(base, size, initializeRoots + 0x9a, writeRootHigh) ||
        !matches(base, size, vmRead, vmReadEntry) || !matches(base, size, vmWrite, vmWriteEntry) ||
        !matches(base, size, vmRegisterOffset + 6, vmClientRegisters) ||
        !matches(base, size, vmWrite + 0x31, vmWriteOffsetCall) ||
        vmRegisterOffset + 0x2bf != vmRead || vmRegisterOffset + 0x2f1 != vmWrite ||
        !matches(base, size, invalidateAll + 9, invalidateBothHubs) ||
        !matches(base, size, invalidatePerHub + 0xa, invalidateGfxInhibit) ||
        !matches(base, size, invalidatePerHub + 0x79, invalidateAndReadAck) ||
        !matches(base, size, enableSystem + 0x15, enableVmid0) ||
        !matches(base, size, tls, ttlGetter) ||
        !matches(base, size, extServices, extGetter) || !matches(base, size, gc, gcGetter) ||
        !matches(base, size, gvm, gvmGetter) || !matches(base, size, mode, modeGetter) ||
        !matches(base, size, vf + 0x13, sriovGate) || !matches(base, size, pf + 0x13, sriovGate) ||
        !matches(base, size, mailbox, mailboxEntry) || !matches(base, size, gmm + 0x16d, gmmNoWork) ||
        !matches(base, size, notifyGmm + 0x4e75e4, gmmPostEvent))
        return false;

    apple = bindings;
    amdTtlServicesVtable = servicesVtable + 2 * sizeof(mach_vm_address_t);
    nativeGcReset = gcReset;
    nativeGvmEvent = gvmNotify;
    nativeVmEvent = renoirVmNotify;
    originalSmuMailbox = mailbox;
    gmmCallback = gmm;
    getTls = reinterpret_cast<GetContext>(tls);
    getExtServices = reinterpret_cast<GetContext>(extServices);
    getGc = reinterpret_cast<GetContext>(gc);
    getGvm = reinterpret_cast<GetContext>(gvm);
    readGc = reinterpret_cast<GcRead>(gcRead);
    getVcn = reinterpret_cast<GetContext>(vcn);
    getJpeg = reinterpret_cast<GetContext>(jpeg);
    readVcn = reinterpret_cast<MediaRead>(vcnRead);
    readJpeg = reinterpret_cast<MediaRead>(jpegRead);
    vcnEngineInit = vcnInit + 0x41 + 0x7138;
    getSdma = reinterpret_cast<GetContext>(sdma);
    readSdma = reinterpret_cast<SdmaRead>(sdmaRead);
    resetAdapter = reinterpret_cast<StatusFunction>(adapter);
    smuReset = reinterpret_cast<StatusFunction>(smu);
    getResetMode = reinterpret_cast<StatusFunction>(mode);
    isSriovVf = reinterpret_cast<FlagFunction>(vf);
    isSriovPf = reinterpret_cast<FlagFunction>(pf);
    preResetReturn = adapter + 0x224;
    postResetReturn = adapter + 0x274;
    gcResetReturn = ipiGcReset + 0x16;
    ipiEntryReturn = ipWalk + 0xce;
    invalidateHub = reinterpret_cast<InvalidateHub>(invalidatePerHub);
    rootLowReturn = initializeRoots + 0x82 + sizeof(writeRootLow);
    rootHighReturn = initializeRoots + 0x9a + sizeof(writeRootHigh);
    invalidateWriteReturn = invalidatePerHub + 0x8a;
    invalidateOrderReturn = invalidatePerHub + 0x9b;

    KernelPatcher::RouteRequest routes[] = {
        {"_gc_soft_reset", resetGc, originalGcReset},
        {"_TlsExecuteEventSeq", executeEvent, originalEventSequence},
        {"_IpiExecuteSwipEntryPoint", executeIpiEntry, originalIpiEntry},
        {"_vm_9_x_write_register", writeVm, originalWriteVm},
        {"_vm_9_x_read_register", observeVmRead, readVm},
    };
    patcher.clearError();
    const bool routed = patcher.routeMultipleShort(id, routes, base, size);
    __atomic_store_n(&installed, routed, __ATOMIC_RELEASE);
    return routed;
}

inline void bindMailboxExclusion(const MailboxExclusion &mailbox) {
    __atomic_store_n(&Detail::mailboxExclusion, &mailbox, __ATOMIC_RELEASE);
}

inline bool sdmaIdle(const void *services) {
    using namespace Detail;
    if (!__atomic_load_n(&installed, __ATOMIC_ACQUIRE) || !services ||
        field<mach_vm_address_t>(services, 0) != amdTtlServicesVtable)
        return false;
    Owners owners{};
    return getLiveOwners(services, field<const void *>(services, 0x38), owners) && sdmaQuiescent(owners);
}

inline const char *replayConsumersBlocker(const void *services, UInt64 *sdmaBinding) {
    using namespace Detail;
    if (!__atomic_load_n(&installed, __ATOMIC_ACQUIRE) || !services ||
        field<mach_vm_address_t>(services, 0) != amdTtlServicesVtable)
        return "ttl_services";
    Owners owners{};
    if (!getLiveOwners(services, field<const void *>(services, 0x38), owners))
        return "engine_owners";
    if (!pm4Quiescent(owners))
        return "pm4_idle";
    return sdmaQuiescenceBlocker(owners, sdmaBinding);
}

inline bool nativeRecoveryBindingsReady() {
    using namespace Detail;
    return __atomic_load_n(&installed, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&verifiedResetCallback, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&mailboxExclusion, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&captureNativePm4, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&resumeNativePm4, __ATOMIC_ACQUIRE);
}

struct OwnershipCheck {
    enum Failure : UInt32 {
        Hardware = 1u << 0, Binding = 1u << 1, Adapter = 1u << 2, TtlOwners = 1u << 3,
        VcnIdle = 1u << 4, JpegIdle = 1u << 5,
    };
    UInt32 failures = 0;
    UInt32 engines = 0;
    UInt32 pm4 = 0;
    UInt32 priorMode = 0;
    UInt32 userQueueProcesses = 0;
    Detail::UserQueueEvidence userQueueEvidence{};
    Detail::MediaIdleSample vcnSample{}, jpegSample{};
    const char *vcnBlocker = nullptr;
    const char *jpegBlocker = nullptr;

    bool ready() const { return !(failures || engines || pm4); }
};

inline OwnershipCheck checkNativeRecovery(const void *services, const void *hardware) {
    using namespace Detail;
    OwnershipCheck check{};
    if (!nativeRecoveryBindingsReady() || !services || !hardware ||
        field<mach_vm_address_t>(services, 0) != amdTtlServicesVtable ||
        !nativeEngineOwnerFailures) {
        check.failures = OwnershipCheck::Binding;
        return check;
    }
    if (field<StatusFunction>(services, 0x5f0) != resetAdapter)
        check.failures |= OwnershipCheck::Adapter;
    Invocation entry{};
    entry.services = services;
    entry.ttl = field<const void *>(services, 0x38);
    entry.hardware = hardware;
    check.engines = nativeEngineOwnerFailures(hardware, services);
    if (!getLiveOwners(services, entry.ttl, entry.native)) {
        check.failures |= OwnershipCheck::TtlOwners;
        return check;
    }
    // Apple writes the mode in TtlRtsResetAdapter before dispatching PreReset.
    // This earlier field describes the previous invocation or device startup.
    check.priorMode = getResetMode(entry.ttl);
    check.pm4 = captureNativePm4(entry, false);
    check.userQueueProcesses = entry.pm4.userQueueProcesses;
    check.userQueueEvidence = entry.pm4.userQueueEvidence;
    check.vcnBlocker = vcnIdleBlocker(entry.native, check.vcnSample);
    check.jpegBlocker = jpegIdleBlocker(entry.native, check.jpegSample);
    if (check.vcnBlocker)
        check.failures |= OwnershipCheck::VcnIdle;
    if (check.jpegBlocker)
        check.failures |= OwnershipCheck::JpegIdle;
    return check;
}

inline UInt32 nativeSelectedResetMode() {
    return __atomic_load_n(&Detail::selectedResetMode, __ATOMIC_ACQUIRE);
}

inline bool restoreCapturedClients(const void *gvm, const ClientTranslations &saved) {
    using namespace Detail;
    const auto *entry = invocationForCurrentThread();
    if (!entry || !entry->postEvent || gvm != entry->native.gvm || &saved != &entry->clients ||
        entry->reconciled || RenoirVm::hardwareResetEpoch.activeGeneration() != entry->resetGeneration ||
        !verifyResetOwners(*entry))
        return false;
    auto *vm = const_cast<void *>(entry->native.vmContext);
    if (!verifyClientTranslations(vm, nullptr))
        return false;
    for (UInt32 hub = GfxHub; hub <= MmHub; ++hub) {
        for (UInt32 vmid = 1; vmid < VmContextCount; ++vmid) {
            const auto *registers = saved.registers[hub - GfxHub][vmid - 1];
            const auto control = registers[VmContextControl];
            if (!(control & 1))
                continue;
            for (UInt32 reg = 1; reg < ClientTranslations::RegisterCount; ++reg)
                originalWriteVm(vm, hub, vmid, reg, registers[reg]);
            originalWriteVm(vm, hub, vmid, VmContextControl, control);
        }
    }
    return verifyClientTranslations(vm, &saved);
}

inline Result run(const RenoirVm::ScopedReset &reset, const void *services, const void *hardware, void *owner,
                  Stop stop, Ready ready, Reconcile reconcile, GartDeadline gartDeadline,
                  MailboxExclusion mailbox, CompleteRetirements completeRetirements, Ready completeChannels) {
    using namespace Detail;
    const auto *nativeMailbox = __atomic_load_n(&mailboxExclusion, __ATOMIC_ACQUIRE);
    if (nativeMailbox)
        mailbox = *nativeMailbox;
    if (!reset.ownsExclusiveEpoch())
        return Result::Busy;
    if (!__atomic_load_n(&installed, __ATOMIC_ACQUIRE) || !services || !hardware ||
        !__atomic_load_n(&nativeEngineOwnerFailures, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&stopNativePm4, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&captureNativePm4, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&resumeNativePm4, __ATOMIC_ACQUIRE) ||
        !suspendNativeUserQueues || !resumeNativeUserQueues || !releaseNativeUserQueues ||
        !owner || !stop || !ready || !reconcile ||
        !gartDeadline || !mailbox.acquire || !mailbox.release || !completeRetirements || !completeChannels ||
        field<mach_vm_address_t>(services, 0) != amdTtlServicesVtable ||
        field<StatusFunction>(services, 0x5f0) != resetAdapter)
        return Result::Unavailable;

    const auto thread = current_thread();
    thread_t idle = nullptr;
    if (!__atomic_compare_exchange_n(&activeThread, &idle, thread, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return Result::Busy;

    Invocation entry{services, field<const void *>(services, 0x38), {}, owner, hardware, ready, reconcile,
                     gartDeadline, mailbox};
    auto result = Result::Unavailable;
    __atomic_store_n(&selectedResetMode, UINT32_MAX, __ATOMIC_RELEASE);
    if (getLiveOwners(services, entry.ttl, entry.native)) {
        // Reject an unsupported mailbox owner before stopping any engine.
        // The dispatch callback reacquires the mailbox after native pre-reset.
        if (!mailbox.acquire(owner, entry.native.smu)) {
            __atomic_store_n(&activeThread, thread_t{}, __ATOMIC_RELEASE);
            return Result::MailboxUnavailable;
        }
        mailbox.release(owner, entry.native.smu);
        if (nativeEngineOwnerFailures(hardware, services) || captureNativePm4(entry, true) ||
            !mediaQuiescent(entry.native)) {
            result = Result::StopRejected;
        } else if (reset.ownsExclusiveEpoch()) {
            // Native PM4 stop can change queue state before reporting failure.
            // Cover that first mutation with the same epoch as TTL recovery.
            entry.resetGeneration = reset.generation;
            RenoirVm::hardwareResetEpoch.seal();
            activeInvocation = &entry;
            const bool suspended = stop(owner) && suspendNativeUserQueues(entry);
            const bool stopped = suspended && (entry.pm4StopVerified || stopNativePm4(hardware));
            UInt32 status = AppleGcResetFailure;
            if (RenoirVm::hardwareResetEpoch.activeGeneration() != reset.generation || !verifyResetOwners(entry)) {
                entry.result = Result::PreResetRejected;
            } else if (!suspended) {
                entry.result = Result::UserQueueSuspendRejected;
            } else if (!stopped || !entry.pm4StopVerified || !allEnginesQuiescent(entry)) {
                entry.result = Result::StopRejected;
            } else if (!readClientTranslations(entry.native.vmContext, entry.clients)) {
                entry.result = Result::ReconciliationRejected;
            } else {
                status = resetAdapter(entry.ttl);
            }
            result = entry.result;
            if (status == 0 && entry.reconciled && entry.postIpIndex == entry.postIpCount &&
                reset.ownsExclusiveEpoch() && verifyResetOwners(entry) && allEnginesQuiescent(entry)) {
                result = Result::ReconciliationRejected;
                // The remaining native IP callbacks and the retirement walk
                // run after the GVM check. Recheck the live hub tables on
                // both sides of retirement before permitting a handoff.
                if (verifyRestoredTranslations(entry) && completeRetirements(owner, reset.generation) &&
                    reset.ownsExclusiveEpoch() && verifyRestoredTranslations(entry)) {
                    result = Result::RestartRejected;
                    if (resumeNativePm4(entry) && reset.ownsExclusiveEpoch() &&
                        allEnginesQuiescent(entry) && verifyRestoredTranslations(entry)) {
                        result = Result::ChannelResetRejected;
                        // HIQ republication belongs after native stamp and
                        // channel bookkeeping, inside this same epoch.
                        if (completeChannels(owner) && reset.ownsExclusiveEpoch() && verifyResetOwners(entry) &&
                            verifyRestoredTranslations(entry)) {
                            result = resumeNativeUserQueues(entry) ? Result::Complete : Result::UserQueueResumeRejected;
                        }
                    }
                }
            }
            releaseNativeUserQueues(entry);
            activeInvocation = nullptr;
        } else {
            result = Result::Busy;
        }
    }
    __atomic_store_n(&activeThread, thread_t{}, __ATOMIC_RELEASE);
    return result;
}

} // namespace RenoirMode2
