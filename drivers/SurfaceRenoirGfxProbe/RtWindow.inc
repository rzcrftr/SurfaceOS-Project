// Under barLock for publication. Only scalar state owned by the native
// invocation is sampled. Never chase GPU, doorbell or writeback pointers.
struct RtEvent {
    UInt64 tick, tail, returned;
    unsigned producer, previous, cachedHead, admission;
    unsigned details, after;
};
struct RtWindow {
    UInt64 start, cutoff, ticket, headsAtStart, headsAtEnd;
    unsigned count, prior, post, overflow;
    RtEvent events[16];
    UInt64 activityStart[8], activityEnd[8];
    UInt64 beforeStates[5],afterStates[5]; // includes truncated store brackets

};
static_assert(sizeof(RtEvent)==48 && sizeof(RtWindow)==1032);
RtWindow rtWindows[64];
mach_vm_address_t submitReturn;
UInt64 rtHeads;
UInt64 firstRing; // address comparison only, never exported
unsigned capture(unsigned n,void *ring,mach_vm_address_t caller,UInt64 now,unsigned state) {
    if (!n || n>64 || !ring || !get(submitReturn)) return 0;
    auto &w=rtWindows[n-1];
    if (w.count>=16) { if(w.overflow!=UINT32_MAX) ++w.overflow; return 0; }
    const auto slot=w.count++;
    if (!slot) firstRing=reinterpret_cast<UInt64>(ring);
    auto &e=w.events[slot];
    const auto bytes=static_cast<const unsigned char *>(ring);
    const unsigned shift=bytes[0xa0]&63;
    e.tick=now;
    e.tail=get(*reinterpret_cast<const UInt64 *>(bytes+0x58))<<shift;
    e.producer=get(*reinterpret_cast<const unsigned *>(bytes+0x54));
    e.previous=caller==get(submitReturn) ? get(*reinterpret_cast<const unsigned *>(bytes+0xd8)) : 0;
    e.cachedHead=get(*reinterpret_cast<const unsigned *>(bytes+0x50));
    e.admission=get(RenoirAdmission::state);
    e.details=state | (unsigned(caller==get(submitReturn))<<4) |
        (unsigned(firstRing==reinterpret_cast<UInt64>(ring))<<5) | (shift<<8);
    return (n<<8)|(slot+1);
}
void finish(unsigned n,unsigned token,UInt64 now,unsigned state) {
    const auto slot=token&255;
    if (!n || n>64 || (token>>8)!=n || !slot || slot>16) return;
    auto &e=rtWindows[n-1].events[slot-1];
    e.returned=now;
    e.after=state;
}
