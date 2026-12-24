#pragma once
#include <stdint.h>

// Single writer per slot, immutable after release. No ring or owner pointers.
// Index zero is the first writeTail hook, 1 and 2 the first two PG writes.
namespace RenoirStartup {
struct Event {
    uint64_t begin, end, epoch, endEpoch, advances, buffers, hiq, allow;
    uint32_t pinned, submit, access, shift, producer, previous, pg, reserved;
};
static_assert(sizeof(Event)==96);
// Only the numeric tail input and the native getHead result are exported.
// A later head with the same ring address is not a lifetime or fence proof.
struct Extra {
    uint64_t tailInput;
    uint32_t head, headAccess, adapterSize, maskBefore, maskAfter, family, callerMatched, reserved;
};
struct Record { Event event; Extra extra; };
struct Snapshot { Record slots[5]; };
static_assert(sizeof(Snapshot)==680);
struct Observer {
    struct Cell { unsigned state; Record row; };
    Cell cells[5];
    unsigned nextPg;
    unsigned reservePg() {
        unsigned n=__atomic_load_n(&nextPg,__ATOMIC_RELAXED);
        while (n<2) {
            if (__atomic_compare_exchange_n(&nextPg,&n,n+1,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))
                return n+1;
        }
        return 3;
    }
    void publish(unsigned index,const Event &event,Extra extra={}) {
        if (index>=5) return;
        auto &cell=cells[index];
        unsigned empty=0;
        if(!__atomic_compare_exchange_n(&cell.state,&empty,1u,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) return;
        cell.row={event,extra};
        __atomic_store_n(&cell.state,2u,__ATOMIC_RELEASE);
    }
    void snapshot(Snapshot &out) const {
        for(unsigned i=0;i<5;i++) {
            const auto &cell=cells[i];
            if(__atomic_load_n(&cell.state,__ATOMIC_ACQUIRE)==2) out.slots[i]=cell.row;
            else out.slots[i]={};
        }
    }
};
}
