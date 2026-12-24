#pragma once
#include "GfxAdmission.hpp"
#include <stdint.h>

namespace RenoirAdmission {
// Mutations are serialized under schedulerWritebackLock, released over
// every native operation. A RUN_LIST has no completion packet. Keep one
// owner until the same channel retires a synchronous scheduler UNMAP.
class HiqLifetime {
    uint64_t serial=0, epoch=0, retired=0, ownerEpoch=0;
    const void *owner=nullptr; // identity only, never dereferenced
    unsigned depth=0;
    bool ambiguous=false;
public:
    uint64_t begin(const void *channel,uint64_t current) {
        __atomic_store_n(&retired,0,__ATOMIC_RELEASE);
        if (!owner) retainOutstanding(Hiq);
        if (current && ownerEpoch!=current && !depth) {
            owner=channel;
            ownerEpoch=current;
            ambiguous=false;
        } else if (!owner) owner=channel;
        if (owner!=channel) ambiguous=true;
        ++depth;
        ++serial; return depth==1 ? serial : 0;
    }
    bool finish(uint64_t id,uint64_t current,bool syncUnmap,uint32_t prior,
                uint32_t issued,uint32_t consumed,uint32_t physical) {
        if (!depth) return false;
        const bool alone=depth--==1;
        if (!alone || !id || id!=serial || ambiguous || !syncUnmap || !current ||
            current!=ownerEpoch || issued!=uint32_t(prior+1u) ||
            issued!=consumed || issued!=physical) return false;
        owner=nullptr;
        __atomic_store_n(&epoch,current,__ATOMIC_RELAXED);
        __atomic_store_n(&retired,id,__ATOMIC_RELEASE);
        releaseOutstanding(Hiq);
        return true;
    }
    // The very first SET_RESOURCES is synchronous and cannot be
    // retiring an older RUN_LIST. Never manufacture an UNMAP ticket.
    bool pristine() const { return !serial && !owner && !depth; }
    bool completeInitialSetup(const void *channel,uint64_t current,uint32_t prior,
                              uint32_t issued,uint32_t consumed,uint32_t physical) {
        if (serial!=1 || depth || ambiguous || owner!=channel || !channel ||
            current!=1 || ownerEpoch!=current || issued!=uint32_t(prior+1u) ||
            issued!=consumed || issued!=physical) return false;
        owner=nullptr;
        releaseOutstanding(Hiq);
        return true;
    }
    uint64_t proof(uint64_t current) const {
        const auto done=__atomic_load_n(&retired,__ATOMIC_ACQUIRE);
        return current && __atomic_load_n(&epoch,__ATOMIC_ACQUIRE)==current &&
            __atomic_load_n(&retired,__ATOMIC_ACQUIRE)==done ? done : 0;
    }
};
}
