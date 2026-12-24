#pragma once
#include <stdint.h>

// Diagnostic evidence only. The caller serializes all methods with the
// existing writeback lock. No operation owns a queue or affects admission.
namespace RenoirCompute {
struct Row {
    uint64_t bindings, publications, targets, callbacks, confirmed, missed;
    uint64_t serial, epoch, lifetime, sequence, observed, proofSerial;
    uint64_t proofEpoch, proofLifetime;
    uint32_t seed, proofSeed, logical, stamp;
    uint32_t first, target, before, after, consumed, latest, proofFirst, proofTarget;
};
static_assert(sizeof(Row)==160);
struct Report {
    uint64_t pinned, startupSeen, startupArgument, currentEpoch, currentLifetime;
    Row rows[32];
};
struct Identity {
    uint32_t channel,stamp;
    uintptr_t backing;
    bool same(Identity b) const {
        return backing && backing==b.backing && channel==b.channel && stamp==b.stamp;
    }
};
struct Slot {
    Identity entry;
    // Equality cookie only. No dereference and never copied to userspace.
    uintptr_t ledger;
    uint64_t armed;
};
struct Observer {
    Row rows[32];
    Slot slots[32];
    uint64_t published, completed;
    void attach(unsigned i,uint64_t serial,uint64_t epoch,uint64_t life,uint32_t seed) {
        if (i>=32) return;
        auto &r=rows[i];
        ++r.bindings; r.seed=seed;
        slots[i]={};
        r.serial=serial; r.epoch=epoch; r.lifetime=life;
    }
    void submit(unsigned i,uint64_t serial,uint64_t epoch,uint64_t life,
                uintptr_t ledger,uint32_t first,uint32_t target,Identity entry) {
        if (i>=32) return;
        auto &r=rows[i];
        auto &s=slots[i];
        s={};
        ++r.publications;
        __atomic_fetch_add(&published, uint64_t{1},__ATOMIC_RELAXED);
        if (!serial || !epoch || !life || !ledger || serial!=r.serial ||
            epoch!=r.epoch || life!=r.lifetime || target==first ||
            target-first>64 || !entry.backing || target==r.seed || target==UINT32_MAX) { ++r.missed; return; }
        ++r.targets;
        r.first=first; r.target=target;
        s={entry,ledger,++r.sequence};
    }
    void sample(unsigned i,uint64_t token,uint64_t serial,uint64_t epoch,uint64_t life,
                uintptr_t ledger,uint32_t first,uint32_t submitted,uint32_t prior,
                uint32_t before,uint32_t after,uint32_t consumer,uint32_t head,uint32_t tail,Identity entry,Identity finalEntry) {
        if (i>=32) return;
        auto &r=rows[i];
        auto &s=slots[i];
        ++r.callbacks;
        // A later publication, rebinding or reset makes this sample
        // inconclusive. Never borrow an earlier completion or seeded stamp.
        if (!s.entry.same(entry) || !entry.same(finalEntry) || !s.armed || s.armed!=token || s.armed!=r.sequence || s.ledger!=ledger ||
            !serial || serial!=r.serial || !epoch || epoch!=r.epoch ||
            !life || life!=r.lifetime || !submitted || submitted>64 ||
            first!=prior || first+submitted!=r.target || r.target!=tail ||
            r.target-r.first>submitted || before==UINT32_MAX ||
            before-first>submitted || after!=tail || head!=tail || consumer!=tail)
            return;
        r.observed=s.armed; s.armed=0;
        ++r.confirmed;
        r.proofEpoch=epoch; r.proofLifetime=life; r.proofSeed=r.seed;
        r.logical=entry.channel; r.stamp=entry.stamp;
        r.proofSerial=serial; r.proofFirst=first; r.proofTarget=tail;
        r.before=before; r.after=after; r.consumed=consumer; r.latest=head;
        __atomic_fetch_add(&completed,uint64_t{1},__ATOMIC_RELAXED);
    }
};
}
