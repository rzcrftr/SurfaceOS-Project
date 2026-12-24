#include "VmInvalidation.hpp"
#include "RenoirSdma.hpp"
#include "RenoirVmResources.hpp"
#include "RenoirResetEpoch.hpp"

#include <assert.h>

using namespace RenoirVm;
using RenoirWake::Result;

constexpr uint32_t graphics = 1u << 0;
constexpr uint32_t sdma = 1u << 1;
constexpr uint32_t media = 1u << 2;
constexpr uint32_t directQueues = 1u << 3;
constexpr TranslationScope gartScope{0b11, graphics | sdma | media | directQueues};

struct Mapping {
    bool wired = false;
    bool reserved = false;
    bool usable = false;
    bool refuseHold = false;
    bool refuseSettlement = false;
    unsigned outcomes = 0;
    Outcome outcome = Outcome::Unchanged;

    bool hold(Operation) {
        assert(!wired && !reserved);
        if (refuseHold)
            return false;
        wired = reserved = true;
        usable = false;
        return true;
    }

    bool settle(Operation operation, Outcome value) {
        assert(wired && reserved);
        if (refuseSettlement)
            return false;
        wired = reserved = false;
        outcome = value;
        usable = value == Outcome::Completed && operation != Operation::Retire;
        ++outcomes;
        return true;
    }

    void checkHeld() const { assert(wired && reserved && !usable); }
};

static void gartWakesBeforeMutation() {
    Mapping mapping;
    Invalidation<Mapping> vm(mapping);
    constexpr Ticket request{3, 1};
    mapping.refuseHold = true;
    assert(!vm.begin(Operation::Admit, Path::Gart, request));
    assert(!vm.pending());
    mapping.refuseHold = false;
    assert(vm.begin(Operation::Admit, Path::Gart, request));
    assert(!vm.start(request, gartScope, Result::TimedOut));
    mapping.checkHeld();
    assert(!vm.acknowledge({request, 0}));
    assert(vm.cancelUnchanged(request));
    assert(vm.settleReady(request, request.generation));
    assert(mapping.outcome == Outcome::Unchanged && !mapping.usable);
    assert(!vm.begin(Operation::Admit, Path::Gart, request));
}

static void gartRequiresEveryHub() {
    Mapping mapping;
    Invalidation<Mapping> vm(mapping);
    constexpr Ticket request{3, 2};
    assert(vm.begin(Operation::Admit, Path::Gart, request));
    assert(vm.start(request, {0b101, gartScope.consumers}, Result::Ready));
    assert(!vm.cancelUnchanged(request));
    assert(!vm.acknowledge({{2, 2}, 0}));
    assert(!vm.acknowledge({{3, 1}, 0}));
    assert(!vm.acknowledge({request, 1}));
    assert(!vm.acknowledge({request, 32}));
    assert(vm.acknowledge({request, 2}));
    assert(!vm.acknowledge({request, 2}));
    mapping.checkHeld();
    assert(vm.acknowledge({request, 0}));
    assert(!vm.acknowledge({request, 0}));
    assert(vm.settleReady(request, request.generation));
    assert(mapping.usable && mapping.outcomes == 1 && !vm.pending());
}

static void gartTimeoutPreservesRetirement() {
    Mapping mapping;
    Invalidation<Mapping> vm(mapping);
    constexpr Ticket request{3, 4};
    assert(vm.begin(Operation::Retire, Path::Gart, request));
    assert(vm.start(request, gartScope, Result::Ready));
    assert(vm.acknowledge({request, 0}));
    assert(vm.requireRecovery(request));
    assert(!vm.acknowledge({request, 1}));
    assert(!vm.finishRecovery({request, 3, gartScope}));
    assert(!vm.finishRecovery({{3, 3}, 4, gartScope}));
    assert(!vm.finishRecovery({request, 4, {gartScope.hubs, graphics}}));
    assert(!vm.finishRecovery({request, 4, {gartScope.hubs, graphics | sdma | media}}));
    assert(!vm.finishRecovery({request, 4, {0b10, gartScope.consumers}}));
    assert(!vm.begin(Operation::Admit, Path::Sdma, {3, 5}));
    mapping.checkHeld();
    assert(vm.finishRecovery({request, 4, gartScope}));
    assert(vm.readyToRetire(request, 4));
    assert(!vm.readyToRetire(request, 3));
    assert(!vm.readyToRetire(request, 5));
    assert(vm.settleReady(request, 4));
    assert(mapping.outcome == Outcome::RecoveredFailure && !mapping.usable);
    assert(!mapping.wired && !mapping.reserved && !vm.pending());
    assert(!vm.begin(Operation::Admit, Path::Gart, {3, 5}));
}

static void sdmaRequiresHardwareProgress() {
    Mapping mapping;
    Invalidation<Mapping> vm(mapping);
    constexpr Ticket request{8, 2};
    assert(vm.begin(Operation::Retire, Path::Sdma, request));
    assert(!vm.start(request, {0, gartScope.consumers}, Result::Ready));
    assert(!vm.start(request, {gartScope.hubs, 0}, Result::Ready));
    assert(!vm.start(request, gartScope, Result::RegisterUnavailable));
    assert(!vm.start(request, gartScope, Result::TimedOut));
    assert(vm.start(request, gartScope, Result::Ready));
    assert(!vm.observeStamp({request, 2, 1}));
    assert(!vm.acknowledge({request, 0}));
    assert(vm.bindSdmaStamp({request, 2, UINT32_MAX}));
    assert(!vm.bindSdmaStamp({request, 2, 0}));
    assert(!vm.observeStamp({{7, 2}, 2, UINT32_MAX}));
    assert(!vm.observeStamp({request, 3, UINT32_MAX}));
    assert(!vm.observeStamp({request, 2, UINT32_MAX - 1}));
    assert(!vm.observeStamp({request, 2, UINT32_MAX >> 1}));
    mapping.checkHeld();
    assert(vm.observeStamp({request, 2, 0}));
    assert(!vm.observeStamp({request, 2, 1}));
    mapping.checkHeld();
    assert(vm.acknowledge({request, 0}));
    mapping.checkHeld();
    assert(vm.acknowledge({request, 1}));
    assert(vm.readyToRetire(request, request.generation));
    assert(!vm.readyToRetire(request, request.generation + 1));
    assert(vm.settleReady(request, request.generation));
    assert(mapping.outcome == Outcome::Completed && !mapping.usable && !vm.pending());
}

static void sdmaResetRejectsStaleCompletion() {
    Mapping mapping;
    Invalidation<Mapping> vm(mapping);
    constexpr Ticket interrupted{8, 2};
    constexpr Ticket replay{9, 1};
    constexpr TranslationScope scope{0b01, graphics | sdma};
    assert(vm.begin(Operation::Update, Path::Sdma, interrupted));
    assert(vm.start(interrupted, scope, Result::Ready));
    assert(vm.requireRecovery(interrupted));
    mapping.checkHeld();
    assert(vm.finishRecovery({interrupted, 9, scope}));
    assert(vm.settleReady(interrupted, 9));
    assert(mapping.outcome == Outcome::RecoveredFailure && !mapping.usable);
    assert(vm.begin(Operation::Update, Path::Sdma, replay));
    assert(vm.start(replay, scope, Result::Ready));
    assert(vm.bindSdmaStamp({replay, 2, 12}));
    assert(!vm.observeStamp({interrupted, 2, 12}));
    assert(!vm.finishRecovery({interrupted, 9, scope}));
    mapping.checkHeld();
    assert(!vm.acknowledge({interrupted, 0}));
    assert(vm.acknowledge({replay, 0}));
    mapping.checkHeld();
    assert(vm.observeStamp({replay, 2, 12}));
    assert(vm.settleReady(replay, replay.generation));
    assert(mapping.usable && mapping.outcomes == 2);
}

static void externalResetSettlesWithoutPublishing() {
    Mapping mapping;
    Invalidation<Mapping> vm(mapping);
    constexpr Ticket request{12, 1};
    constexpr TranslationScope scope{0b10, graphics | sdma};
    assert(vm.begin(Operation::Admit, Path::Sdma, request));
    assert(vm.start(request, scope, Result::Ready));
    assert(vm.bindSdmaStamp({request, 1, 4}));
    assert(vm.finishRecovery({request, 13, scope}));
    assert(!vm.observeStamp({request, 1, 4}));
    assert(!vm.finishRecovery({request, 13, scope}));
    assert(vm.settleReady(request, 13));
    assert(mapping.outcome == Outcome::RecoveredFailure && mapping.outcomes == 1 && !mapping.usable);
}

struct ReentrantMapping {
    Invalidation<ReentrantMapping> *transaction = nullptr;

    bool hold(Operation) {
        assert(!transaction->begin(Operation::Admit, Path::Gart, {1, 2}));
        return true;
    }

    bool settle(Operation, Outcome) {
        assert(!transaction->begin(Operation::Admit, Path::Gart, {1, 2}));
        assert(!transaction->settleReady({1, 1}, 1));
        return true;
    }
};

static void callbacksCannotReusePendingTransaction() {
    ReentrantMapping mapping;
    Invalidation<ReentrantMapping> transaction(mapping);
    mapping.transaction = &transaction;
    assert(transaction.begin(Operation::Admit, Path::Gart, {1, 1}));
    assert(transaction.cancelUnchanged({1, 1}));
    assert(transaction.settleReady({1, 1}, 1));
    assert(!transaction.pending());
}

static void failedSettlementAndResetWhileAwaitingPublication() {
    Mapping mapping;
    Invalidation<Mapping> transaction(mapping);
    constexpr Ticket request{15, 1};
    assert(transaction.begin(Operation::Admit, Path::Gart, request));
    assert(transaction.start(request, gartScope, Result::Ready));
    assert(transaction.acknowledge({request, 0}));
    assert(transaction.acknowledge({request, 1}));
    assert(transaction.readyToSettle());
    mapping.checkHeld();
    mapping.refuseSettlement = true;
    assert(!transaction.settleReady(request, 15));
    assert(transaction.readyToSettle() && mapping.outcomes == 0);
    mapping.checkHeld();
    mapping.refuseSettlement = false;
    assert(!transaction.settleReady(request, 16));
    assert(transaction.finishRecovery({request, 16, gartScope}));
    assert(!transaction.settleReady(request, 17));
    assert(transaction.finishRecovery({request, 17, gartScope}));
    assert(transaction.settleReady(request, 17));
    assert(mapping.outcomes == 1 && mapping.outcome == Outcome::RecoveredFailure && !mapping.usable);
}

template <typename T>
static void storeField(uint8_t *object, size_t offset, T value) {
    __builtin_memcpy(object + offset, &value, sizeof(value));
}

static void sdmaMmHubOnlyNeedsCurrentOrderedAck() {
    RenoirSdma::PendingInvalidate pending;
    constexpr Ticket ticket{5, 1};
    constexpr uint32_t masks[] = {0, 2};
    uint32_t packet[21]{};
    packet[0] = packet[3] = packet[6] = 0xf000000e;
    packet[1] = 0x402;
    packet[2] = 0x123;
    packet[4] = 0x403;
    packet[5] = 0x456;
    packet[7] = 0x400;
    packet[8] = 0x440002;
    packet[9] = 0x00050000;
    packet[15] = 0x30000008;
    packet[16] = 0x401 << 2;
    packet[18] = packet[19] = masks[1];
    packet[20] = 0x0fff0004;

    uint8_t hardware[0xc8]{}, accel[0xf0]{}, descriptor[0x38]{}, submit[0x60]{};
    constexpr uint64_t gpuAddress = 0x1000;
    constexpr uint32_t stamp = 10, channelIndex = 2;
    uint32_t writeback = stamp - 1;
    storeField(hardware, 0xc, channelIndex);
    storeField(hardware, 0x80, stamp);
    storeField(hardware, 0xc0, &writeback);
    storeField(accel, 0xe8, &hardware[0]);
    storeField(descriptor, 0x18, gpuAddress);
    storeField(descriptor, 0x20, reinterpret_cast<uintptr_t>(packet));
    storeField(descriptor, 0x30, uint32_t{21});
    storeField(submit, 0x14, uint32_t{1});
    storeField(submit, 0x18, stamp);
    storeField(submit, 0x4c, uint32_t{21});
    storeField(submit, 0x50, reinterpret_cast<uintptr_t>(packet));
    storeField(submit, 0x58, gpuAddress);
    packet[3] = 0;
    assert(!pending.recordEmission(ticket, hardware, packet, 21, masks));
    packet[3] = packet[6];
    packet[9] = 0;
    assert(!pending.recordEmission(ticket, hardware, packet, 21, masks));
    packet[9] = 0x00050000;
    assert(pending.recordEmission(ticket, hardware, packet, 21, masks));
    assert(pending.tracks(ticket.generation, hardware));
    assert(!pending.tracks(ticket.generation + 1, hardware));
    assert(!pending.fencedChannel(ticket.generation));
    assert(pending.bindDescriptor(ticket.generation, accel, descriptor, stamp));
    assert(pending.bindHardwareSubmission(ticket.generation, hardware, submit));
    assert(!pending.pendingRequest(ticket.generation, 0));
    assert(pending.pendingRequest(ticket.generation, 1));
    writeback = stamp;
    assert(!pending.observeFence(ticket.generation + 1, hardware));
    assert(pending.observeFence(ticket.generation, hardware));
    assert(pending.fencedChannel(ticket.generation) == hardware);
    assert(!pending.fencedChannel(ticket.generation + 1));
    SdmaStamp completion{};
    assert(!pending.takeCompletion(ticket.generation, completion));
    RenoirSdma::OrderedAck sample{ticket, hardware, 1, 0x400, packet[8], 0x401, UINT32_MAX,
                                  {packet[2], packet[5]}};
    assert(!pending.observeAck(ticket.generation, sample));
    uint32_t registers[] = {packet[8], masks[1], packet[2], packet[5]};
    const auto &request = *pending.pendingRequest(ticket.generation, 1);
    const auto read = [&registers](uint32_t reg) { return registers[reg - 0x400]; };
    ++registers[3];
    assert(!RenoirSdma::snapshotAck(ticket, hardware, 1, request, read, sample));
    --registers[3];
    assert(RenoirSdma::snapshotAck(ticket, hardware, 1, request, read, sample));
    assert(!pending.observeAck(ticket.generation + 1, sample));
    assert(pending.observeAck(ticket.generation, sample));
    assert(pending.takeCompletion(ticket.generation, completion));
    assert(completion.ticket == ticket && completion.channel == channelIndex && completion.stamp == stamp);
    assert(!pending.takeCompletion(ticket.generation, completion));
    assert(!pending.tracks(ticket.generation, hardware));
}

struct RefCounts {
    unsigned retained = 0;
    unsigned deferred = 0;
};

static void retainReference(const void *object) {
    ++const_cast<RefCounts *>(static_cast<const RefCounts *>(object))->retained;
}

static void releaseReference(const void *object) {
    auto &count = const_cast<RefCounts *>(static_cast<const RefCounts *>(object))->retained;
    assert(count);
    --count;
}

static void sharedRetirementClosesAdmission() {
    RefCounts backing{}, context{}, mappingA{}, mappingB{}, mappingC{}, task{}, vmm{};
    BackingRetirement backingOwner;
    ContextRetirement contextOwner;
    NativeResources a, b, c;
    const auto retain = [&](NativeResources &resources, RefCounts &mapping) {
        const uint64_t address = &mapping == &mappingA ? 0 : &mapping == &mappingB ? 0x1000 : 0x2000;
        return resources.retain(&mapping, &task, &task, {address, 0x1000}, &backing, backingOwner, &context, &contextOwner,
                                retainReference, releaseReference, nullptr, 0);
    };
    assert(retain(a, mappingA) && retain(b, mappingB));
    assert(backing.retained == 1 && context.retained == 1 && task.retained == 2);
    assert(contextOwner.defer(&vmm, &context, [](void *, void *object) {
        auto &ref = *static_cast<RefCounts *>(object);
        assert(ref.retained == 1);
        ref.deferred += 10;
    }));
    assert(contextOwner.deferClose(&vmm, &context, [](void *, void *object) {
        auto &ref = *static_cast<RefCounts *>(object);
        assert(ref.retained == 1);
        ++ref.deferred;
    }));
    assert(!retain(c, mappingC));
    assert(backing.retained == 1 && context.retained == 1 && task.retained == 2);
    assert(backingOwner.defer(&backing, [](void *object) {
        auto &ref = *static_cast<RefCounts *>(object);
        assert(ref.retained == 1);
        ++ref.deferred;
    }));
    assert(!retain(c, mappingC));
    assert(a.settle(Outcome::Completed));
    assert(!a.settle(Outcome::Completed));
    assert(backing.retained == 1 && context.retained == 1 && task.retained == 1);
    assert(backing.deferred == 0 && context.deferred == 0);
    assert(b.settle(Outcome::RecoveredFailure));
    assert(backing.retained == 0 && context.retained == 0 && task.retained == 0);
    assert(backing.deferred == 1 && context.deferred == 1);
    assert(mappingA.retained == 0 && mappingB.retained == 0 && mappingC.retained == 0);
    assert(retain(c, mappingC));
    assert(c.settle(Outcome::Unchanged));
    assert(backing.deferred == 1 && context.deferred == 1);
}

static void retirementPreservesOriginalAllocatorRange() {
    NativeResources reservation;
    struct Allocator {
        NativeResources *lease;
        GpuVaRange released{};
    } allocator{&reservation};
    const auto release = [](void *owner, GpuVaRange range) {
        auto *allocator = static_cast<Allocator *>(owner);
        assert(allocator->lease->reservesAddress(owner, range));
        allocator->released = range;
    };
    RefCounts task{}, mapping{}, backing{};
    BackingRetirement backingOwner;
    constexpr GpuVaRange va{0x4000, 0x2000};
    assert(!reservation.retain(&mapping, &task, &allocator, {UINT64_MAX, 2}, &backing, backingOwner,
                               nullptr, nullptr, retainReference, releaseReference, nullptr, 0));
    assert(reservation.retain(&mapping, &task, &allocator, va, &backing, backingOwner,
                              nullptr, nullptr, retainReference, releaseReference, nullptr, 0));
    assert(reservation.ownsRange(va));
    assert(!reservation.ownsRange({va.start, va.size / 2}));
    assert(reservation.reservesAddress(&allocator, {0x5000, 0x2000}));
    assert(!reservation.reservesAddress(&allocator, {0x6000, 0x1000}));
    assert(!reservation.reservesAddress(&task, va));
    assert(!reservation.deferAddress(&allocator, {0x4000, 0x1000}, release));
    assert(reservation.deferAddress(&allocator, va, release));
    assert(!reservation.settle(Outcome::Unchanged));
    assert(reservation.settle(Outcome::Completed));
    assert(!reservation.ownsRange(va));
    assert(allocator.released == va);
    assert(!reservation.reservesAddress(&allocator, va));

    const auto scopedRelease = [](void *owner, GpuVaRange range, void *cookie) {
        auto &scoped = *static_cast<Allocator *>(cookie);
        assert(owner == cookie && scoped.lease->reservesAddress(owner, range));
        scoped.released = range;
    };
    allocator.released = {};
    assert(reservation.retain(&mapping, &task, &allocator, va, &backing, backingOwner,
                              nullptr, nullptr, retainReference, releaseReference, nullptr, 0));
    assert(reservation.deferScopedAddress(&allocator, va, scopedRelease, &allocator));
    assert(!reservation.deferAddress(&allocator, va, release));
    assert(!reservation.settle(Outcome::Unchanged));
    assert(reservation.settle(Outcome::Completed));
    assert(allocator.released == va);
    assert(!task.retained && !mapping.retained && !backing.retained);
}

static void nativeResetSealPreventsPublication() {
    ResetEpoch epoch;
    const auto initial = epoch.available();
    const auto engine = epoch.enter();
    assert(epoch.tryEnterExclusive() == 0 && epoch.activeGeneration() == engine);
    assert(!epoch.blocksRecoveryPublication());
    const auto channel = epoch.enter();
    assert(initial && initial < engine && engine < channel);
    assert(!epoch.available() && epoch.active() == 2);
    assert(!epoch.reconcile(engine));
    epoch.leave();
    epoch.seal();
    epoch.leave();
    assert(epoch.sealed() && !epoch.available() && !epoch.active());
    assert(!epoch.reconcile(channel));

    const auto recovery = epoch.tryEnterExclusive();
    assert(recovery > channel && epoch.active() == 1 && epoch.blocksRecoveryPublication());
    assert(!epoch.available() && !epoch.reconcile(channel));
    assert(!epoch.tryEnterReplayCompletion(recovery));
    assert(epoch.reconcile(recovery));
    assert(!epoch.sealed() && !epoch.available() && epoch.blocksRecoveryPublication());
    epoch.leaveExclusive();
    assert(epoch.available() == recovery && !epoch.blocksRecoveryPublication());

    assert(!epoch.tryEnterReplayCompletion(recovery));
    epoch.seal();
    assert(!epoch.tryEnterReplayCompletion(channel));
    assert(epoch.tryEnterReplayCompletion(recovery) == recovery);
    assert(epoch.activeGeneration() == recovery && epoch.blocksRecoveryPublication());
    epoch.leaveExclusive();
    assert(epoch.sealed() && !epoch.available());
    assert(epoch.tryEnterReplayCompletion(recovery) == recovery);
    assert(epoch.reconcile(recovery));
    epoch.leaveExclusive();
    assert(epoch.available() == recovery && !epoch.blocksRecoveryPublication());
}

int main() {
    int ctx = 0, other = 0;
    ContextReservation lease{&ctx, {0x1000,0x2000}, {0x1000,0x4000}};
    assert(lease.blocks(&ctx,{0x4000,0x1000}));
    assert(!lease.blocks(&ctx,{0x5000,0x1000}));
    assert(!lease.blocks(&other,{0x1000,0x1000}));
    lease.pages.size=0x1000;
    assert(lease.blocks(&ctx,{0x2000,0x1000}));
    lease.pages={};
    assert(lease.blocks(&ctx,{0x5000,0x1000}));
    const GpuVaRange exact{0x400003000ULL, 4096};
    assert(exact.fits(0x400000000ULL, 0x400004000ULL));
    assert(!exact.fits(0x400003001ULL, 0x400004000ULL));
    assert(!exact.fits(0, 0x400003fffULL));
    assert(!(GpuVaRange{UINT64_MAX-4095, 4096}.fits(0, UINT64_MAX)));
    assert(!(GpuVaRange{0x1000, 0}.fits(0, 0x2000)));
    gartWakesBeforeMutation();
    gartRequiresEveryHub();
    gartTimeoutPreservesRetirement();
    sdmaRequiresHardwareProgress();
    sdmaResetRejectsStaleCompletion();
    externalResetSettlesWithoutPublishing();
    callbacksCannotReusePendingTransaction();
    failedSettlementAndResetWhileAwaitingPublication();
    sdmaMmHubOnlyNeedsCurrentOrderedAck();
    sharedRetirementClosesAdmission();
    retirementPreservesOriginalAllocatorRange();
    nativeResetSealPreventsPublication();
    return 0;
}
