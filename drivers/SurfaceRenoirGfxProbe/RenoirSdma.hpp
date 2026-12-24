#pragma once

#include <stdint.h>

#include "VmInvalidation.hpp"

namespace RenoirSdma {

struct HubRequest {
    uint32_t requestRegister;
    uint32_t requestValue;
    uint32_t acknowledgeRegister;
    uint32_t expected;
    uint32_t rangeRegister[2];
    uint32_t rangeValue[2];
};

// The native invalidate-engine owner supplies this sample after ordering the
// request and before that engine can accept a replacement request. A channel
// stamp and an unbound ACK register read cannot supply this evidence.
struct OrderedAck {
    RenoirVm::Ticket ticket;
    const void *hardwareChannel;
    uint32_t hub;
    uint32_t requestRegister;
    uint32_t requestValue;
    uint32_t acknowledgeRegister;
    uint32_t acknowledgeValue;
    uint32_t rangeValue[2];
};

// The caller owns the register lane throughout these reads. Bracket the
// range and ACK with reads of the exact native request to reject torn data.
template <typename Read>
bool snapshotAck(RenoirVm::Ticket ticket, const void *channel, uint32_t hub, const HubRequest &request,
                 Read read, OrderedAck &sample) {
    const auto first = read(request.requestRegister);
    if (first == UINT32_MAX || first != request.requestValue)
        return false;
    const auto low = read(request.rangeRegister[0]);
    const auto high = read(request.rangeRegister[1]);
    const auto ack = read(request.acknowledgeRegister);
    if (low == UINT32_MAX || low != request.rangeValue[0] || high == UINT32_MAX || high != request.rangeValue[1] ||
        ack == UINT32_MAX || (ack & request.expected) != request.expected || read(request.requestRegister) != first)
        return false;
    sample = {ticket, channel, hub, request.requestRegister, first, request.acknowledgeRegister, ack, {low, high}};
    return true;
}

// Embed one record per pending native invalidate in the mapping owner's
// existing bounded storage. All calls, including consumption, are serialized
// with channel reset, replay and teardown by the owner. It advances the live
// epoch before any native reset can CPU-write the GPU's stamp word. The owner
// keeps the mapping and native inhibit alive until settlement or recovery.
// This record allocates nothing and never waits, releases or replays work.
class PendingInvalidate {
public:
    PendingInvalidate() = default;
    PendingInvalidate(const PendingInvalidate &) = delete;
    PendingInvalidate &operator=(const PendingInvalidate &) = delete;

    // Call after actual emission at AMDHWVMM::invalidateVM, before returning
    // the output range to its AMDCommandBufferPool. The sizing call has no
    // packet pointer. The supplied masks are the two native per-VMID masks.
    bool recordEmission(RenoirVm::Ticket request, const void *channel, const uint32_t *packet,
                        uint32_t dwords, const uint32_t *hubVmidMasks) {
        if (phase != Phase::Empty || !request.generation || !request.request || !channel ||
            !packet || (reinterpret_cast<uintptr_t>(packet) & 3) || !hubVmidMasks)
            return false;

        const bool gfxHub = hubVmidMasks[0] != 0;
        const bool mmHub = hubVmidMasks[1] != 0;
        if ((!gfxHub && !mmHub) || dwords != PacketDwords * (unsigned(gfxHub) + unsigned(mmHub)) ||
            (gfxHub && !decodeRequest(packet, hubVmidMasks[0], true, requests[0])) ||
            (mmHub && !decodeRequest(packet + (gfxHub ? PacketDwords : 0), hubVmidMasks[1], false, requests[1])))
            return false;

        ticket = request;
        hardware = channel;
        emittedStart = reinterpret_cast<uintptr_t>(packet);
        emittedDwords = dwords;
        awaitingHubs = unsigned(gfxHub) | (unsigned(mmHub) << 1);
        phase = Phase::Emitted;
        return true;
    }

    bool tracks(uint64_t epoch, const void *channel) const {
        return epoch && ticket.generation == epoch && channel == hardware &&
            phase != Phase::Empty && phase != Phase::Consumed;
    }

    const void *fencedChannel(uint64_t epoch) const {
        return matches(epoch, Phase::Submitted) && fenceReached ? hardware : nullptr;
    }

    // Call for the descriptor being consumed by AMDAccelChannel::submitBuffer,
    // with the stamp produced by its native writeStampCommand call. The pool
    // can submit a descriptor while reserving space for a later packet.
    bool bindDescriptor(uint64_t epoch, const void *accelChannel, const void *descriptor, uint32_t nativeStamp) {
        if (!matches(epoch, Phase::Emitted) || !accelChannel || !descriptor ||
            nativeField<const void *>(accelChannel, 0xe8) != hardware)
            return false;

        const auto cpu = nativeField<uintptr_t>(descriptor, 0x20);
        const auto gpu = nativeField<uint64_t>(descriptor, 0x18);
        const auto dwords = nativeField<uint32_t>(descriptor, 0x30);
        if (!gpu || (gpu & 3) || dwords > MaxIndirectDwords || !contains(cpu, dwords))
            return false;

        descriptorCpu = cpu;
        descriptorGpu = gpu;
        descriptorDwords = dwords;
        expectedStamp = nativeStamp;
        phase = Phase::Described;
        return true;
    }

    // Call before AMDGFX9SDMAChannel::commitIndirectCommandBuffer can publish
    // the ring's IB and trailing fence. The descriptor need not outlive its
    // submit callback. The hardware submission must match its copied fields.
    bool bindHardwareSubmission(uint64_t epoch, const void *channel, const void *submitInfo) {
        if (!matchesDispatch(epoch, channel, submitInfo) ||
            nativeField<uint32_t>(channel, 0x80) != expectedStamp)
            return false;

        const auto *word = nativeField<const volatile uint32_t *>(channel, 0xc0);
        // AMDHWChannel can use its software cache (+0x84) as a fallback.
        // Reject that fallback and any stamp already reached at bind time.
        if (!word ||
            (reinterpret_cast<uintptr_t>(word) & 3) ||
            reinterpret_cast<uintptr_t>(word) == reinterpret_cast<uintptr_t>(channel) + 0x84 ||
            reached(__atomic_load_n(word, __ATOMIC_ACQUIRE), expectedStamp))
            return false;

        writeback = word;
        channelIndex = nativeField<uint32_t>(channel, 0xc);
        phase = Phase::Submitted;
        return true;
    }

    bool matchesDispatch(uint64_t epoch, const void *channel, const void *submitInfo) const {
        if (!matches(epoch, Phase::Described) || channel != hardware || !submitInfo ||
            (nativeField<uint32_t>(submitInfo, 0) & 2) || !nativeField<uint32_t>(submitInfo, 0x14) ||
            nativeField<uint32_t>(submitInfo, 0x18) != expectedStamp ||
            nativeField<uint32_t>(submitInfo, 0x4c) != descriptorDwords ||
            nativeField<uint64_t>(submitInfo, 0x58) != descriptorGpu)
            return false;
        const auto cpu = nativeField<uintptr_t>(submitInfo, 0x50);
        return !cpu || cpu == descriptorCpu;
    }

    bool boundStamp(uint64_t epoch, RenoirVm::SdmaStamp &result) const {
        if (!matches(epoch, Phase::Submitted))
            return false;
        result = {ticket, channelIndex, expectedStamp};
        return true;
    }

    // Native timestampUpdated provides a progress callback. Read its actual
    // writeback source once while reset/teardown are serialized. No callback
    // should free a mapping or release the inhibit in interrupt context.
    bool observeFence(uint64_t epoch, const void *channel) {
        if (!matches(epoch, Phase::Submitted) || fenceReached || channel != hardware ||
            nativeField<const volatile uint32_t *>(channel, 0xc0) != writeback)
            return false;

        const uint32_t actual = __atomic_load_n(writeback, __ATOMIC_ACQUIRE);
        if (!reached(actual, expectedStamp))
            return false;

        observedStamp = actual;
        fenceReached = true;
        return true;
    }

    const HubRequest *pendingRequest(uint64_t epoch, uint32_t hub) const {
        if (!matches(epoch, Phase::Submitted) || hub >= 2 || !(awaitingHubs & (1u << hub)))
            return nullptr;
        return &requests[hub];
    }

    bool observeAck(uint64_t epoch, OrderedAck sample) {
        const auto *request = pendingRequest(epoch, sample.hub);
        if (!request || !(sample.ticket == ticket) || sample.hardwareChannel != hardware ||
            sample.requestRegister != request->requestRegister || sample.requestValue != request->requestValue ||
            sample.acknowledgeRegister != request->acknowledgeRegister || sample.acknowledgeValue == UINT32_MAX ||
            sample.rangeValue[0] != request->rangeValue[0] || sample.rangeValue[1] != request->rangeValue[1] ||
            (sample.acknowledgeValue & request->expected) != request->expected)
            return false;

        awaitingHubs &= ~(1u << sample.hub);
        return true;
    }

    bool takeCompletion(uint64_t epoch, RenoirVm::SdmaStamp &result) {
        if (!matches(epoch, Phase::Submitted) || !fenceReached || awaitingHubs)
            return false;

        result = {ticket, channelIndex, observedStamp};
        phase = Phase::Consumed;
        return true;
    }

private:
    enum class Phase { Empty, Emitted, Described, Submitted, Consumed };
    static constexpr uint32_t PacketDwords = 21;
    static constexpr uint32_t MaxIndirectDwords = 0xfffff;

    template <typename T>
    static T nativeField(const void *object, uintptr_t offset) {
        T value;
        __builtin_memcpy(&value, static_cast<const uint8_t *>(object) + offset, sizeof(value));
        return value;
    }

    static bool decodeRequest(const uint32_t *packet, uint32_t vmids, bool gfxHub, HubRequest &request) {
        constexpr uint32_t RegisterMask = 0x3ffff;
        constexpr uint32_t RegisterWrite = 0xf000000e;
        constexpr uint32_t RegisterRead = 0x00000008;
        constexpr uint32_t RegisterCompare = 0x30000008;
        constexpr uint32_t MmHubPadding = 0x00050000;
        constexpr uint32_t NativePollParameters = 0x0fff0004;
        const uint32_t requestRegister = packet[7] & RegisterMask;
        const uint32_t rangeLow = packet[1] & RegisterMask;
        const uint32_t rangeHigh = packet[4] & RegisterMask;
        const uint32_t acknowledgeAddress = packet[16];
        if (!requestRegister || !rangeLow || !rangeHigh || rangeLow == rangeHigh ||
            !acknowledgeAddress || (acknowledgeAddress & 3) ||
            (acknowledgeAddress >> 2) > RegisterMask || packet[0] != RegisterWrite ||
            packet[3] != RegisterWrite || packet[6] != RegisterWrite ||
            packet[15] != RegisterCompare || packet[20] != NativePollParameters ||
            vmids > 0xffff || (packet[8] & 0xffff) != vmids || packet[18] != vmids || packet[19] != vmids)
            return false;
        if (gfxHub) {
            if (packet[9] != RegisterRead || packet[10] != requestRegister << 2 ||
                packet[12] || packet[13] || packet[14] != NativePollParameters)
                return false;
        } else if (packet[9] != MmHubPadding) {
            return false;
        }

        request = {requestRegister, packet[8], acknowledgeAddress >> 2, vmids,
                   {rangeLow, rangeHigh}, {packet[2], packet[5]}};
        return true;
    }

    static bool reached(uint32_t actual, uint32_t expected) {
        return uint32_t(actual - expected) < (uint32_t{1} << 31);
    }

    bool contains(uintptr_t start, uint32_t dwords) const {
        if (!start || (start & 3) || dwords < emittedDwords || emittedStart < start)
            return false;
        return emittedStart - start <= uintptr_t(dwords - emittedDwords) * sizeof(uint32_t);
    }

    bool matches(uint64_t epoch, Phase expected) const {
        return phase == expected && ticket.generation == epoch;
    }

    Phase phase = Phase::Empty;
    RenoirVm::Ticket ticket{};
    HubRequest requests[2]{};
    const void *hardware = nullptr;
    uintptr_t emittedStart = 0;
    uintptr_t descriptorCpu = 0;
    uint64_t descriptorGpu = 0;
    const volatile uint32_t *writeback = nullptr;
    uint32_t emittedDwords = 0;
    uint32_t descriptorDwords = 0;
    uint32_t expectedStamp = 0;
    uint32_t observedStamp = 0;
    uint32_t channelIndex = 0;
    uint32_t awaitingHubs = 0;
    bool fenceReached = false;
};

} // namespace RenoirSdma
