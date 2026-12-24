#pragma once

#include <stdint.h>

#include "GfxWakeSync.hpp"

namespace RenoirVm {

enum class Operation { Admit, Update, Retire };
enum class Outcome { Completed, Unchanged, RecoveredFailure };
enum class Path { Gart, Sdma };

struct Ticket {
    uint64_t generation;
    uint64_t request;

    bool operator==(Ticket other) const {
        return generation == other.generation && request == other.request;
    }
};

struct HubAck {
    Ticket ticket;
    uint32_t hub;
};

struct SdmaStamp {
    Ticket ticket;
    uint32_t channel;
    uint32_t stamp;
};

struct TranslationScope {
    uint32_t hubs;
    uint32_t consumers;
};

// Native recovery issues this only after stopping GPU access from the old
// generation and reconciling the affected translations, with restart blocked.
struct ReconciledReset {
    Ticket interrupted;
    uint64_t newGeneration;
    TranslationScope confirmed;
};

// Embed in the mapping owner and serialize all calls with its native lock.
// The adapter must serialize hardware evidence capture against channel reset
// and teardown as well. Tickets identify real submissions within that epoch.
// hold() reserves the VA and wires backing before any PTE changes. Only the
// native mapping owner calls settleReady(), after leaving interrupt context.
// Its settle() consumes the hold and publishes the outcome on success, or
// preserves ownership for a retry. RecoveredFailure fails dependent work.
template <typename Owner>
class Invalidation {
public:
    explicit Invalidation(Owner &owner) : owner(owner) {}
    Invalidation(const Invalidation &) = delete;
    Invalidation &operator=(const Invalidation &) = delete;

    bool begin(Operation requestedOperation, Path requestedPath, Ticket request) {
        if (phase != Phase::Idle || !request.generation || !request.request ||
            request.generation < ticket.generation ||
            (request.generation == ticket.generation && request.request <= ticket.request))
            return false;
        phase = Phase::Acquiring;
        if (!owner.hold(requestedOperation)) {
            phase = Phase::Idle;
            return false;
        }
        operation = requestedOperation;
        path = requestedPath;
        ticket = request;
        reconciledGeneration = 0;
        phase = Phase::Held;
        return true;
    }

    // Both native paths access GFXHUB. Verify wake while holding the inhibit
    // before PTE mutation. Keep it through completion or quiescent recovery.
    // Capture every consumer allowed to reach these translations in the old
    // epoch, including any direct queue that bypasses the software scheduler.
    bool start(Ticket request, TranslationScope requestedScope, RenoirWake::Result readiness) {
        if (phase != Phase::Held || !(request == ticket) || !requestedScope.hubs || !requestedScope.consumers ||
            readiness != RenoirWake::Result::Ready)
            return false;
        scope = requestedScope;
        pendingHubs = scope.hubs;
        stampReached = path == Path::Gart;
        phase = stampReached ? Phase::AwaitingCompletion : Phase::AwaitingStamp;
        return true;
    }

    // Bind under native channel serialization after verified packet emission.
    bool bindSdmaStamp(SdmaStamp expected) {
        if (!matches(expected.ticket, Path::Sdma, Phase::AwaitingStamp))
            return false;
        expectedStamp = expected;
        phase = Phase::AwaitingCompletion;
        return true;
    }

    // The adapter must establish that the ACK belongs to this request, under
    // the native invalidate-engine ownership and hardware ordering rules.
    // SDMA can supply this through a hardware completion path that proves
    // the packet's ACK check succeeded. A bare fence proves channel progress.
    bool acknowledge(HubAck ack) {
        if (phase != Phase::AwaitingCompletion || !(ack.ticket == ticket) || ack.hub >= 32)
            return false;
        const uint32_t bit = uint32_t{1} << ack.hub;
        if (!(pendingHubs & bit))
            return false;
        pendingHubs &= ~bit;
        if (!pendingHubs && stampReached)
            ready(Outcome::Completed);
        return true;
    }

    // Supply a hardware-observed stamp sampled in the same channel epoch.
    // Native wrapping comparison requires fewer than 2^31 outstanding stamps.
    bool observeStamp(SdmaStamp observed) {
        if (!matches(observed.ticket, Path::Sdma, Phase::AwaitingCompletion) ||
            stampReached || observed.channel != expectedStamp.channel ||
            uint32_t(observed.stamp - expectedStamp.stamp) >= (uint32_t{1} << 31))
            return false;
        stampReached = true;
        if (!pendingHubs)
            ready(Outcome::Completed);
        return true;
    }

    bool cancelUnchanged(Ticket request) {
        if (phase != Phase::Held || !(request == ticket))
            return false;
        ready(Outcome::Unchanged);
        return true;
    }

    // The native owner schedules bounded recovery outside its mapping lock.
    // A failed wait supplies no completion and leaves the hold in place.
    bool requireRecovery(Ticket request) {
        if (!(request == ticket) ||
            (phase != Phase::AwaitingCompletion && phase != Phase::AwaitingStamp &&
             !(phase == Phase::ReadyToSettle && outcome == Outcome::Completed)))
            return false;
        phase = Phase::Recovering;
        return true;
    }

    bool canFinishRecovery(ReconciledReset reset) const {
        return (phase == Phase::Recovering || phase == Phase::AwaitingCompletion || phase == Phase::AwaitingStamp ||
                (phase == Phase::ReadyToSettle && outcome != Outcome::Unchanged)) &&
            reset.interrupted == ticket && reset.newGeneration > ticket.generation &&
            reset.newGeneration > reconciledGeneration &&
            (reset.confirmed.hubs & scope.hubs) == scope.hubs &&
            (reset.confirmed.consumers & scope.consumers) == scope.consumers;
    }

    bool finishRecovery(ReconciledReset reset) {
        if (!canFinishRecovery(reset))
            return false;
        reconciledGeneration = reset.newGeneration;
        ready(Outcome::RecoveredFailure);
        return true;
    }

    bool readyToSettle() const { return phase == Phase::ReadyToSettle; }
    bool needsRecovery() const { return phase == Phase::Recovering; }

    bool readyToRetire(Ticket request, uint64_t liveGeneration) const {
        return operation == Operation::Retire && outcome != Outcome::Unchanged && canSettle(request, liveGeneration);
    }

    bool canSettle(Ticket request, uint64_t liveGeneration) const {
        return readyToSettle() && request == ticket && liveGeneration >= ticket.generation &&
            (outcome != Outcome::Completed || liveGeneration == ticket.generation) &&
            (outcome != Outcome::RecoveredFailure || liveGeneration == reconciledGeneration);
    }

    bool settleReady(Ticket request, uint64_t liveGeneration) {
        if (!canSettle(request, liveGeneration))
            return false;

        phase = Phase::Settling;
        const bool settled = owner.settle(operation, outcome);
        phase = settled ? Phase::Idle : Phase::ReadyToSettle;
        if (settled && liveGeneration > ticket.generation)
            ticket = {liveGeneration, 0};
        return settled;
    }

    bool pending() const { return phase != Phase::Idle; }

private:
    enum class Phase { Idle, Acquiring, Held, AwaitingStamp, AwaitingCompletion, Recovering, ReadyToSettle, Settling };

    bool matches(Ticket request, Path expectedPath, Phase expectedPhase) const {
        return phase == expectedPhase && path == expectedPath && ticket == request;
    }

    void ready(Outcome result) {
        outcome = result;
        phase = Phase::ReadyToSettle;
    }

    Owner &owner;
    Phase phase = Phase::Idle;
    Operation operation = Operation::Admit;
    Path path = Path::Gart;
    Ticket ticket{};
    TranslationScope scope{};
    Outcome outcome = Outcome::Unchanged;
    uint64_t reconciledGeneration = 0;
    uint32_t pendingHubs = 0;
    SdmaStamp expectedStamp{};
    bool stampReached = false;
};

} // namespace RenoirVm
