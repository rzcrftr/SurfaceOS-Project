#pragma once

#include <Headers/kern_api.hpp>
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>

#include "RenoirResetEpoch.hpp"

namespace RenoirSdmaHooks {

struct Callbacks {
    // A cheap filter. The following callbacks recheck the live record and
    // reset epoch under the owner's lock before using any native evidence.
    bool (*hasPending)(const void *hardwareChannel);
    void (*descriptor)(const void *accelChannel, const void *descriptor, UInt32 stamp);
    void (*submitted)(const void *hardwareChannel, const void *submitInfo);
    bool (*allowDispatch)(const void *hardwareChannel, const void *submitInfo);
    // Runs before native timestamp publication, sometimes from an interrupt.
    // Record progress here and defer settlement to the native mapping owner.
    void (*progress)(const void *hardwareChannel);
    bool (*allowReplay)(const void *hardwareChannel, const void *submitInfo);
    void (*replayProgress)(const void *hardwareChannel);
    bool (*allowTrial)(const void *hardwareChannel, const void *submitInfo);
};

namespace Detail {

using SubmitBuffer = void (*)(void *, void *);
using WriteStamp = void (*)(void *, void *, UInt32 *);
using CommitIndirect = UInt32 (*)(void *, void *);
using TimestampUpdated = void (*)(void *);

constexpr unsigned Configured = 1;
constexpr unsigned X5000Routes = 2;
constexpr unsigned IOAcceleratorRoutes = 4;
constexpr unsigned Ready = Configured | X5000Routes | IOAcceleratorRoutes;

inline unsigned state;
inline Callbacks callbacks{};
inline IOSimpleLock *scopeLock;
inline SubmitBuffer originalSubmit;
inline WriteStamp originalWriteStamp;
inline CommitIndirect originalCommit;
inline TimestampUpdated originalTimestampUpdated;
inline mach_vm_address_t submitStampReturn, commitReturn, nativeSdmaVtable, accelStampEntry, fifoStampEntry;
inline mach_vm_address_t nativePoolVtable, nativeHardwareVtable;
inline bool dispatchGateInstalled;

struct Submission {
    thread_t thread;
    const void *channel;
    const void *descriptor;
    Submission *next;
};

inline Submission *activeSubmissions;

inline bool ready() {
    return __atomic_load_n(&state, __ATOMIC_ACQUIRE) == Ready && accelStampEntry == fifoStampEntry;
}

extern "C" {
[[gnu::used]] inline mach_vm_address_t surfaceSdmaDispatchNext;
[[gnu::used]] inline mach_vm_address_t surfaceSdmaDispatchDeferred;

[[gnu::used]] inline bool surfaceSdmaCanDispatch(const void *channel, const void *info) {
    if (!ready() || !channel)
        return true;
    if (RenoirVm::hardwareResetEpoch.blocksRecoveryPublication())
        return callbacks.allowReplay(channel, info);
    if (!callbacks.allowTrial(channel, info))
        return false;
    return *static_cast<const mach_vm_address_t *>(channel) != nativeSdmaVtable || callbacks.allowDispatch(channel, info);
}
}

// AMD SWScheduler holds its dispatch mutex here. The selected queue entry
// has passed its dependencies, and neither native cursor has advanced.
// Restore native registers and flags on both edges of the gate.
[[gnu::naked]] inline void gateSchedulerDispatch() {
    __asm__ volatile(
        "pushfq\n\t"
        "pushq %rax\n\t pushq %rcx\n\t pushq %rdx\n\t pushq %rdi\n\t pushq %rsi\n\t"
        "pushq %r8\n\t pushq %r9\n\t pushq %r10\n\t pushq %r11\n\t"
        "movq 8(%r15), %rdi\n\t leaq 0x60(%r12), %rsi\n\t"
        "callq _surfaceSdmaCanDispatch\n\t testb %al, %al\n\t jz 1f\n\t"
        "popq %r11\n\t popq %r10\n\t popq %r9\n\t popq %r8\n\t"
        "popq %rsi\n\t popq %rdi\n\t popq %rdx\n\t popq %rcx\n\t popq %rax\n\t popfq\n\t"
        "movl (%r12), %ecx\n\t movl %ecx, 0x38(%r14)\n\t movq 0x80(%r15), %rax\n\t"
        "jmpq *_surfaceSdmaDispatchNext(%rip)\n\t"
        "1:\n\t"
        "popq %r11\n\t popq %r10\n\t popq %r9\n\t popq %r8\n\t"
        "popq %rsi\n\t popq %rdi\n\t popq %rdx\n\t popq %rcx\n\t popq %rax\n\t popfq\n\t"
        "movl $1, %eax\n\t"
        "jmpq *_surfaceSdmaDispatchDeferred(%rip)\n\t");
}

inline bool trackedChannel(const void *channel) {
    return channel && *static_cast<const mach_vm_address_t *>(channel) == nativeSdmaVtable &&
           callbacks.hasPending(channel);
}

inline void submit(void *channel, void *descriptor) {
    if (!ready() || !descriptor ||
        !trackedChannel(*reinterpret_cast<const void *const *>(static_cast<const UInt8 *>(channel) + 0xe8))) {
        originalSubmit(channel, descriptor);
        return;
    }

    Submission submission{current_thread(), channel, descriptor, nullptr};
    auto interruptState = IOSimpleLockLockDisableInterrupt(scopeLock);
    submission.next = activeSubmissions;
    activeSubmissions = &submission;
    IOSimpleLockUnlockEnableInterrupt(scopeLock, interruptState);

    originalSubmit(channel, descriptor);

    interruptState = IOSimpleLockLockDisableInterrupt(scopeLock);
    auto **entry = &activeSubmissions;
    while (*entry != &submission)
        entry = &(*entry)->next;
    *entry = submission.next;
    IOSimpleLockUnlockEnableInterrupt(scopeLock, interruptState);
}

inline void writeStamp(void *channel, void *eventQueue, UInt32 *stamp) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    originalWriteStamp(channel, eventQueue, stamp);
    if (!stamp || !ready() || caller != submitStampReturn)
        return;

    const auto thread = current_thread();
    const auto interruptState = IOSimpleLockLockDisableInterrupt(scopeLock);
    const void *descriptor = nullptr;
    for (auto *entry = activeSubmissions; entry; entry = entry->next) {
        if (entry->thread == thread) {
            if (entry->channel == channel)
                descriptor = entry->descriptor;
            break;
        }
    }
    IOSimpleLockUnlockEnableInterrupt(scopeLock, interruptState);
    if (descriptor)
        callbacks.descriptor(channel, descriptor, *stamp);
}

inline UInt32 commit(void *channel, void *submitInfo) {
    const auto caller = reinterpret_cast<mach_vm_address_t>(__builtin_return_address(0));
    if (ready() && channel && *static_cast<const mach_vm_address_t *>(channel) == nativeSdmaVtable)
        callbacks.submitted(channel, caller == commitReturn ? submitInfo : nullptr);
    return originalCommit(channel, submitInfo);
}

inline void timestampUpdated(void *channel) {
    if (ready() && trackedChannel(channel))
        callbacks.progress(channel);
    originalTimestampUpdated(channel);
    if (ready())
        callbacks.replayProgress(channel);
}

inline bool inImage(mach_vm_address_t address, mach_vm_address_t base, size_t size, size_t bytes) {
    return address >= base && address - base <= size && bytes <= size - (address - base);
}

template <size_t N>
bool matches(mach_vm_address_t address, mach_vm_address_t base, size_t size, const UInt8 (&bytes)[N]) {
    return inImage(address, base, size, N) && memcmp(reinterpret_cast<const void *>(address), bytes, N) == 0;
}

inline mach_vm_address_t sym(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size,
                             const char *symbol) {
    patcher.clearError();
    return patcher.solveSymbol(id, symbol, base, size, true);
}

// The prefixes through the longest Lilu trampoline instruction boundary are
// position independent. The timestamp branch begins after that boundary.
constexpr UInt8 SubmitEntry[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x81, 0xec, 0x18, 0x01, 0x00, 0x00, 0x49, 0x89, 0xf6, 0x48, 0x89, 0xfb
};
constexpr UInt8 SubmitStampCall[] = {
    0x48, 0x8d, 0x55, 0xd4, 0x89, 0x02, 0x89, 0x45, 0xc4, 0x48, 0x8b, 0x07, 0x31, 0xf6,
    0xff, 0x90, 0x50, 0x01, 0x00, 0x00
};
constexpr size_t SubmitStampOffset = 0x27;
constexpr UInt8 CommitEntry[] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x81, 0xec, 0x08, 0x02,
    0x00, 0x00, 0x49, 0x89, 0xf7, 0x49, 0x89, 0xfe, 0x8b, 0x5e, 0x18
};
constexpr UInt8 CommitCall[] = {
    0x89, 0x83, 0x80, 0x00, 0x00, 0x00, 0x48, 0x8b, 0x03, 0x48, 0x89, 0xdf, 0x4c, 0x89, 0xf6,
    0xff, 0x90, 0xf8, 0x02, 0x00, 0x00
};
constexpr size_t CommitCallOffset = 0x134;
constexpr UInt8 TimestampEntry[] = {
    0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xfb, 0x48, 0x83, 0xbf, 0xe0, 0x00,
    0x00, 0x00, 0xff, 0x74, 0x33, 0x48, 0x8b, 0x7b, 0x20
};
constexpr UInt8 StampEntry[] = {
    0x55, 0x48, 0x89, 0xe5, 0x53, 0x50, 0x48, 0x89, 0xd1, 0x48, 0x89, 0xf2, 0x48, 0x89,
    0xfb, 0x48, 0x8b, 0x47, 0x18, 0x48, 0x8b, 0xb8, 0x80, 0x03, 0x00, 0x00
};

template <typename T>
T field(const void *object, size_t offset) {
    T value;
    __builtin_memcpy(&value, static_cast<const UInt8 *>(object) + offset, sizeof(value));
    return value;
}

using BufferedDwords = UInt32 (*)(const void *);
inline BufferedDwords bufferedDwords;

// X5000's pool count excludes IBs already handed off to the scheduler.
// Keep the writer-admission and accelerator locks held by the caller,
// since submitCommandBuffer increments the producer before taking +0x48.
inline bool maintenanceDrained(const void *accelerator, const void *vmm, uint64_t generation) {
    const auto *pool = field<const void *>(vmm, 0x28);
    const auto *hardware = field<const void *>(vmm, 0x10);
    if (!pool || !hardware || field<const void *>(accelerator, 0x1a38) != hardware ||
        field<mach_vm_address_t>(pool, 0) != nativePoolVtable ||
        field<mach_vm_address_t>(hardware, 0) != nativeHardwareVtable ||
        field<const void *>(pool, 0x10) != accelerator || field<UInt32>(vmm, 0x3c) ||
        !field<const void *>(pool, 0x28) || bufferedDwords(pool))
        return false;

    const auto *channel = field<const void *>(pool, 0x20);
    const auto *ring = field<const void *>(vmm, 0x30);
    const auto *scheduler = field<const void *>(hardware, 0x20640);
    if (!channel || !ring || !scheduler || field<mach_vm_address_t>(ring, 0) != nativeSdmaVtable ||
        field<const void *>(channel, 0xe8) != ring || field<const void *>(channel, 0x5c8) != hardware ||
        field<const void *>(ring, 0x20) != hardware || field<const void *>(channel, 0x5d0) ||
        field<UInt8>(channel, 0x1a0) != 1)
        return false;

    const auto queueId = field<UInt64>(channel, 0x198);
    auto *lock = field<IOLock *>(scheduler, 0x48);
    auto *timestampLock = field<IOSimpleLock *>(scheduler, 0x40);
    if (queueId >= 128 || !lock || !timestampLock || !IOLockTryLock(lock))
        return false;

    const auto *queues = field<const UInt8 *>(scheduler, 0x68);
    const auto *queue = queues ? queues + queueId * 0x50 : nullptr;
    const auto *hwQueue = queue ? field<const void *>(queue, 0x28) : nullptr;
    bool drained = false;
    if (hwQueue && field<const void *>(hwQueue, 8) == ring && field<const void *>(queue, 0x20) &&
        field<const void *>(queue, 8) && !field<UInt8>(scheduler, 0x70) && !field<UInt8>(hwQueue, 0x72)) {
        const auto irq = IOSimpleLockLockDisableInterrupt(timestampLock);
        const auto producer = field<UInt32>(queue, 0x10);
        drained = field<UInt32>(queue, 0x14) == producer && field<UInt32>(queue, 0x18) == producer &&
            field<UInt32>(hwQueue, 0x68) == field<UInt32>(hwQueue, 0x6c) &&
            RenoirVm::hardwareResetEpoch.available() == generation;
        IOSimpleLockUnlockEnableInterrupt(timestampLock, irq);
    }
    IOLockUnlock(lock);
    return drained;
}

} // namespace Detail

// Configure once during probe initialization. The caller owns scopeLock and
// keeps it alive for all routed calls. Its lock is not held during callbacks.
inline bool configure(const Callbacks &callbacks, IOSimpleLock *scopeLock) {
    using namespace Detail;
    if (!scopeLock || !callbacks.hasPending || !callbacks.descriptor || !callbacks.submitted ||
        !callbacks.allowDispatch || !callbacks.progress || !callbacks.allowReplay || !callbacks.replayProgress ||
        !callbacks.allowTrial ||
        (__atomic_load_n(&state, __ATOMIC_ACQUIRE) & Configured))
        return false;
    Detail::callbacks = callbacks;
    Detail::scopeLock = scopeLock;
    __atomic_fetch_or(&state, Configured, __ATOMIC_RELEASE);
    return true;
}

inline bool ready() {
    return Detail::ready();
}

inline bool exclusiveDispatchReady() {
    return ready() && Detail::bufferedDwords && Detail::dispatchGateInstalled;
}

inline const char *exclusiveDispatchBlocker() {
    using namespace Detail;
    const auto routes = __atomic_load_n(&state, __ATOMIC_ACQUIRE);
    if (!(routes & Configured))
        return "sdma_configuration";
    if (!(routes & IOAcceleratorRoutes))
        return "sdma_fifo_stamp_route";
    if (!(routes & X5000Routes))
        return "sdma_x5000_routes";
    if (accelStampEntry != fifoStampEntry)
        return "sdma_stamp_binding";
    if (!bufferedDwords)
        return "sdma_drain_binding";
    return "sdma_dispatch_route";
}

inline bool maintenanceDrained(const void *accelerator, const void *vmm, uint64_t generation) {
    return exclusiveDispatchReady() && accelerator && vmm && generation &&
        Detail::maintenanceDrained(accelerator, vmm, generation);
}

inline void wakeDeferredDispatch(const void *accelerator) {
    using namespace Detail;
    if (!dispatchGateInstalled || !bufferedDwords)
        return;
    const auto *hardware = field<const void *>(accelerator, 0x1a38);
    if (!hardware || field<mach_vm_address_t>(hardware, 0) != nativeHardwareVtable)
        return;
    const auto *scheduler = field<const void *>(hardware, 0x20640);
    if (scheduler) {
        auto *source = OSDynamicCast(IOInterruptEventSource, field<OSObject *>(scheduler, 0x30));
        if (source && source->isEnabled() && source->getWorkLoop())
            source->interruptOccurred(nullptr, nullptr, 0);
    }
}

inline bool routeX5000(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size, bool enableDispatch) {
    using namespace Detail;
    static constexpr char SubmitSymbol[] = "__ZN30AMDRadeonX5000_AMDAccelChannel12submitBufferEP24IOAccelCommandDescriptor";
    static constexpr char CommitSymbol[] =
        "__ZN33AMDRadeonX5000_AMDGFX9SDMAChannel27commitIndirectCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO";
    static constexpr char CommitCallerSymbol[] =
        "__ZN27AMDRadeonX5000_AMDHWChannel19submitCommandBufferEP30AMD_SUBMIT_COMMAND_BUFFER_INFO";
    static constexpr char TimestampSymbol[] = "__ZN27AMDRadeonX5000_AMDHWChannel16timestampUpdatedEv";
    const auto submitAddress = sym(patcher, id, base, size, SubmitSymbol);
    const auto commitAddress = sym(patcher, id, base, size, CommitSymbol);
    const auto commitCaller = sym(patcher, id, base, size, CommitCallerSymbol);
    const auto timestampAddress = sym(patcher, id, base, size, TimestampSymbol);
    const auto sdmaTable = sym(patcher, id, base, size, "__ZTV33AMDRadeonX5000_AMDGFX9SDMAChannel");
    const auto accelTable = sym(patcher, id, base, size, "__ZTV30AMDRadeonX5000_AMDAccelChannel");
    const auto poolTable = sym(patcher, id, base, size, "__ZTV35AMDRadeonX5000_AMDCommandBufferPool");
    const auto hardwareTable = sym(patcher, id, base, size, "__ZTV30AMDRadeonX5000_AMDGFX9Hardware");
    const auto enqueue = sym(patcher, id, base, size,
        "__ZN29AMDRadeonX5000_AMDSWScheduler19submitCommandBufferEmP30AMD_SUBMIT_COMMAND_BUFFER_INFOP16AMD_BARRIER_INFO");
    const auto advance = sym(patcher, id, base, size,
        "__ZN29AMDRadeonX5000_AMDSWScheduler7advanceERNS_12HwChannelCtxE");
    const auto retire = sym(patcher, id, base, size,
        "__ZN29AMDRadeonX5000_AMDSWScheduler16timestampUpdatedEmPVKjPj");
    constexpr size_t AddressPoint = 2 * sizeof(mach_vm_address_t);
    constexpr size_t CommitSlot = AddressPoint + 0x2f8;
    constexpr size_t StampSlot = AddressPoint + 0x150;
    constexpr size_t BufferedDwordsSlot = AddressPoint + 0x140;
    constexpr size_t SchedulerSlot = AddressPoint + 0x3b8;
    constexpr UInt8 PoolCount[] = {
        0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x4f, 0x28, 0x48, 0x8b, 0x47, 0x58,
        0x8b, 0x57, 0x60, 0x48, 0xc1, 0xe2, 0x04, 0x48, 0x2b, 0x44, 0x11, 0x08,
        0x48, 0xc1, 0xe8, 0x02, 0x2b, 0x47, 0x64, 0x5d, 0xc3,
    };
    constexpr UInt8 SchedulerGetter[] = {0x55, 0x48, 0x89, 0xe5, 0x48, 0x8b, 0x87, 0x40, 0x06, 0x02, 0, 0x5d, 0xc3};
    constexpr UInt8 QueueFields[] = {
        0x4c, 0x8b, 0x77, 0x68, 0x48, 0x8d, 0x04, 0xb6, 0x48, 0xc1, 0xe0, 0x04,
        0x49, 0x83, 0x7c, 0x06, 0x08, 0, 0x0f, 0x84, 0xf3, 0, 0, 0, 0x49, 0x89, 0xd7,
        0x49, 0x01, 0xc6, 0x41, 0x8b, 0x46, 0x10, 0x41, 0x8b, 0x76, 0x18,
    };
    constexpr UInt8 QueueDispatch[] = {0x41, 0x8b, 0x4e, 0x14, 0xb8, 1, 0, 0, 0, 0x41, 0x39, 0x4e, 0x10};
    constexpr UInt8 QueueLock[] = {0x48, 0x8b, 0x7b, 0x48, 0xe8, 0x58, 0xe7, 0xc5, 0xfb, 0x49, 0x8b, 0x76, 0x28};
    constexpr UInt8 HardwareCursors[] = {0x41, 0x8b, 0x4f, 0x68, 0x41, 0x8b, 0x57, 0x6c};
    constexpr UInt8 DispatchSite[] = {0x41, 0x8b, 0x0c, 0x24, 0x41, 0x89, 0x4e, 0x38,
                                      0x49, 0x8b, 0x87, 0x80, 0, 0, 0};
    constexpr UInt8 DeferDispatch[] = {0x41, 0xc6, 0x47, 0x71, 0x01, 0x4c, 0x8b, 0x45, 0xb8,
                                        0x41, 0x01, 0xc5};
    constexpr UInt8 TimestampLock[] = {
        0x4c, 0x8b, 0x63, 0x40, 0x31, 0xff, 0xe8, 0xf2, 0xdf, 0xc5, 0xfb, 0x89, 0x85, 0xc4, 0xfe, 0xff, 0xff,
        0x4c, 0x89, 0xe7, 0xe8, 0xd0, 0xde, 0xc5, 0xfb,
    };
    constexpr UInt8 RetireCursors[] = {
        0x8b, 0x7c, 0xf0, 0x08, 0x4c, 0x8b, 0x44, 0xf0, 0x10, 0x41, 0x89, 0x38,
        0x8b, 0x7c, 0xf0, 0x18, 0x4c, 0x8b, 0x44, 0xf0, 0x20, 0x41, 0x89, 0x38,
    };
    constexpr UInt8 SubmitQueueOwner[] = {
        0x48, 0x8b, 0xbb, 0xc8, 0x05, 0, 0, 0x48, 0x8b, 0x07, 0xff, 0x90, 0xb8, 0x03, 0, 0,
        0x48, 0x8b, 0xb3, 0x98, 0x01, 0, 0, 0x48, 0x8d, 0x95, 0xc8, 0xfe, 0xff, 0xff,
        0x48, 0x89, 0xc7, 0x4c, 0x89, 0xf9, 0xe8, 0xb1, 0xfa, 0x04, 0,
    };
    constexpr UInt8 ScheduledChannel[] = {0x80, 0xbb, 0xa0, 1, 0, 0, 1, 0x75, 0x79};
    constexpr UInt8 WakePendingQueue[] = {0xc6, 0x46, 0x71, 1, 0x48, 0x8b, 0x7b, 0x30, 0x48, 0x8b, 0x07,
                                           0x31, 0xf6, 0x31, 0xd2, 0x31, 0xc9, 0xff, 0x90, 0xd8, 1, 0, 0};
    if (!matches(submitAddress, base, size, SubmitEntry) ||
        !matches(submitAddress + SubmitStampOffset, base, size, SubmitStampCall) ||
        !matches(commitAddress, base, size, CommitEntry) ||
        !matches(commitCaller + CommitCallOffset, base, size, CommitCall) ||
        !matches(timestampAddress, base, size, TimestampEntry) ||
        !inImage(sdmaTable, base, size, CommitSlot + sizeof(mach_vm_address_t)) ||
        !inImage(accelTable, base, size, StampSlot + sizeof(mach_vm_address_t)) ||
        *reinterpret_cast<const mach_vm_address_t *>(sdmaTable + CommitSlot) != commitAddress)
        return false;

    if (enqueue && advance && retire && enqueue == submitAddress + 0x51e + sizeof(SubmitQueueOwner) + 0x4fab1 &&
        inImage(poolTable, base, size, BufferedDwordsSlot + sizeof(mach_vm_address_t)) &&
        inImage(hardwareTable, base, size, SchedulerSlot + sizeof(mach_vm_address_t)) &&
        matches(submitAddress + 0x515, base, size, ScheduledChannel) &&
        matches(submitAddress + 0x51e, base, size, SubmitQueueOwner) &&
        matches(enqueue + 0x1e, base, size, QueueFields) && matches(enqueue + 0x105, base, size, QueueLock) &&
        matches(enqueue + 0x13e, base, size, WakePendingQueue) &&
        matches(advance + 0xb7, base, size, HardwareCursors) && matches(advance + 0x268, base, size, QueueDispatch) &&
        matches(retire + 0x53, base, size, TimestampLock) && matches(retire + 0xe8, base, size, RetireCursors)) {
        const auto poolCount = *reinterpret_cast<const mach_vm_address_t *>(poolTable + BufferedDwordsSlot);
        const auto schedulerGetter = *reinterpret_cast<const mach_vm_address_t *>(hardwareTable + SchedulerSlot);
        if (matches(poolCount, base, size, PoolCount) && matches(schedulerGetter, base, size, SchedulerGetter)) {
            nativePoolVtable = poolTable + AddressPoint;
            nativeHardwareVtable = hardwareTable + AddressPoint;
            bufferedDwords = reinterpret_cast<BufferedDwords>(poolCount);
        }
    }
    nativeSdmaVtable = sdmaTable + AddressPoint;
    accelStampEntry = *reinterpret_cast<const mach_vm_address_t *>(accelTable + StampSlot);
    submitStampReturn = submitAddress + SubmitStampOffset + sizeof(SubmitStampCall);
    commitReturn = commitCaller + CommitCallOffset + sizeof(CommitCall);
    KernelPatcher::RouteRequest routes[] = {
        {SubmitSymbol, submit, originalSubmit},
        {CommitSymbol, commit, originalCommit},
        {TimestampSymbol, timestampUpdated, originalTimestampUpdated},
    };
    if (!patcher.routeMultiple(id, routes, base, size))
        return false;
    const auto dispatch = advance + 0x399;
    const auto deferred = advance + 0x46f;
    if (enableDispatch && advance && matches(dispatch, base, size, DispatchSite) &&
        matches(deferred, base, size, DeferDispatch)) {
        surfaceSdmaDispatchNext = dispatch + sizeof(DispatchSite);
        surfaceSdmaDispatchDeferred = deferred;
        patcher.clearError();
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        const auto error = patcher.routeFunctionLong(dispatch, reinterpret_cast<mach_vm_address_t>(gateSchedulerDispatch));
#pragma clang diagnostic pop
        dispatchGateInstalled = !error && patcher.getError() == KernelPatcher::Error::NoError;
    }
    __atomic_fetch_or(&state, X5000Routes, __ATOMIC_RELEASE);
    return true;
}

inline bool routeIOAccelerator(KernelPatcher &patcher, size_t id, mach_vm_address_t base, size_t size) {
    using namespace Detail;
    static constexpr char StampSymbol[] = "__ZN19IOAccelFIFOChannel217writeStampCommandEP17IOAccelEventQueueP17vendevtCommandRec";
    const auto stampAddress = sym(patcher, id, base, size, StampSymbol);
    const auto fifoTable = sym(patcher, id, base, size, "__ZTV19IOAccelFIFOChannel2");
    constexpr size_t StampSlot = 2 * sizeof(mach_vm_address_t) + 0x150;
    if (!matches(stampAddress, base, size, StampEntry) ||
        !inImage(fifoTable, base, size, StampSlot + sizeof(mach_vm_address_t)) ||
        *reinterpret_cast<const mach_vm_address_t *>(fifoTable + StampSlot) != stampAddress)
        return false;

    fifoStampEntry = stampAddress;
    KernelPatcher::RouteRequest route{StampSymbol, writeStamp, originalWriteStamp};
    if (!patcher.routeMultiple(id, &route, 1, base, size))
        return false;
    __atomic_fetch_or(&state, IOAcceleratorRoutes, __ATOMIC_RELEASE);
    return true;
}

} // namespace RenoirSdmaHooks
