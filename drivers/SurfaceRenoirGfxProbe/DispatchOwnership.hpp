#pragma once
#include "GfxAdmission.hpp"

namespace RenoirAdmission {
// Only publish the physically witnessed prefix consumed by this ledger.
// Reject an ambiguous wrap or a changed binding even for the DMA observer.
inline unsigned confirmedCoverage(bool stable, unsigned witnessed, unsigned consumed) {
    if (!stable || consumed > 64 || witnessed > 64) return 0;
    return witnessed < consumed ? witnessed : consumed;
}

// Serialized by schedulerWritebackLock. The serial is never recycled when
// a native channel, context or writeback address is reused. Only changes
// to this channel invalidate a sample. No idle entry holds a wake reference.
// The table has static lifetime. A completion must remain tied to its
// physical binding even after the scheduler locks are dropped. Never retain
// a pointer into a native channel or acquire the scheduler lock under eventsLock.
struct BindingWitness {
    const unsigned long long *published = nullptr;
    unsigned long long serial = 0;
    bool valid() const {
        return published && serial && __atomic_load_n(published, __ATOMIC_ACQUIRE) == serial;
    }
    bool same(BindingWitness other) const {
        return published == other.published && serial == other.serial;
    }
};

// A neighbouring descriptor cannot certify an empty event array. Require
// one consistent physical binding across the entire FIFO prefix.
struct FifoPrefixProof {
    BindingWitness source{};
    bool accept(BindingWitness entry) {
        if (!entry.valid() || (source.serial && !source.same(entry))) return false;
        source = entry;
        return true;
    }
    bool valid() const { return source.valid(); }
};

class WritebackBindings {
    struct Slot {
        const void *channel;
        unsigned long long serial;
        unsigned depth;
    };
    Slot slots[128]{};
    unsigned long long published[128]{};
    void publish(Slot *s, unsigned long long value) {
        __atomic_store_n(&published[s - slots], value, __ATOMIC_RELEASE);
    }
    void invalidate() {
        if (invalid) return;
        invalid = true;
        for (auto &value : published) __atomic_store_n(&value, 0ull, __ATOMIC_RELEASE);
    }
    unsigned long long next = 0;
    bool invalid = false;
    Slot *lookup(const void *channel) {
        if (!channel || invalid) return nullptr;
        Slot *empty = nullptr;
        for (auto &s : slots) {
            if (s.channel == channel) return &s;
            if (!empty && !s.channel) empty = &s;
        }
        if (!empty || !++next) {
            invalidate();
            return nullptr;
        }
        *empty = {channel, next, 0};
        publish(empty, next);
        return empty;
    }
public:
    unsigned long long sample(const void *channel) {
        const auto *s = lookup(channel);
        return s && !s->depth ? s->serial : 0;
    }
    BindingWitness witness(const void *channel, unsigned long long serial) {
        const auto *s = lookup(channel);
        if (!s || s->depth || s->serial != serial) return {};
        return {&published[s - slots], serial};
    }
    void begin(const void *channel) {
        auto *s = lookup(channel);
        if (!s || !++s->depth || !++next) { invalidate(); return; }
        publish(s, 0);
        s->serial = next;
    }
    void finish(const void *channel) {
        auto *s = lookup(channel);
        if (!s || !s->depth) { invalidate(); return; }
        if (!--s->depth) publish(s, s->serial);
    }
    void destroy(const void *channel) {
        if (!channel) { invalidate(); return; }
        for (auto &s : slots) {
            if (s.channel != channel) continue;
            publish(&s, 0);
            if (s.depth) invalidate();
            s = {};
            return;
        }
    }
};

// Caller holds the scheduler lock followed by schedulerWritebackLock.
// A native channel has a 64-entry dispatch ledger. Keep only the newest
// cursor, since its physical completion also covers preceding entries.
struct CompletionIdentity {
    unsigned channel, logicalStamp;
    const volatile unsigned *logicalBacking;
};
class DispatchOwnership {
    // Value identities only. Never dereference a saved backing pointer.
    // Index by physical cursor so no shifting or allocation is needed.
    CompletionIdentity evidence[32][64]{};
    struct Pending {
        const void *context;
        const void *channel;
        const volatile void *writeback;
        unsigned long long generation, binding;
        unsigned target;
        const void *witnessLedger = nullptr;
        unsigned long long witnessLifetime = 0;
        unsigned remaining = 0;
        bool recorded = false;
    };
    Pending pending[32]{};
    bool unknown = false;
    void invalidate(unsigned reason) {
        __atomic_fetch_or(&cause,reason,__ATOMIC_RELAXED);
        if (!unknown) {
            unknown = true;
            retainOutstanding(Unresolved);
        }
    }
public:
    unsigned cause=0;
    void submitted(const void *context, const void *channel, const volatile void *writeback,
                   unsigned long long generation, unsigned long long binding, unsigned prior, unsigned cursor) {
        if (prior == cursor) return;
        if (!context || !channel || !writeback || !generation || !binding || cursor - prior > 64)
            return invalidate((!context?1u:0u)|(!channel?2u:0u)|(!writeback?4u:0u)|(!generation?8u:0u)|(!binding?16u:0u)|(cursor-prior>64?32u:0u));
        Pending *empty = nullptr;
        for (auto &p : pending) {
            // A detached entry remains charged. A replacement can reuse every
            // address, but must have a strictly newer binding serial.
            if (p.context == context && !p.generation) {
                if (binding <= p.binding) return invalidate(64);
                continue;
            }
            if (p.context == context) {
                if (p.channel != channel || p.generation != generation ||
                    p.writeback != writeback || binding != p.binding || p.target != prior)
                    return invalidate(128);
                p.binding = binding;
                p.target = cursor;
                p.witnessLedger = nullptr;
                p.remaining = 0;
                return;
            }
            if (!p.context && !empty) empty = &p;
        }
        if (!empty) return invalidate(256);
        retainOutstanding(Dispatch);
        *empty = {context, channel, writeback, generation, binding, cursor};
    }

    unsigned detached = 0;
    // Native attach can seed a replacement writeback with an old consumer
    // value. Even reuse of the same address does not prove continuity.
    void changingBinding(const void *channel) {
        for (auto &p : pending) {
            if (p.context && p.channel == channel && p.generation) {
                p.generation = 0;
                __atomic_fetch_add(&detached,1u,__ATOMIC_RELAXED);
            }
        }
    }

    // Under schedulerWritebackLock. The live X6000 callback supplies
    // both a physical VCN fence and the post-fanout native consumer.
    // Compare identities only. Never follow saved channel or ledger pointers.
    unsigned retireVideo(const void *channel,const volatile void *word,
                         unsigned long long epoch,unsigned long long serial,
                         unsigned stamp,unsigned submitted,unsigned consumed,unsigned physical) {
        if (!channel || !word || !epoch || !serial || stamp==~0u ||
            stamp!=submitted || stamp!=consumed || stamp!=physical) return 1;
        Pending *found=nullptr;
        for (auto &p:pending) {
            if (!p.context || p.channel!=channel) continue;
            if (found || !p.generation || p.generation!=epoch || p.binding!=serial ||
                p.writeback!=word || p.target!=stamp) return 2;
            found=&p;
        }
        if (!found) return 4;
        *found={};
        releaseOutstanding(Dispatch);
        return 0;
    }

    // A dispatch may arrive after the observer unlocks but before the
    // native timestamp handler locks. Native can consume the entire new
    // range. Accept only an independently advancing physical word and
    // exact native drain on the same binding. Never synthesize DMA records.
    bool drainedDuringCallback(const void *context,const void *channel,const volatile void *word,
                               unsigned long long epoch,unsigned long long serial,
                               unsigned first,unsigned captured,unsigned priorConsumer,
                               unsigned before,unsigned after,unsigned consumer,unsigned head,unsigned tail) {
        const auto n=tail-first;
        if (!context || !channel || !word || !serial || !epoch || n<=captured || n>64 ||
            head!=tail || after!=tail || consumer!=tail || priorConsumer!=first ||
            before==~0u || after==~0u || before-first>captured) return false;
        for (auto &p:pending) {
            if(p.context!=context || !p.generation) continue;
            if(p.generation!=epoch || p.binding!=serial || p.channel!=channel ||
               p.writeback!=word || p.target!=tail) return false;
            p={};
            releaseOutstanding(Dispatch);
            return true;
        }
        return false;
    }

    // Physical completion can precede native consumption. Retain only
    // proof of the exact target. Return a previously witnessed physical stamp
    // only when every outstanding ledger identity is unchanged.
    // Later observations must continue from the same consumer cursor.
    bool observe(const void *context, const void *channel, const volatile void *writeback,
                 unsigned long long generation, unsigned long long binding, const void *ledger,
                 unsigned long long lifetime, unsigned first, unsigned submitted,
                 unsigned witnessed, unsigned consumed, const CompletionIdentity *records = nullptr) {
        if (!context || !ledger || !lifetime || !generation || !binding || !submitted || submitted > 64 ||
            witnessed > submitted || consumed > submitted) return false;
        for (auto &p : pending) {
            if (p.context != context || !p.generation) continue;
            if (p.channel != channel || p.writeback != writeback || p.generation != generation ||
                p.binding != binding || p.target - first != submitted) return false;
            bool prior = p.witnessLedger == ledger && p.witnessLifetime == lifetime &&
                p.remaining == submitted;
            auto &saved = evidence[&p - pending];
            if (prior && p.recorded != (records != nullptr)) prior = false;
            for (unsigned i = 0; prior && records && i < submitted; ++i) {
                const auto &old = saved[(first + i) & 63];
                prior = old.channel == records[i].channel && old.logicalStamp == records[i].logicalStamp &&
                        old.logicalBacking == records[i].logicalBacking;
            }
            if (!prior && witnessed != submitted) {
                p.witnessLedger = nullptr;
                p.remaining = 0;
                return false;
            }
            if (consumed == submitted) {
                p = {};
                releaseOutstanding(Dispatch);
            } else {
                if (!prior && records)
                    for (unsigned i = consumed; i < submitted; ++i)
                        saved[(first + i) & 63] = records[i];
                p.recorded = records != nullptr;
                p.witnessLedger = ledger;
                p.witnessLifetime = lifetime;
                p.remaining = submitted - consumed;
            }
            return prior && records && consumed;
        }
        return false;
    }
};
}
