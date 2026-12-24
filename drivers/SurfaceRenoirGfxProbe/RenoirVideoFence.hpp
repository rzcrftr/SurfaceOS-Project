#pragma once
#include <stdint.h>

namespace RenoirVideo {
// Serialized by the caller. Addresses identify a live callback, never
// references to follow after the channel or its mapping can disappear.
struct Ledger {
    using Word = const volatile uint32_t *;
    struct Channel {
        const void *channel;
        Word word;
        uint64_t generation, serial, scheduler;
        uint32_t stamp, count, codec;
        bool committing, observed;
    } entries[16]{};
    uint64_t sequence=0, issued=0, completed=0, invalidated=0;
    uint32_t pending=0, faults=0, resetting=0;
    static bool ahead(uint32_t value, uint32_t old) {
        return value!=old && uint32_t(value-old)<0x80000000u;
    }
    Channel *find(const void *channel) {
        for (auto &e:entries) if (e.channel==channel) return &e;
        return nullptr;
    }
    void discard(Channel &e) {
        pending-=e.count;
        invalidated+=e.count;
        e={};
        ++faults;
    }
    void retire(Channel &e) {
        if (!e.committing && e.observed) {
            completed+=e.count;
            pending-=e.count;
            e={};
        }
    }
    // A later stamp covers the previous FIFO prefix on this binding only.
    uint64_t begin(const void *channel, Word word, uint64_t epoch, uint32_t stamp, uint32_t before, unsigned codec=0, uint64_t scheduler=UINT64_MAX) {
        auto *e=channel ? find(channel) : nullptr;
        if (codec>1 || !channel || !word || !epoch || resetting || !ahead(stamp,before) ||
            (e && (e->committing || e->scheduler!=scheduler || e->codec!=codec || e->word!=word || e->generation!=epoch ||
                !ahead(stamp,e->stamp) || e->count==UINT32_MAX)) || pending==UINT32_MAX || sequence==UINT64_MAX) {
            if (e) discard(*e); else ++faults;
            return 0;
        }
        if (!e) e=find(nullptr);
        if (!e) { ++faults; return 0; }
        *e={channel,word,epoch,++sequence,scheduler,stamp,e->count+1,codec,true,false};
        ++issued;
        ++pending;
        return sequence;
    }
    void finish(const void *channel,uint64_t serial,uint64_t epoch,uint32_t returned) {
        auto *e=find(channel);
        if (!serial || !e || e->serial!=serial) return;
        if (e->generation!=epoch || !e->committing || e->stamp!=returned) { discard(*e); return; }
        e->committing=false;
        retire(*e);
    }
    void observe(const void *channel,Word word,uint64_t epoch,uint32_t stamp) {
        auto *e=find(channel);
        if (!e || !channel) return;
        if (!epoch || resetting || e->generation!=epoch || e->word!=word) { discard(*e); return; }
        if (stamp==e->stamp) { e->observed=true; retire(*e); }
    }
    void destroy(const void *channel) {
        if (channel) if (auto *e=find(channel)) discard(*e);
    }
    bool drained() const { return !pending && !faults && !resetting && completed==issued; }
};
}
