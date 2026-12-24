#pragma once

#include <IOKit/IOLocks.h>

#include "RenoirDmaUnwire.hpp"
#include "RenoirMode2.hpp"

namespace RenoirMode2 {
namespace Detail {

using StopEngine = bool (*)(void *);
using WaitEngine = bool (*)(void *, UInt32);
using EngineOperation = void (*)(void *);
using StopKiq = bool (*)(void *, UInt32);
using CailQueueCommand = UInt32 (*)(void *, const UInt32 *);
inline StopEngine originalPm4Stop;
inline mach_vm_address_t pm4EngineTable, sdmaEngineTable, gfx9HardwareTable, nativeVega10HardwareVtable;
inline WaitEngine pm4Wait;
inline EngineOperation haltPm4;
inline StopEngine stopUserQueues;
inline StopKiq stopKiq;
inline mach_vm_address_t userQueueManagerTable, kiqChannelTable, cailServiceTable;
inline mach_vm_address_t userQueueTable, hiqChannelTable;
inline mach_vm_address_t runlistContextTable, runlistMemoryTable, runlistGfx9MemoryTable;
inline UInt64 (*adjustRunlistRoot)(const void *, UInt64);
constexpr size_t Pm4RingArray = 0x50;
constexpr size_t Pm4ChannelArray = 0xc0;
constexpr size_t KiqSlot = 4;
constexpr size_t HiqSlot = 5;
inline CailQueueCommand cailStopQueue, cailDeinitializeQueue;
inline unsigned pm4DirectRoutes;
inline bool engineStopsReady;
using SubmitHiqFrame = bool (*)(void *, bool);
using SetHiqResources = bool (*)(void *, UInt16, UInt32);
inline SubmitHiqFrame submitHiqFrame;
inline UInt32 *(*getHiqFrame)(void *);
inline void (*writeHiqStamp)(void *, UInt32 *);
inline SetHiqResources setHiqResources;
inline StopEngine stopScheduling, originalStartScheduling;
inline const void *blockedUserQueueManager;
inline bool userQueueRecoveryReady;

inline bool startUserScheduling(void *manager) {
    if (manager == __atomic_load_n(&blockedUserQueueManager, __ATOMIC_ACQUIRE))
        return false;
    // Exclude a policy transition before startScheduling publishes
    // the active flag and allocates its asynchronous RUN_LIST frame.
    const RenoirAdmission::Producer publish;
    return publish.ready() && originalStartScheduling(manager);
}

using MapKiqQueue = bool (*)(void *, UInt32, UInt64, UInt64, const void *);
inline MapKiqQueue originalMapKiqQueue;
inline StopEngine startPm4;
inline mach_vm_address_t pm4MapReturn;
inline bool pm4ResumeInstalled;
inline mach_vm_address_t vcn2EngineTable;
constexpr size_t EngineSlots = 11;
constexpr size_t Vcn0Slot = 8;

inline bool mapKiqQueue(void *kiq, UInt32 type, UInt64 queueAddress, UInt64 mqd, const void *spec) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    const bool mapped = originalMapKiqQueue(kiq, type, queueAddress, mqd, spec);
    auto *entry = invocationForCurrentThread();
    if (mapped && caller == pm4MapReturn && entry && entry->pm4.binding && kiq == entry->pm4.kiq &&
        type == 5 && spec == static_cast<const UInt8 *>(entry->pm4.engine) + 0x2e8 &&
        queueAddress == entry->pm4.rings[HiqSlot].queueAddress &&
        mqd == field<UInt64>(entry->pm4.engine, 0x2f8))
        entry->pm4.kiqMapped = true;
    return mapped;
}

struct MediaOwner {
    mach_vm_address_t table;
    size_t usersOffset;
};

inline MediaOwner mediaOwners[6]{};

inline bool ownsPm4Channel(const void *hardware, const void *engine, const void *channel,
                           size_t slot, mach_vm_address_t table) {
    if (!table || !channel || field<mach_vm_address_t>(channel, 0) != table ||
        field<const void *>(engine, Pm4ChannelArray + slot * sizeof(void *)) != channel ||
        field<const void *>(channel, 0x20) != hardware || field<const void *>(channel, 0x28) != engine)
        return false;
    const auto *ring = field<const void *>(channel, 0x30);
    return ring && ring == field<const void *>(engine, Pm4RingArray + slot * sizeof(void *));
}

inline EngineOperation queueStop(void *queue) {
    const auto *table = queue ? field<const mach_vm_address_t *>(queue, 0) : nullptr;
    return table ? reinterpret_cast<EngineOperation>(table[0x138 / sizeof(mach_vm_address_t)]) : nullptr;
}

inline bool haltPm4ForRecovery(void *engine) {
    auto *cail = field<void *>(engine, 0x238);
    if (__atomic_load_n(&pm4DirectRoutes, __ATOMIC_ACQUIRE) != 3 || !cail ||
        field<mach_vm_address_t>(cail, 0) != cailServiceTable)
        return false;
    UInt32 request[7]{0, 0, field<UInt32>(engine, 0x2c0), 0, field<UInt32>(engine, 0x2c8),
                      field<UInt32>(engine, 0x2cc), field<UInt32>(engine, 0x2d0)};
    if (field<UInt8>(engine, 0x230) == 1) {
        auto *manager = field<void *>(engine, 0x330);
        auto *kiq = field<void *>(engine, 0xe0);
        auto *hiqRing = field<void *>(engine, Pm4RingArray + HiqSlot * sizeof(void *));
        auto *kiqRing = field<void *>(engine, Pm4RingArray + KiqSlot * sizeof(void *));
        const auto stopKiqRing = queueStop(kiqRing);
        const auto stopHiqRing = queueStop(hiqRing);
        if (!manager || field<mach_vm_address_t>(manager, 0) != userQueueManagerTable ||
            !kiq || field<mach_vm_address_t>(kiq, 0) != kiqChannelTable ||
            !stopKiqRing || !stopHiqRing ||
            (!(invocationForCurrentThread()->pm4.hiq) && !stopUserQueues(manager)) ||
            field<UInt8>(manager, 0x4ee) || !stopKiq(kiq, 5))
            return false;
        stopHiqRing(hiqRing);
        if (cailDeinitializeQueue(cail, request))
            return false;
        stopKiqRing(kiqRing);
        *(static_cast<UInt8 *>(engine) + 0x230) = 0;
    }
    request[2] = 1;
    if (cailStopQueue(cail, request))
        return false;
    if (field<UInt8>(engine, 0x318) == 1) {
        request[2] = 2;
        if (cailStopQueue(cail, request))
            return false;
    }
    request[2] = 0;
    return cailStopQueue(cail, request) == 0;
}

inline bool checkedStopPm4(void *engine) {
    const auto *table = field<const mach_vm_address_t *>(engine, 0);
    if (!table || reinterpret_cast<mach_vm_address_t>(table) != pm4EngineTable)
        return originalPm4Stop(engine);

    // AMDHWEngine::waitForIdle takes and releases the native graphics
    // inhibit. Preserve the stop's two native waits and their order.
    constexpr UInt32 IdleBudget = 100000;
    auto *recovery = invocationForCurrentThread();
    if (recovery) {
        const auto *cail = field<const void *>(engine, 0x238);
        if (recovery->preResetEntered || field<const void *>(engine, 0x18) != recovery->hardware ||
            __atomic_load_n(&pm4DirectRoutes, __ATOMIC_ACQUIRE) != 3 || !cail ||
            field<mach_vm_address_t>(cail, 0) != cailServiceTable)
            return false;
    }
    if (!pm4Wait(engine, IdleBudget))
        return false;

    auto *queue = field<void *>(engine, 0x50);
    const auto stopQueue = queueStop(queue);
    if (!stopQueue)
        return false;
    stopQueue(queue);
    if (recovery) {
        if (!haltPm4ForRecovery(engine))
            return false;
    } else {
        haltPm4(engine);
    }
    if (!pm4Wait(engine, IdleBudget))
        return false;

    *(static_cast<UInt8 *>(engine) + 0x10) = 0;
    if (recovery)
        recovery->pm4StopVerified = true;
    return true;
}

inline UInt32 engineOwnerFailures(const void *hardware, const void *services) {
    constexpr UInt32 HardwareBinding = 1u << 31;
    if (!__atomic_load_n(&engineStopsReady, __ATOMIC_ACQUIRE) || !hardware || !services ||
        field<const void *>(hardware, 0x338) != services)
        return HardwareBinding;
    const auto liveHardwareTable = field<mach_vm_address_t>(hardware, 0);
    if (!liveHardwareTable || (liveHardwareTable != gfx9HardwareTable &&
                   liveHardwareTable != __atomic_load_n(&nativeVega10HardwareVtable, __ATOMIC_ACQUIRE)))
        return HardwareBinding;
    // These are the same live engine slots traversed by stopHWEngines.
    // VCN2 exposes six independent client counts and queue-start counts.
    UInt32 failures = 0;
    const auto vcn2 = __atomic_load_n(&vcn2EngineTable, __ATOMIC_ACQUIRE);
    for (size_t index = 0; index < EngineSlots; ++index) {
        const auto *engine = field<const void *>(hardware, 0x3b8 + index * sizeof(void *));
        if (!engine)
            continue;
        const auto table = field<mach_vm_address_t>(engine, 0);
        const UInt32 invalid = 1u << index;
        const UInt32 busy = 1u << (index + EngineSlots);
        if (field<const void *>(engine, 0x18) != hardware) {
            failures |= invalid;
            continue;
        }
        if (table == pm4EngineTable || table == sdmaEngineTable)
            continue;
        if (vcn2 && table == vcn2) {
            if (index != Vcn0Slot || field<UInt32>(engine, 0xc) != Vcn0Slot)
                failures |= invalid;
            bool inUse = field<UInt8>(engine, 0x10) != 0;
            for (size_t channel = 0; channel < 6; ++channel)
                inUse |= field<UInt32>(engine, 0x264 + channel * sizeof(UInt32)) != 0 ||
                    field<UInt32>(engine, 0x2b8 + channel * sizeof(UInt32)) != 0;
            if (inUse)
                failures |= busy;
            continue;
        }
        const MediaOwner *matched = nullptr;
        for (const auto &media : mediaOwners) {
            if (table == media.table) {
                matched = &media;
                break;
            }
        }
        if (!matched)
            failures |= invalid;
        else if (field<UInt8>(engine, 0x10) || field<UInt32>(engine, matched->usersOffset))
            failures |= busy;
    }
    return failures;
}

inline void *findOwnedPm4(const void *hardware) {
    void *pm4 = nullptr;
    for (size_t index = 0; index < EngineSlots; ++index) {
        auto *engine = field<void *>(hardware, 0x3b8 + index * sizeof(void *));
        if (!engine || field<mach_vm_address_t>(engine, 0) != pm4EngineTable)
            continue;
        if (pm4 || field<const void *>(engine, 0x18) != hardware)
            return nullptr;
        pm4 = engine;
    }
    return pm4;
}

inline bool stopHardwarePm4(const void *hardware) {
    auto *engine = findOwnedPm4(hardware);
    return engine && checkedStopPm4(engine);
}

inline bool ttlUsesLegacyPm4(const Invocation &entry) {
    // The GC post-reset event owns these three TTL-managed queue slots.
    // The X5000 CAIL start owns the Renoir legacy queues. Do not start the
    // legacy owners on top of a live TTL-managed queue.
    return !field<const void *>(entry.native.gcContext, 0xdb8) &&
        !field<const void *>(entry.native.gcContext, 0xdc0) &&
        !field<const void *>(entry.native.gcContext, 0xdc8);
}

class UserQueueLock {
public:
    explicit UserQueueLock(IOLock *lock) : held(lock && IOLockTryLock(lock) ? lock : nullptr) {}
    ~UserQueueLock() {
        if (held)
            IOLockUnlock(held);
    }
    UserQueueLock(const UserQueueLock &) = delete;
    UserQueueLock &operator=(const UserQueueLock &) = delete;
    bool acquired() const { return held != nullptr; }

private:
    IOLock *const held;
};

inline bool matchesRunlistRoot(const void *manager, const void *process, const UInt32 *packet) {
    const auto *hardware = field<const void *>(manager, 0x10);
    const auto *context = field<const void *>(process, 0x18);
    if (!hardware || !context || !adjustRunlistRoot ||
        field<mach_vm_address_t>(context, 0) != runlistContextTable || field<const void *>(context, 0x10) != hardware)
        return false;
    const auto *memory = field<const void *>(hardware, 0x378);
    const auto table = memory ? field<mach_vm_address_t>(memory, 0) : 0;
    if (!table || (table != runlistMemoryTable && table != runlistGfx9MemoryTable))
        return false;
    const auto root = field<UInt64>(context, 0xb8);
    return root && (UInt64(packet[3]) << 32 | packet[2]) == adjustRunlistRoot(memory, root);
}

// Validate the native single-buffer circular runlist against the locked
// roster before publishing it. A process token alone does not exclude
// packets for a queue removed since the last list was built.
inline bool matchesUserRunlist(const void *manager, UInt32 index, const char **failure = nullptr) {
    constexpr UInt32 MaxWords = 4096 / sizeof(UInt32);
    constexpr UInt32 QueueSlots = 128;
    const auto offset = index * 0x20;
    const auto *buffer = field<const void *>(manager, 0x4a8 + offset);
    const auto words = field<UInt32>(manager, 0x4b0 + offset);
    const auto processes = field<UInt32>(manager, 0x474);
    if (!buffer || !field<const void *>(buffer, 0) || !words || words > MaxWords ||
        field<UInt32>(manager, 0x4c0 + offset) != processes || processes > 15)
        return false;
    const auto *commands = field<const UInt32 *>(buffer, 8);
    if (!commands || reinterpret_cast<uintptr_t>(commands) % alignof(UInt32))
        return false;
    const auto gpuAddress = field<UInt64>(buffer, 0x10);
    bool seen[QueueSlots]{};
    UInt32 seenProcesses = 0, seenQueues = 0, pendingQueues = 0;
    const void *process = nullptr;
    bool needsVm = false;
    for (UInt32 cursor = 0; cursor < words;) {
        const auto *packet = commands + cursor;
        const auto header = packet[0];
        const auto length = ((header >> 16) & 0x3fffu) + 2;
        if (length > words - cursor)
            return false;
        switch (header) {
        case 0xc00ea100: {
            if (pendingQueues || seenProcesses >= processes)
                return false;
            const auto *item = field<const void *>(manager, 0x478);
            const UInt32 pasid = packet[1] & 0xffffu;
            for (UInt32 i = 0; i < processes; ++i) {
                if (!item)
                    return false;
                if (field<UInt32>(item, 0x20) == pasid)
                    break;
                item = field<const void *>(item, 8);
                if (i + 1 == processes)
                    return false;
            }
            process = item;
            const auto *head = field<const void *>(process, 0x10);
            const auto *queue = head ? field<const void *>(head, 0) : nullptr;
            if (!matchesRunlistRoot(manager, process, packet)) {
                if (failure)
                    *failure = "runlist_root";
                return false;
            }
            if (!queue || ((UInt64(packet[7]) << 40) | (UInt64(packet[6]) << 8)) != field<UInt64>(queue, 0x98))
                return false;
            pendingQueues = field<UInt32>(process, 0x28);
            if (!pendingQueues || (packet[13] >> 22) != pendingQueues)
                return false;
            needsVm = true;
            ++seenProcesses;
            break;
        }
        case 0xc00ea600:
            if (!needsVm)
                return false;
            needsVm = false;
            break;
        case 0xc005a200: {
            const auto doorbell = packet[2] >> 3;
            const auto firstDoorbell = field<UInt32>(manager, 0x28);
            if (!process || needsVm || !pendingQueues || doorbell < firstDoorbell || doorbell - firstDoorbell >= QueueSlots)
                return false;
            const auto slot = doorbell - firstDoorbell;
            const auto *entry = field<const void *>(manager, 0x58 + slot * sizeof(void *));
            const auto *queue = entry ? field<const void *>(entry, 0) : nullptr;
            const auto mqd = (UInt64(packet[4]) << 32) | packet[3];
            const auto writeback = (UInt64(packet[6]) << 32) | packet[5];
            if (seen[slot] || !queue || field<const void *>(entry, 8) != process ||
                mqd != field<UInt64>(entry, 0x18) || writeback != field<UInt64>(queue, 0x110))
                return false;
            seen[slot] = true;
            --pendingQueues;
            ++seenQueues;
            break;
        }
        case 0xc003a500:
            return ((UInt64(packet[2]) << 32) | packet[1]) == gpuAddress &&
                packet[3] == (0x900000u | words | (processes << 24)) && !packet[4] &&
                cursor + length == words && !needsVm && !pendingQueues && seenProcesses == processes &&
                seenQueues == field<UInt32>(manager, 0x46c);
        default:
            return false;
        }
        cursor += length;
    }
    return false;
}

inline const char *inspectUserQueuesLocked(const void *hardware, const void *engine, const void *manager,
                                           UserQueueEvidence &evidence, void *owner,
                                           RenoirDmaUnwire::VisitUserQueue visit) {
    constexpr UInt32 Slots = 128;
    if (!userQueueTable || field<const void *>(manager, 0x10) != hardware)
        return "manager_binding";

    const auto count = field<UInt32>(manager, 0x474);
    const auto *first = field<const void *>(manager, 0x478);
    const auto slotCount = field<UInt32>(manager, 0x46c);
    const auto runlistIndex = field<UInt32>(manager, 0x4e8);
    if (count > Slots || slotCount > Slots || runlistIndex > 1 || (count != 0) != (first != nullptr))
        return "roster_topology";
    const auto *hiq = field<const void *>(manager, 0x4a0);
    if (field<const void *>(manager, 0x498) != engine ||
        !ownsPm4Channel(hardware, engine, hiq, HiqSlot, hiqChannelTable))
        evidence.transportBlocker = "hiq_owner";
    const bool runlistActive = field<UInt8>(manager, 0x4ee) == 1;
    const auto runlistOffset = runlistIndex * 0x20;
    const auto runlistToken = field<UInt64>(manager, 0x4b8 + runlistOffset);
    if (runlistActive && !evidence.transportBlocker) {
        const auto *buffer = field<const void *>(manager, 0x4a8 + runlistOffset);
        if (!runlistToken || !buffer || !field<UInt32>(manager, 0x4c0 + runlistOffset) ||
            !field<const void *>(buffer, 0) || !field<const void *>(buffer, 8) || !field<UInt64>(buffer, 0x10))
            evidence.transportBlocker = "runlist_buffer";
        else if (!matchesUserRunlist(manager, runlistIndex, &evidence.transportBlocker) && !evidence.transportBlocker)
            evidence.transportBlocker = "runlist_packets";
    }
    const auto mqdStride = field<UInt64>(manager, 0x30);
    const auto mqdCpuBase = field<uintptr_t>(manager, 0x38);
    const auto mqdGpuBase = field<UInt64>(manager, 0x48);
    if (slotCount && (!mqdCpuBase || !mqdGpuBase || !mqdStride || mqdStride > UINT32_MAX / Slots))
        return "mqd_pool";

    const auto *process = first;
    const char *mappingBlocker = nullptr;
    bool seen[Slots]{};
    for (UInt32 index = 0; index < count; ++index) {
        const auto *next = field<const void *>(process, 8);
        const auto *head = field<const void *>(process, 0x10);
        const auto *context = field<const void *>(process, 0x18);
        const auto queues = field<UInt32>(process, 0x28);
        if (!next || field<const void *>(next, 0) != process || (index + 1 == count) != (next == first) ||
            !head || !context || !queues || queues > Slots - evidence.registered)
            return "process_roster";
        const auto *entry = head;
        for (UInt32 i = 0; i < queues; ++i) {
            const auto *successor = field<const void *>(entry, 0x40);
            const auto *queue = field<const void *>(entry, 0);
            const auto slot = field<UInt32>(entry, 0x30);
            if (!successor || field<const void *>(successor, 0x38) != entry ||
                (i + 1 == queues) != (successor == head) || field<const void *>(entry, 8) != process ||
                !queue || field<mach_vm_address_t>(queue, 0) != userQueueTable ||
                field<const void *>(queue, 0xd8) != entry || field<const void *>(queue, 0x120) != manager ||
                field<const void *>(queue, 0x130) != context || field<UInt8>(queue, 0x118) != 1)
                return "queue_owner";
            if (slot >= Slots || seen[slot] || field<const void *>(manager, 0x58 + slot * sizeof(void *)) != entry ||
                field<uintptr_t>(entry, 0x10) != mqdCpuBase + slot * mqdStride ||
                field<UInt64>(entry, 0x18) != mqdGpuBase + slot * mqdStride)
                return "queue_mqd";
            seen[slot] = true;
            ++evidence.registered;

            if (runlistActive && runlistToken &&
                field<UInt64>(process, 0x30 + runlistIndex * sizeof(UInt64)) == runlistToken)
                ++evidence.resident;
            const auto contextCpuBase = field<uintptr_t>(queue, 0x78);
            const auto contextGpuBase = field<UInt64>(queue, 0x70);
            const auto *read = field<const volatile UInt32 *>(queue, 0xf8);
            const auto *write = field<const volatile UInt64 *>(queue, 0x108);
            if (!contextCpuBase || contextCpuBase > UINTPTR_MAX - 16 ||
                !contextGpuBase || contextGpuBase > UINT64_MAX - 24 ||
                field<UInt64>(queue, 0x100) != contextGpuBase + 8 ||
                field<UInt64>(queue, 0x110) != contextGpuBase + 16 ||
                reinterpret_cast<uintptr_t>(read) != contextCpuBase + 8 ||
                reinterpret_cast<uintptr_t>(write) != contextCpuBase + 16 ||
                reinterpret_cast<uintptr_t>(read) % alignof(UInt32) ||
                !write || reinterpret_cast<uintptr_t>(write) % alignof(UInt64))
                return "queue_pointer_binding";
            // Diagnostic only while the runlist remains mapped. The
            // driver can still advance RPTR or publish future work.
            const auto writePosition = __atomic_load_n(write, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(read, __ATOMIC_ACQUIRE) != static_cast<UInt32>(writePosition))
                ++evidence.pending;
            const auto *accelerator = field<const void *>(queue, 0x128);
            const RenoirDmaUnwire::UserQueueMapping ring{
                field<const void *>(queue, 0x38), {field<UInt64>(queue, 0x48), UInt64(field<UInt32>(queue, 0x30)) * 4},
            };
            const RenoirDmaUnwire::UserQueueMapping writeback{field<const void *>(queue, 0x68), {contextGpuBase, 24}};
            const auto *sharedMap = field<const void *>(queue, 0x90);
            const auto sharedAddress = field<UInt64>(queue, 0x98);
            const auto sharedSize = field<UInt32>(queue, 0xa8);
            const RenoirDmaUnwire::UserQueueResources resources{
                ring, writeback, {sharedMap, {sharedAddress, sharedAddress && !sharedSize ? 1u : sharedSize}},
            };
            if (const auto *blocker = RenoirDmaUnwire::userQueueMappingBlocker(accelerator, hardware, context,
                                                                             resources)) {
                if (!mappingBlocker)
                    mappingBlocker = blocker;
            } else {
                ++evidence.mapped;
                if (visit && !visit(owner, queue, context, resources, writePosition))
                    return "queue_lifetime";
            }
            entry = successor;
        }
        process = next;
    }
    return evidence.registered == slotCount ? mappingBlocker : "mqd_slot_count";
}

inline const char *inspectUserQueues(const void *hardware, const void *engine, const void *manager,
                                     UserQueueEvidence &evidence, void *owner = nullptr,
                                     RenoirDmaUnwire::VisitUserQueue visit = nullptr) {
    // The recovery workloop already holds the accelerator mutex.
    const UserQueueLock runlist{field<IOLock *>(manager, 0x500)};
    if (!runlist.acquired())
        return "runlist_lock";
    const UserQueueLock roster{field<IOLock *>(manager, 0x480)};
    if (!roster.acquired())
        return "roster_lock";
    return inspectUserQueuesLocked(hardware, engine, manager, evidence, owner, visit);
}

inline bool canSuspendUserQueues(const UserQueueEvidence &evidence) {
    return !evidence.blocker && !evidence.transportBlocker && evidence.registered &&
        evidence.registered == evidence.resident && evidence.registered == evidence.mapped && !evidence.pending;
}

inline bool captureReplayUserQueues(const void *accelerator, void *owner, RenoirDmaUnwire::VisitUserQueue visit) {
    const auto *hardware = field<const void *>(accelerator, 0x1a38);
    const auto *engine = hardware ? findOwnedPm4(hardware) : nullptr;
    if (!engine)
        return false;
    const auto *manager = field<const void *>(engine, 0x330);
    if (!manager)
        return true;
    if (field<mach_vm_address_t>(manager, 0) != userQueueManagerTable)
        return false;
    if (!field<UInt8>(manager, 0x4ee))
        return !field<UInt32>(manager, 0x474) && !field<const void *>(manager, 0x478) &&
            !field<UInt32>(manager, 0x46c);
    UserQueueEvidence evidence{};
    evidence.blocker = inspectUserQueues(hardware, engine, manager, evidence, owner, visit);
    return canSuspendUserQueues(evidence);
}

inline RenoirDmaUnwire::ComputeQueueState inspectComputeQueue(const void *accelerator, const void *queue,
                                                               const void *context) {
    using State = RenoirDmaUnwire::ComputeQueueState;
    const auto *hardware = field<const void *>(accelerator, 0x1a38);
    const auto *engine = hardware ? findOwnedPm4(hardware) : nullptr;
    const auto *manager = engine ? field<const void *>(engine, 0x330) : nullptr;
    if (!manager || field<mach_vm_address_t>(manager, 0) != userQueueManagerTable ||
        field<mach_vm_address_t>(queue, 0) != userQueueTable || field<const void *>(queue, 0x120) != manager ||
        field<const void *>(queue, 0x128) != accelerator || field<const void *>(queue, 0x130) != context ||
        manager == __atomic_load_n(&blockedUserQueueManager, __ATOMIC_ACQUIRE))
        return State::Invalid;
    const UserQueueLock runlist{field<IOLock *>(manager, 0x500)};
    if (!runlist.acquired())
        return State::AwaitingRunlist;
    const UserQueueLock roster{field<IOLock *>(manager, 0x480)};
    if (!roster.acquired())
        return State::AwaitingRunlist;
    const auto *entry = field<const void *>(queue, 0xd8);
    if (!field<UInt8>(queue, 0x118)) {
        if (entry || field<UInt32>(manager, 0x46c) >= field<UInt32>(manager, 0x468) ||
            field<UInt32>(manager, 0x474) >= field<UInt32>(manager, 0x470))
            return State::Invalid;
        return State::Detached;
    }
    const auto *process = entry ? field<const void *>(entry, 8) : nullptr;
    if (!process || field<const void *>(entry, 0) != queue || field<const void *>(process, 0x18) != context)
        return State::Invalid;
    const auto index = field<UInt32>(manager, 0x4e8);
    if (index > 1)
        return State::Invalid;
    const auto token = field<UInt64>(manager, 0x4b8 + index * 0x20);
    return field<UInt8>(manager, 0x4ee) && token &&
        field<UInt64>(process, 0x30 + index * sizeof(UInt64)) == token ? State::Resident : State::AwaitingRunlist;
}

inline bool matchHeldUserQueue(void *, const void *queue, const void *context,
                               const RenoirDmaUnwire::UserQueueResources &resources, UInt64 writePosition) {
    return RenoirDmaUnwire::matchReplayUserQueue(field<const void *>(queue, 0x128), queue, context,
                                                resources, writePosition);
}

inline bool checkHeldUserQueues(const Invocation &entry, bool active) {
    const auto &binding = entry.pm4;
    const auto *manager = binding.userQueues;
    if (field<UInt8>(manager, 0x4ee) != active || field<UInt32>(manager, 0x4e8) != binding.runlistIndex ||
        field<UInt64>(manager, 0x4b8 + binding.runlistIndex * 0x20) != binding.runlistToken ||
        field<void *>(manager, 0x4a0) != binding.hiq ||
        !ownsPm4Channel(entry.hardware, binding.engine, binding.hiq, HiqSlot, hiqChannelTable))
        return false;
    UserQueueEvidence evidence{};
    evidence.blocker = inspectUserQueuesLocked(entry.hardware, binding.engine, manager, evidence, nullptr,
                                                matchHeldUserQueue);
    return !evidence.blocker && !evidence.transportBlocker && evidence.registered &&
        evidence.registered == binding.userQueueEvidence.registered &&
        evidence.registered == evidence.mapped && !evidence.pending &&
        (!active || evidence.registered == evidence.resident);
}

inline bool suspendUserQueueRunlist(Invocation &entry) {
    auto &binding = entry.pm4;
    const auto *manager = binding.userQueues;
    if (!manager)
        return true;
    auto *runlist = field<IOLock *>(manager, 0x500);
    auto *roster = field<IOLock *>(manager, 0x480);
    if (!runlist || !roster || !IOLockTryLock(runlist))
        return false;
    if (!IOLockTryLock(roster)) {
        IOLockUnlock(runlist);
        return false;
    }
    if (!binding.userQueueProcesses) {
        const bool empty = !field<UInt8>(manager, 0x4ee) && !field<UInt32>(manager, 0x474) &&
            !field<const void *>(manager, 0x478) && !field<UInt32>(manager, 0x46c);
        IOLockUnlock(roster);
        IOLockUnlock(runlist);
        return empty;
    }
    binding.runlistLock = runlist;
    binding.rosterLock = roster;
    binding.hiq = field<void *>(manager, 0x4a0);
    binding.runlistIndex = field<UInt32>(manager, 0x4e8);
    if (!binding.kiqInitialized || binding.runlistIndex > 1 || !binding.hiq)
        return false;
    binding.runlistToken = field<UInt64>(manager, 0x4b8 + binding.runlistIndex * 0x20);
    if (!checkHeldUserQueues(entry, true))
        return false;
    const void *unblocked = nullptr;
    if (!__atomic_compare_exchange_n(&blockedUserQueueManager, &unblocked, manager, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return false;
    const auto prior = field<UInt32>(binding.hiq, 0x80);
    return stopScheduling(const_cast<void *>(manager)) &&
        field<UInt32>(binding.hiq, 0x80) == prior + 1 && field<UInt32>(binding.hiq, 0x84) == prior + 1 &&
        checkHeldUserQueues(entry, false);
}

inline bool resumeUserQueueRunlist(Invocation &entry) {
    auto &binding = entry.pm4;
    if (!binding.hiq)
        return true;
    const auto *manager = binding.userQueues;
    if (!checkHeldUserQueues(entry, false) || !matchesUserRunlist(manager, binding.runlistIndex))
        return false;
    const auto prior = field<UInt32>(binding.hiq, 0x80);
    if (!setHiqResources(binding.hiq, field<UInt16>(manager, 0x4ec), UINT32_MAX) ||
        field<UInt32>(binding.hiq, 0x80) != prior + 1 || field<UInt32>(binding.hiq, 0x84) != prior + 1)
        return false;
    const auto beforeRunlist = field<UInt32>(binding.hiq, 0x80);
    if (!originalStartScheduling(const_cast<void *>(manager)) ||
        field<UInt32>(binding.hiq, 0x80) != beforeRunlist + 1)
        return false;
    // Native RUN_LIST fills the last words of its frame and emits no stamp.
    // Put a separate native stamp frame after it on this same HIQ.
    auto *frame = getHiqFrame(binding.hiq);
    if (!frame)
        return false;
    writeHiqStamp(binding.hiq, frame + 16);
    if (!submitHiqFrame(binding.hiq, true) || field<UInt32>(binding.hiq, 0x80) != beforeRunlist + 2 ||
        field<UInt32>(binding.hiq, 0x84) != beforeRunlist + 2 || !checkHeldUserQueues(entry, true))
        return false;
    __atomic_store_n(&blockedUserQueueManager, static_cast<const void *>(nullptr), __ATOMIC_RELEASE);
    return true;
}

inline void releaseUserQueueLocks(Invocation &entry) {
    if (entry.pm4.rosterLock)
        IOLockUnlock(static_cast<IOLock *>(entry.pm4.rosterLock));
    if (entry.pm4.runlistLock)
        IOLockUnlock(static_cast<IOLock *>(entry.pm4.runlistLock));
}

inline UInt32 capturePm4Binding(Invocation &entry, bool schedulerPaused) {
    constexpr UInt32 Routes = 1u << 0, TtlQueues = 1u << 1, Scheduler = 1u << 2, Engine = 1u << 3,
        Cail = 1u << 4, Kiq = 1u << 5, UserQueues = 1u << 6, GraphicsRing = 1u << 7,
        HiqRing = 1u << 8, KiqRing = 1u << 9, ActiveRunlist = 1u << 10, UserQueueProcesses = 1u << 11;
    auto &binding = entry.pm4;
    UInt32 failures = 0;
    if (!__atomic_load_n(&pm4ResumeInstalled, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&pm4DirectRoutes, __ATOMIC_ACQUIRE) != 3)
        failures |= Routes;
    if (!ttlUsesLegacyPm4(entry))
        failures |= TtlQueues;
    binding.scheduler = field<const void *>(entry.hardware, 0x20640);
    if (!binding.scheduler || field<UInt8>(binding.scheduler, 0x70) != schedulerPaused)
        failures |= Scheduler;
    auto *engine = binding.engine = findOwnedPm4(entry.hardware);
    if (!engine)
        return failures | Engine;
    binding.cail = field<const void *>(engine, 0x238);
    binding.kiq = field<const void *>(engine, 0xe0);
    binding.userQueues = field<const void *>(engine, 0x330);
    binding.kiqInitialized = field<UInt8>(engine, 0x230) == 1;
    if (!binding.cail || binding.cail != field<const void *>(entry.hardware, 0x340) ||
        field<mach_vm_address_t>(binding.cail, 0) != cailServiceTable)
        failures |= Cail;
    if (!ownsPm4Channel(entry.hardware, engine, binding.kiq, KiqSlot, kiqChannelTable))
        failures |= Kiq;
    if (binding.userQueues && field<mach_vm_address_t>(binding.userQueues, 0) == userQueueManagerTable) {
        // This manager has a private workloop and can remap a runlist
        // after the accelerator scheduler pauses. A cleared runlist flag
        // cannot certify that all user queue owners have departed.
        binding.userQueueProcesses = field<UInt32>(binding.userQueues, 0x474);
        const bool active = field<UInt8>(binding.userQueues, 0x4ee) == 1;
        if (binding.userQueueProcesses || field<const void *>(binding.userQueues, 0x478) ||
            field<UInt32>(binding.userQueues, 0x46c)) {
            binding.userQueueEvidence.blocker = inspectUserQueues(entry.hardware, engine, binding.userQueues,
                                                                   binding.userQueueEvidence);
            if (!__atomic_load_n(&userQueueRecoveryReady, __ATOMIC_ACQUIRE) || !active ||
                !binding.kiqInitialized || !canSuspendUserQueues(binding.userQueueEvidence) ||
                __atomic_load_n(&blockedUserQueueManager, __ATOMIC_ACQUIRE))
                failures |= UserQueueProcesses;
        }
        if (field<UInt8>(binding.userQueues, 0x4ee) && (!binding.userQueueProcesses || failures & UserQueueProcesses))
            failures |= ActiveRunlist;
    } else if (binding.userQueues || binding.kiqInitialized) {
        failures |= UserQueues;
    }
    for (size_t index = 0; index < arrsize(binding.rings); ++index) {
        const auto *ring = field<const void *>(engine, Pm4RingArray + index * sizeof(void *));
        if (ring) {
            binding.rings[index] = {ring, field<mach_vm_address_t>(ring, 0), field<UInt64>(ring, 0x48),
                field<UInt64>(ring, 0xb8), field<UInt32>(ring, 0x30), field<UInt64>(ring, 0xd0)};
        }
    }
    if (!binding.rings[0].object)
        failures |= GraphicsRing;
    if (!binding.rings[KiqSlot].object)
        failures |= KiqRing;
    if (!binding.rings[HiqSlot].object)
        failures |= HiqRing;
    return failures;
}

inline bool samePm4Binding(const Invocation &entry) {
    const auto &binding = entry.pm4;
    auto *engine = binding.engine;
    if (!engine || RenoirVm::hardwareResetEpoch.activeGeneration() != entry.resetGeneration ||
        field<const void *>(entry.hardware, 0x20640) != binding.scheduler ||
        field<UInt8>(binding.scheduler, 0x70) != 1 || field<const void *>(engine, 0x18) != entry.hardware ||
        field<const void *>(engine, 0x238) != binding.cail ||
        !ownsPm4Channel(entry.hardware, engine, binding.kiq, KiqSlot, kiqChannelTable) ||
        field<const void *>(engine, 0x330) != binding.userQueues || !ttlUsesLegacyPm4(entry))
        return false;
    for (size_t index = 0; index < arrsize(binding.rings); ++index) {
        const auto &original = binding.rings[index];
        const auto *ring = field<const void *>(engine, Pm4RingArray + index * sizeof(void *));
        if (ring != original.object ||
            (ring && (field<mach_vm_address_t>(ring, 0) != original.table ||
                      field<UInt64>(ring, 0x48) != original.base ||
                      field<UInt64>(ring, 0xb8) != original.readPointer ||
                      field<UInt32>(ring, 0x30) != original.size ||
                      field<UInt64>(ring, 0xd0) != original.queueAddress)))
            return false;
    }
    return true;
}

inline bool resumePm4Binding(Invocation &entry) {
    auto &binding = entry.pm4;
    if (!entry.pm4StopVerified || !entry.reconciled || !samePm4Binding(entry))
        return false;
    binding.binding = true;
    const bool started = startPm4(binding.engine);
    binding.binding = false;
    if (!started || !binding.kiqMapped || !samePm4Binding(entry) ||
        field<UInt8>(binding.engine, 0x10) != 1 || !pm4Wait(binding.engine, 100000))
        return false;
    // cpSoftReset sets this software byte after a successful native
    // start. Carry forward the old ownership only after the KIQ map.
    if (binding.kiqInitialized)
        *(static_cast<UInt8 *>(binding.engine) + 0x230) = 1;
    return true;
}

} // namespace Detail

inline bool installX5000EngineStops(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace Detail;
    const auto solve = [&](const char *symbol) {
        patcher.clearError();
        return patcher.solveSymbol(id, symbol, base, size, true);
    };
    constexpr char StopPm4[] = "__ZN31AMDRadeonX5000_AMDGFX9PM4Engine4stopEv";
    const auto stop = solve(StopPm4);
    const auto wait = solve("__ZN26AMDRadeonX5000_AMDHWEngine11waitForIdleEj");
    const auto halt = solve("__ZN31AMDRadeonX5000_AMDGFX9PM4Engine6haltMEEv");
    const auto stopAll = solve("__ZN26AMDRadeonX5000_AMDHardware13stopHWEnginesEv");
    const auto stopEncode = solve("__ZN29AMDRadeonX5000_AMDVCEHWEngine4stopEv");
    const auto stopDecode = solve("__ZN29AMDRadeonX5000_AMDUVDHWEngine4stopEv");
    const auto pm4Table = solve("__ZTV31AMDRadeonX5000_AMDGFX9PM4Engine");
    const auto sdmaTable = solve("__ZTV32AMDRadeonX5000_AMDGFX9SDMAEngine");
    const auto hardwareTable = solve("__ZTV30AMDRadeonX5000_AMDGFX9Hardware");
    const auto initTtl = solve("__ZN28AMDRadeonX5000_AMDRTHardware13initializeTtlEP16_GART_PARAMETERS");
    const auto userStop = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager10stopQueuesEv");
    const auto userSchedulingStop = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager14stopSchedulingEv");
    const auto userSchedulingTimer = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager16hwsTimerCallbackEP8OSObjectP18IOTimerEventSource");
    const auto userTable = solve("__ZTV38AMDRadeonX5000_AMDGFX9UserQueueManager");
    const auto queueTable = solve("__ZTV27AMDRadeonX5000_AMDUserQueue");
    const auto queueInit = solve("__ZN27AMDRadeonX5000_AMDUserQueue4initEP30AMDRadeonX5000_AMDAccelChannelP27AMDRadeonX5000_AMDAccelTaskP37AMDRadeonX5000_AMDGraphicsAcceleratorRNS_13ContextMemoryE");
    const auto userReset = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager14resetSchedulerEv");
    const auto userRemove = solve("__ZN34AMDRadeonX5000_AMDUserQueueManager15removeUserQueueEP27AMDRadeonX5000_AMDUserQueue");
    const auto userMqd = solve("__ZN34AMDRadeonX5000_AMDUserQueueManager21initializeUQResourcesEPNS_12_QUEUE_ENTRYE");
    const auto userProgress = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager21getProgressCountDeltaEP27AMDRadeonX5000_AMDUserQueueRb");
    constexpr char UserStart[] = "__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager15startSchedulingEv";
    const auto userStart = solve(UserStart);
    const auto hiqSubmit = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel11submitFrameEb");
    const auto hiqSetResources = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel24submitSetResourcesPacketEtj");
    const auto hiqFrame = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel11getHIQFrameEv");
    const auto hiqStamp = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel18writeDataCmdPacketEPj");
    const auto fillMapProcess = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel20fillMapProcessPacketEP19PM4_MES_MAP_PROCESSyyjjj");
    const auto populateRunlist = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager21populateRunListBufferEb");
    const auto vmContextTable = solve("__ZTV29AMDRadeonX5000_AMDHWVMContext");
    const auto memoryTable = solve("__ZTV26AMDRadeonX5000_AMDHWMemory");
    const auto gfx9MemoryTable = solve("__ZTV30AMDRadeonX5000_AMDGFX9HWMemory");
    const auto vegaHardwareTable = solve("__ZTV32AMDRadeonX5000_AMDVega10Hardware");
    const auto adjustAddress = solve("__ZN26AMDRadeonX5000_AMDHWMemory17adjustVRAMAddressEy");
    const auto hiqRunlist = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel19submitRunListPacketEjyj");
    const auto hiqUnmap = solve("__ZN34AMDRadeonX5000_AMDGFX9HIQHWChannel23submitUnmapQueuesPacketEv");
    const auto waitStamp = solve("__ZN27AMDRadeonX5000_AMDHWChannel14waitForHwStampEj");
    const auto hiqTable = solve("__ZTV34AMDRadeonX5000_AMDGFX9HIQHWChannel");
    const auto managerInit = solve("__ZN38AMDRadeonX5000_AMDGFX9UserQueueManager4initEP30AMDRadeonX5000_IAMDHWInterface");
    const auto channelInit = solve("__ZN27AMDRadeonX5000_AMDHWChannel4initEiP30AMDRadeonX5000_IAMDHWInterfaceP27AMDRadeonX5000_IAMDHWEngineP25AMDRadeonX5000_IAMDHWRingPKc");
    const auto contextInit = solve("__ZN29AMDRadeonX5000_AMDHWVMContext4initEP30AMDRadeonX5000_IAMDHWInterfaceP24AMDRadeonX5000_IAMDHWVMMP27AMDRadeonX5000_AMDAccelTask");
    const auto ringAllocate = solve("__ZN29AMDRadeonX5000_AMDCommandRing9allocRingEjP27AMDRadeonX5000_AMDAccelTask");
    const auto ringPrepare = solve("__ZN29AMDRadeonX5000_AMDCommandRing11prepareRingEv");
    const auto writebackAllocate = solve("__ZN27AMDRadeonX5000_AMDUserQueue21allocateContextMemoryERNS_13ContextMemoryEjP27AMDRadeonX5000_AMDAccelTask");
    const auto kiq = solve("__ZN34AMDRadeonX5000_AMDGFX9KIQHWChannel23submitUnmapQueuesPacketE18_eAMD_HW_RING_TYPE");
    const auto kiqSubmit = solve("__ZN30AMDRadeonX5000_AMDKIQHWChannel14submitKIQFrameEv");
    const auto kiqTable = solve("__ZTV34AMDRadeonX5000_AMDGFX9KIQHWChannel");
    constexpr size_t AddressPoint = 2 * sizeof(mach_vm_address_t);
    const auto slot = [&](mach_vm_address_t table, size_t offset) {
        const auto address = table + AddressPoint + offset;
        if (!table || address < base || address - base > size || sizeof(mach_vm_address_t) > size - (address - base))
            return mach_vm_address_t{};
        return field<mach_vm_address_t>(reinterpret_cast<const void *>(address), 0);
    };
    constexpr UInt8 StopEntry[] = {0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb,
                                    0x48, 0x8b, 0xbf, 0xc0, 0, 0, 0};
    constexpr UInt8 StopSequence[] = {
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xbe, 0xa0, 0x86, 0x01, 0, 0xff, 0x90, 0x80, 0x01, 0, 0,
        0x48, 0x8b, 0x7b, 0x50, 0x48, 0x8b, 0x07, 0xff, 0x90, 0x38, 0x01, 0, 0,
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xff, 0x90, 0x80, 0x02, 0, 0,
        0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0xbe, 0xa0, 0x86, 0x01, 0, 0xff, 0x90, 0x80, 0x01, 0, 0,
        0xc6, 0x43, 0x10, 0, 0xb0, 1,
    };
    constexpr UInt8 EngineArray[] = {0x4b, 0x8b, 0xbc, 0xfe, 0xb8, 0x03, 0, 0};
    constexpr UInt8 EncodeUsers[] = {0xff, 0x8f, 0x58, 0x02, 0, 0, 0x75, 0x38};
    constexpr UInt8 DecodeUsers[] = {0xff, 0x8f, 0x18, 0x04, 0, 0, 0x0f, 0x85, 0x89, 0, 0, 0};
    constexpr UInt8 TtlOwner[] = {0x48, 0x8b, 0xbb, 0x38, 0x03, 0, 0, 0x48, 0x8b, 0x07, 0x48, 0x8d, 0x75, 0x88,
                                   0xff, 0x50, 0x30};
    if (!stop || !wait || !halt || !stopAll || !stopEncode || !stopDecode || !sdmaTable || !hardwareTable || !initTtl ||
        !matches(base, size, stop, StopEntry) || !matches(base, size, stop + 0x1f, StopSequence) ||
        !matches(base, size, stopAll + 0x12, EngineArray) ||
        !matches(base, size, stopEncode + 0xf, EncodeUsers) ||
        !matches(base, size, stopDecode + 0x14, DecodeUsers) ||
        !matches(base, size, initTtl + 0x1c1, TtlOwner) ||
        slot(pm4Table, 0x150) != stop || slot(pm4Table, 0x180) != wait || slot(pm4Table, 0x280) != halt)
        return false;

    constexpr const char *MediaTables[] = {
        "__ZTV29AMDRadeonX5000_AMDVCEHWEngine", "__ZTV30AMDRadeonX5000_AMDVCE4HWEngine",
        "__ZTV32AMDRadeonX5000_AMDVCE4v1HWEngine", "__ZTV29AMDRadeonX5000_AMDUVDHWEngine",
        "__ZTV30AMDRadeonX5000_AMDUVD7HWEngine", "__ZTV32AMDRadeonX5000_AMDUVD7v2HWEngine",
    };
    for (size_t index = 0; index < arrsize(MediaTables); ++index) {
        const bool encode = index < 3;
        const auto table = solve(MediaTables[index]);
        if (slot(table, 0x150) != (encode ? stopEncode : stopDecode))
            return false;
        mediaOwners[index] = {table + AddressPoint, encode ? size_t{0x258} : size_t{0x418}};
    }

    pm4EngineTable = pm4Table + AddressPoint;
    sdmaEngineTable = sdmaTable + AddressPoint;
    gfx9HardwareTable = hardwareTable + AddressPoint;
    pm4Wait = reinterpret_cast<WaitEngine>(wait);
    haltPm4 = reinterpret_cast<EngineOperation>(halt);
    constexpr UInt8 HaltOwners[] = {
        0x80, 0xbf, 0x30, 2, 0, 0, 1, 0x75, 0x53, 0x48, 0x8b, 0xbb, 0x30, 3, 0, 0, 0x48, 0x8b, 7,
        0xff, 0x90, 0x58, 1, 0, 0, 0x48, 0x8b, 0xbb, 0xe0, 0, 0, 0, 0xbe, 5, 0, 0, 0, 0xe8, 0x19, 0xb7, 1, 0,
    };
    constexpr UInt8 HaltCail[] = {
        0xff, 0x90, 0x38, 1, 0, 0, 0x48, 0x8b, 0xbb, 0x38, 2, 0, 0, 0x48, 0x8b, 7, 0x48, 0x8d, 0x75, 0xd8,
        0xff, 0x50, 0x78, 0x48, 0x8b, 0x7b, 0x70,
    };
    constexpr UInt8 HaltTail[] = {
        0xc6, 0x83, 0x30, 2, 0, 0, 0, 0x48, 0x8d, 0x75, 0xd8, 0xc7, 0x46, 8, 1, 0, 0, 0,
        0x48, 0x8b, 0xbb, 0x38, 2, 0, 0, 0x48, 0x8b, 7, 0xff, 0x90, 0x90, 0, 0, 0,
    };
    constexpr UInt8 UqResult[] = {0x48, 0x89, 0xdf, 0xe8, 0xae, 0xf2, 0xff, 0xff, 0x41, 0x89, 0xc6};
    constexpr UInt8 UqWait[] = {0xe8, 0xfd, 0xf3, 0xff, 0xff, 0x84, 0xc0, 0x74, 0x0c,
                                0xc6, 0x83, 0xee, 4, 0, 0, 0};
    constexpr UInt8 UqProcessCount[] = {0x8b, 0x83, 0x74, 0x04, 0, 0, 0x3b, 0x83, 0xf4, 0x04, 0, 0};
    constexpr UInt8 UqRosterLocks[] = {
        0x48, 0x8b, 0xbf, 0, 5, 0, 0, 0xe8, 0x14, 0x4a, 0xc3, 0xfb,
        0x48, 0x8b, 0xbb, 0x80, 4, 0, 0, 0xe8, 0x08, 0x4a, 0xc3, 0xfb,
    };
    constexpr UInt8 UqRosterHead[] = {
        0xff, 0x8b, 0x74, 4, 0, 0, 0x74, 0x0f, 0x4c, 0x39, 0xbb, 0x78, 4, 0, 0, 0x75, 0x0f,
        0x49, 0x8b, 0x47, 8,
    };
    constexpr UInt8 UqMqdSlot[] = {0x4c, 0x89, 0x74, 0xc3, 0x58, 0x41, 0x89, 0x46, 0x30};
    constexpr UInt8 UqMqdAddresses[] = {
        0x48, 0x0f, 0xaf, 0x43, 0x30, 0x48, 0x8b, 0x4b, 0x48, 0x48, 0x01, 0xc1, 0x49, 0x89, 0x4e, 0x18,
        0x48, 0x03, 0x43, 0x38, 0x49, 0x89, 0x46, 0x10, 0x49, 0x8b, 0x06, 0x4c, 0x89, 0xb0, 0xd8, 0, 0, 0,
    };
    constexpr UInt8 UqPointerFields[] = {
        0x49, 0x8b, 0x47, 0x70, 0x49, 0x8b, 0x4f, 0x78, 0x49, 0x89, 0x8f, 0xe8, 0, 0, 0,
        0x49, 0x89, 0x87, 0xf0, 0, 0, 0, 0x48, 0x8d, 0x51, 8, 0x49, 0x89, 0x97, 0xf8, 0, 0, 0,
        0x48, 0x8d, 0x50, 8, 0x49, 0x89, 0x97, 0, 1, 0, 0, 0x48, 0x83, 0xc1, 0x10,
        0x49, 0x89, 0x8f, 8, 1, 0, 0, 0x48, 0x83, 0xc0, 0x10, 0x49, 0x89, 0x87, 0x10, 1, 0, 0,
        0x48, 0x8b, 0x45, 0xb8, 0x49, 0x89, 0x87, 0xc0, 0, 0, 0, 0x48, 0x8b, 0x45, 0xa8,
        0x49, 0x89, 0x87, 0x28, 1, 0, 0, 0x48, 0x8b, 0x83, 0x60, 2, 0, 0, 0x49, 0x89, 0x87, 0x30, 1, 0, 0,
    };
    constexpr UInt8 UqSharedFields[] = {
        0x48, 0x8b, 0x43, 0x20, 0x49, 0x89, 0x87, 0xa8, 0, 0, 0, 0x48, 0x8b, 0x43, 0x18,
        0x49, 0x89, 0x87, 0xa0, 0, 0, 0, 0x48, 0x8b, 0x43, 0x10, 0x49, 0x89, 0x87, 0x98, 0, 0, 0,
        0x48, 0x8b, 3, 0x48, 0x8b, 0x4b, 8, 0x49, 0x89, 0x8f, 0x90, 0, 0, 0,
    };
    constexpr UInt8 UqContextOwner[] = {0x4c, 0x89, 0x6b, 0x10, 0x4c, 0x89, 0x7b, 0x18, 0x4c, 0x89, 0x63, 0x28};
    constexpr UInt8 UqRingLength[] = {0x48, 0x8d, 0x14, 0x85, 0xff, 0x0f, 0, 0};
    constexpr UInt8 UqRingMapping[] = {
        0x48, 0x8b, 0x7b, 0x38, 0x48, 0x8b, 0x07, 0xff, 0x90, 0x28, 1, 0, 0, 0x48, 0x89, 0x43, 0x48,
    };
    constexpr UInt8 UqWritebackMapping[] = {0xff, 0x90, 0xe8, 1, 0, 0, 0x48, 0x89, 0x43, 8};
    constexpr UInt8 UqStartRunlist[] = {
        0xc6, 0x87, 0xee, 4, 0, 0, 1, 0x48, 0x8b, 0xbf, 0xa0, 4, 0, 0,
        0x41, 0x8b, 0x74, 4, 8, 0x49, 0x8b, 4, 4, 0x48, 0x8b, 0x50, 0x10,
    };
    constexpr UInt8 UqHiqOwner[] = {
        0x48, 0x8b, 0x7b, 0x10, 0x48, 0x8b, 0x07, 0x45, 0x31, 0xf6, 0x31, 0xf6,
        0xff, 0x90, 0x10, 3, 0, 0, 0x48, 0x89, 0x83, 0x98, 4, 0, 0, 0x48, 0x8b, 0x80, 0xe8, 0, 0, 0,
        0x48, 0x89, 0x83, 0xa0, 4, 0, 0,
    };
    constexpr UInt8 ChannelOwners[] = {
        0x4c, 0x89, 0x7b, 0x20, 0x48, 0x8b, 0x45, 0xd0, 0x48, 0x89, 0x43, 0x28, 0x4c, 0x89, 0x63, 0x30,
    };
    constexpr UInt8 UqRunlistOwner[] = {
        0x49, 0x8b, 0x46, 8, 0x8b, 0x8b, 0xe8, 4, 0, 0, 0x48, 0x8b, 0x44, 0xc8, 0x30,
        0x48, 0xc1, 0xe1, 5, 0x41, 0xbe, 1, 0, 0, 0, 0x48, 0x3b, 0x84, 0x0b, 0xb8, 4, 0, 0,
    };
    constexpr UInt8 KiqSubmitCall[] = {0x5d, 0xe9, 0x7a, 0x6d, 0xfd, 0xff};
    constexpr UInt8 KiqWait[] = {0x8b, 0xb3, 0x80, 0, 0, 0, 0x48, 0x89, 0xdf, 0xe8, 0xcf, 0x10, 0xff, 0xff,
                                  0xb3, 1, 0x84, 0xc0, 0x75, 0x19};
    if (userStop && userSchedulingStop && kiq && kiqSubmit && kiqTable &&
        slot(userTable, 0x158) == userStop &&
        matches(base, size, halt + 0x3f, HaltOwners) && matches(base, size, halt + 0x70, HaltCail) &&
        matches(base, size, halt + 0x94, HaltTail) && matches(base, size, userStop + 0x46, UqResult) &&
        matches(base, size, userSchedulingStop + 0x28, UqWait) &&
        matches(base, size, userSchedulingTimer + 0x6b, UqProcessCount) &&
        matches(base, size, kiq + 0x94, KiqSubmitCall) && matches(base, size, kiqSubmit + 0x3b, KiqWait)) {
        stopUserQueues = reinterpret_cast<StopEngine>(userStop);
        stopKiq = reinterpret_cast<StopKiq>(kiq);
        userQueueManagerTable = userTable + AddressPoint;
        kiqChannelTable = kiqTable + AddressPoint;
        __atomic_fetch_or(&pm4DirectRoutes, 1u, __ATOMIC_RELEASE);
    }
    if (queueInit && slot(queueTable, 0x118) == queueInit &&
        matches(base, size, userReset + 0xe, UqRosterLocks) &&
        matches(base, size, userRemove + 0xe2, UqRosterHead) &&
        matches(base, size, userMqd + 0x4c, UqMqdSlot) &&
        matches(base, size, userMqd + 0x69, UqMqdAddresses) &&
        matches(base, size, contextInit + 0x5e, UqContextOwner) &&
        matches(base, size, ringAllocate + 0x12, UqRingLength) &&
        matches(base, size, ringPrepare + 0x31, UqRingMapping) &&
        matches(base, size, writebackAllocate + 0x6d, UqWritebackMapping) &&
        matches(base, size, queueInit + 0x292, UqPointerFields) &&
        matches(base, size, queueInit + 0x18d, UqSharedFields) &&
        matches(base, size, userProgress + 0x25, UqRunlistOwner))
        userQueueTable = queueTable + AddressPoint;
    if (slot(hiqTable, 0x328) && matches(base, size, userStart + 0x31, UqStartRunlist) &&
        matches(base, size, managerInit + 0x4f, UqHiqOwner))
        hiqChannelTable = hiqTable + AddressPoint;
    constexpr UInt8 UserStartEntry[] = {
        0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50,
        0x8b, 0x87, 0xe8, 4, 0, 0,
    };
    constexpr UInt8 HiqRunlistCall[] = {0xe8, 0x49, 0xef, 0xff, 0xff};
    constexpr UInt8 HiqAsync[] = {0x4c, 0x89, 0xe7, 0x31, 0xf6, 0x5b, 0x41, 0x5c, 0x41, 0x5e,
                                  0x41, 0x5f, 0x5d, 0xe9, 0x3a, 0xff, 0xff, 0xff};
    constexpr UInt8 HiqUnmapWait[] = {0x48, 0x89, 0xdf, 0xbe, 1, 0, 0, 0, 0x48, 0x83, 0xc4, 8,
                                      0x5b, 0x5d, 0xe9, 0x62, 0xfe, 0xff, 0xff};
    constexpr UInt8 HiqResourceWait[] = {0x4c, 0x89, 0xff, 0xbe, 1, 0, 0, 0, 0x48, 0x83, 0xc4, 8,
                                         0x5b, 0x41, 0x5e, 0x41, 0x5f, 0x5d, 0xe9, 0x49, 0, 0, 0};
    constexpr UInt8 HiqSubmitWait[] = {0x8b, 0xb3, 0x80, 0, 0, 0, 0x48, 0x89, 0xdf, 0x5b,
                                       0x41, 0x5e, 0x5d, 0xe9, 0x1a, 0xa2, 0xfc, 0xff};
    constexpr UInt8 HiqPollStamp[] = {0x49, 0x8b, 6, 0x4c, 0x89, 0xf7, 0xff, 0x90, 0xa8, 1, 0, 0,
                                      0x41, 0x39, 0x9e, 0x84, 0, 0, 0, 0x79, 0x11};
    constexpr UInt8 HiqFrameWords[] = {0x48, 0x8b, 0x7f, 0x30, 0xbe, 0x20, 0, 0, 0, 0xe8, 0xc9, 0xf7, 0xfa, 0xff};
    constexpr UInt8 HiqStampPacket[] = {0x48, 0xb8, 0, 0x37, 3, 0xc0, 0, 5, 0x10, 0,
                                        0x48, 0x89, 6};
    constexpr UInt8 ContextRoot[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0xb8, 0, 0, 0, 0x5d, 0xc3};
    constexpr UInt8 HardwareMemory[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0x78, 3, 0, 0, 0x5d, 0xc3};
    constexpr UInt8 ProcessRootCall[] = {0x49, 0x8b, 0x7e, 0x18, 0x48, 0x8b, 7, 0xff, 0x90, 0x58, 1, 0, 0};
    constexpr UInt8 ProcessRootEncoding[] = {
        0x48, 0x8b, 0x7f, 0x20, 0x48, 0x8b, 7, 0xff, 0x90, 0xd8, 2, 0, 0, 0x48, 0x8b, 8, 0x48, 0x89, 0xc7,
        0x4c, 0x89, 0xe6, 0xff, 0x91, 0, 2, 0, 0, 0x89, 0x43, 8, 0x48, 0xc1, 0xe8, 0x20, 0x89, 0x43, 0xc,
    };
    constexpr UInt8 AdjustVram[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x89, 0xf0, 0x48, 0x8b, 0x4f, 0x60, 0x48, 0x39, 0xf1, 0x77, 0x1a,
        0x8b, 0x97, 0xb8, 1, 0, 0, 0x48, 0x0f, 0xaf, 0x57, 0x40, 0x48, 1, 0xca, 0x31, 0xf6,
        0x48, 0x39, 0xc2, 0x48, 0x0f, 0x47, 0xf1, 0x48, 0x29, 0xf0, 0x5d, 0xc3,
    };
    if (adjustAddress && slot(memoryTable, 0x200) == adjustAddress && slot(gfx9MemoryTable, 0x200) == adjustAddress &&
        matches(base, size, slot(vmContextTable, 0x158), ContextRoot) &&
        matches(base, size, slot(hardwareTable, 0x2d8), HardwareMemory) &&
        matches(base, size, slot(vegaHardwareTable, 0x2d8), HardwareMemory) &&
        matches(base, size, adjustAddress, AdjustVram) &&
        matches(base, size, populateRunlist + 0x48e, ProcessRootCall) &&
        matches(base, size, fillMapProcess + 0x67, ProcessRootEncoding)) {
        runlistContextTable = vmContextTable + AddressPoint;
        runlistMemoryTable = memoryTable + AddressPoint;
        runlistGfx9MemoryTable = gfx9MemoryTable + AddressPoint;
        adjustRunlistRoot = reinterpret_cast<decltype(adjustRunlistRoot)>(adjustAddress);
    }
    KernelPatcher::RouteRequest userStartRoute{UserStart, startUserScheduling, originalStartScheduling};
    if (adjustRunlistRoot && hiqChannelTable && userQueueTable && userQueueManagerTable && slot(hiqTable, 0x328) == hiqStamp &&
        matches(base, size, userStart, UserStartEntry) && matches(base, size, userStart + 0x4c, HiqRunlistCall) &&
        matches(base, size, hiqRunlist + 0x54, HiqAsync) &&
        matches(base, size, hiqUnmap + 0x35, HiqUnmapWait) &&
        matches(base, size, hiqSetResources + 0x4c, HiqResourceWait) &&
        matches(base, size, hiqSubmit + 0x46, HiqSubmitWait) &&
        matches(base, size, waitStamp + 0x96, HiqPollStamp) &&
        matches(base, size, hiqFrame + 0xd, HiqFrameWords) &&
        matches(base, size, hiqStamp + 9, HiqStampPacket) &&
        patcher.routeMultipleShort(id, &userStartRoute, 1, base, size)) {
        submitHiqFrame = reinterpret_cast<SubmitHiqFrame>(hiqSubmit);
        getHiqFrame = reinterpret_cast<decltype(getHiqFrame)>(hiqFrame);
        writeHiqStamp = reinterpret_cast<decltype(writeHiqStamp)>(hiqStamp);
        setHiqResources = reinterpret_cast<SetHiqResources>(hiqSetResources);
        stopScheduling = reinterpret_cast<StopEngine>(userSchedulingStop);
        RenoirDmaUnwire::setReplayUserQueueCapture(captureReplayUserQueues);
        RenoirDmaUnwire::setComputeQueueInspection(inspectComputeQueue);
        __atomic_store_n(&userQueueRecoveryReady, true, __ATOMIC_RELEASE);
    }
    KernelPatcher::RouteRequest routes[] = {{StopPm4, checkedStopPm4, originalPm4Stop}};
    const bool routed = patcher.routeMultipleShort(id, routes, base, size);
    __atomic_store_n(&engineStopsReady, routed, __ATOMIC_RELEASE);
    if (routed) {
        __atomic_store_n(&stopNativePm4, stopHardwarePm4, __ATOMIC_RELEASE);
        __atomic_store_n(&nativeEngineOwnerFailures, engineOwnerFailures, __ATOMIC_RELEASE);
        constexpr char MapKiq[] =
            "__ZN34AMDRadeonX5000_AMDGFX9KIQHWChannel21submitMapQueuesPacketE18_eAMD_HW_RING_TYPEyyPK18AMD_PM4_QUEUE_SPEC";
        const auto start = solve("__ZN31AMDRadeonX5000_AMDGFX9PM4Engine5startEv");
        const auto startMee = solve("__ZN31AMDRadeonX5000_AMDGFX9PM4Engine7startMEEv");
        const auto mapKiq = solve(MapKiq);
        const auto schedulerPause = solve("__ZN29AMDRadeonX5000_AMDSWScheduler5pauseEv");
        constexpr UInt8 StartCall[] = {
            0xff, 0x90, 0x80, 0x01, 0, 0, 0x48, 0x8b, 0x7b, 0x18, 0x48, 0x8b, 0x07,
            0xff, 0x90, 0xb8, 0x02, 0, 0, 0x48, 0x8b, 0x08, 0x48, 0x89, 0xc7, 0xff, 0x51, 0x60,
            0x41, 0x89, 0xc6, 0x85, 0xc0, 0x75, 0x0c, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf,
            0xff, 0x90, 0x88, 0x02, 0, 0,
        };
        constexpr UInt8 MapSite[] = {
            0x48, 0x8b, 0x43, 0x78, 0x48, 0x8b, 0xbb, 0xe0, 0, 0, 0, 0x48, 0x8b, 0x90, 0xd0, 0, 0, 0,
            0x48, 0x8b, 0x8b, 0xf8, 0x02, 0, 0, 0x4c, 0x8d, 0x83, 0xe8, 0x02, 0, 0,
            0xbe, 0x05, 0, 0, 0, 0xe8, 0xaf, 0xb1, 0x01, 0, 0x84, 0xc0, 0x75, 0x16,
        };
        constexpr UInt8 MapEntry[] = {
            0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53,
            0x48, 0x83, 0xec, 0x18, 0x4c, 0x89, 0x45, 0xd0,
        };
        constexpr UInt8 Paused[] = {0xc6, 0x43, 0x70, 0x01, 0x48, 0x8b, 0x7b, 0x48};
        KernelPatcher::RouteRequest mapRoute{MapKiq, mapKiqQueue, originalMapKiqQueue};
        if (slot(pm4Table, 0x148) == start && slot(pm4Table, 0x288) == startMee &&
            matches(base, size, channelInit + 0x6f, ChannelOwners) &&
            matches(base, size, start + 0x12, StartCall) &&
            matches(base, size, startMee + 0x3ad, MapSite) &&
            mapKiq == startMee + 0x3d7 + 0x1b1af &&
            matches(base, size, mapKiq, MapEntry) && matches(base, size, schedulerPause + 0x12, Paused) &&
            patcher.routeMultiple(id, &mapRoute, 1, base, size)) {
            startPm4 = reinterpret_cast<StopEngine>(start);
            pm4MapReturn = startMee + 0x3d7;
            __atomic_store_n(&pm4ResumeInstalled, true, __ATOMIC_RELEASE);
            suspendNativeUserQueues = suspendUserQueueRunlist;
            resumeNativeUserQueues = resumeUserQueueRunlist;
            releaseNativeUserQueues = releaseUserQueueLocks;
            __atomic_store_n(&captureNativePm4, capturePm4Binding, __ATOMIC_RELEASE);
            __atomic_store_n(&resumeNativePm4, resumePm4Binding, __ATOMIC_RELEASE);
        }
    }
    return routed;
}

inline void bindX6000VcnOwner(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace Detail;
    const auto solve = [&](const char *symbol) {
        patcher.clearError();
        return patcher.solveSymbol(id, symbol, base, size, true);
    };
    const auto table = solve("__ZTV30AMDRadeonX6000_AMDVCN2HWEngine");
    const auto stop = solve("__ZN29AMDRadeonX6000_AMDVCNHWEngine9stopQueueE21eAMDAccelVideoChannel");
    const auto suspend = solve("__ZN29AMDRadeonX6000_AMDVCNHWEngine21setSuspendResumeStateEb");
    constexpr UInt8 QueueCounts[] = {
        0x8b, 0x83, 0xbc, 0x02, 0, 0, 0x0b, 0x83, 0xb8, 0x02, 0, 0,
        0x0b, 0x83, 0xc0, 0x02, 0, 0, 0x0b, 0x83, 0xc4, 0x02, 0, 0,
        0x0b, 0x83, 0xc8, 0x02, 0, 0, 0x0b, 0x83, 0xcc, 0x02, 0, 0,
    };
    constexpr UInt8 ClientCounts[] = {
        0x83, 0x7b, 0x0c, 0x08, 0x0f, 0x85, 0xa8, 0x01, 0, 0,
        0x83, 0xbb, 0x64, 0x02, 0, 0, 0,
    };
    constexpr size_t AddressPoint = 2 * sizeof(mach_vm_address_t);
    if (table < base || table - base > size || size - (table - base) < AddressPoint + 0x288 ||
        !matches(base, size, stop + 0xe0, QueueCounts) ||
        !matches(base, size, suspend + 0x19, ClientCounts))
        return;
    const auto *vtable = reinterpret_cast<const void *>(table + AddressPoint);
    if (field<mach_vm_address_t>(vtable, 0x260) == stop && field<mach_vm_address_t>(vtable, 0x280) == suspend)
        __atomic_store_n(&vcn2EngineTable, table + AddressPoint, __ATOMIC_RELEASE);
}

inline bool bindCailEngineStops(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace Detail;
    const auto solve = [&](const char *symbol) {
        patcher.clearError();
        return patcher.solveSymbol(id, symbol, base, size, true);
    };
    const auto table = solve("__ZTV15AmdCailServices");
    const auto stop = solve("__ZN15AmdCailServices28microEngineControlStopEngineEP17CailHwEngineQueue");
    const auto deinitialize = solve("__ZN15AmdCailServices36microEngineControlDeinitializeEngineEP17CailHwEngineQueue");
    constexpr size_t AddressPoint = 2 * sizeof(mach_vm_address_t);
    constexpr UInt8 StopResult[] = {0xe8, 0x57, 0x55, 0xf9, 0xff, 0x85, 0xc0, 0x74, 0x35};
    if (table < base || table - base >= size || size - (table - base) < AddressPoint + 0x98 ||
        !stop || !deinitialize || !matches(base, size, stop + 0x117, StopResult))
        return false;
    const auto *addressPoint = reinterpret_cast<const mach_vm_address_t *>(table + AddressPoint);
    if (addressPoint[0x78 / sizeof(mach_vm_address_t)] != deinitialize ||
        addressPoint[0x90 / sizeof(mach_vm_address_t)] != stop)
        return false;
    cailServiceTable = reinterpret_cast<mach_vm_address_t>(addressPoint);
    cailStopQueue = reinterpret_cast<CailQueueCommand>(stop);
    cailDeinitializeQueue = reinterpret_cast<CailQueueCommand>(deinitialize);
    __atomic_fetch_or(&pm4DirectRoutes, 2u, __ATOMIC_RELEASE);
    return true;
}
} // namespace RenoirMode2
