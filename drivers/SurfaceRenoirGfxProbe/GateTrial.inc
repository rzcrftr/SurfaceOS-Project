// Invoked only from pinned native PowerPlay sites. The service request
// arms one transaction. It never sends from the IORegistry caller.
namespace GateTrial {
enum Phase : unsigned { Idle, Reserved1, Busy, Reserved3, CycleArmed, Allowed, Woke, Closed, Failed };
IOSimpleLock *barLock;
const volatile UInt32 *statusWord;
UInt64 quietTicket, mappingAtAllow, replyTick, longestAllowed, totalAllowed;
unsigned quietWindows, mappedWindows, changedWindows;
UInt64 dbOff, dbAwake, swStart;
unsigned windows, contextValid, admissionAtRequest, policyChecks;
unsigned phase, prior=4, post=4, enabledReply, disabledReply, restored, offSamples;
UInt64 generation, firstOff, lastOff, allowTick, wakeTick, ringBefore, ringAfter;
template<class T> T get(const T &x) { return __atomic_load_n(&x,__ATOMIC_ACQUIRE); }
template<class T,class U> void put(T &x,U v) { __atomic_store_n(&x,static_cast<T>(v),__ATOMIC_RELEASE); }
bool move(unsigned from,unsigned to) {
    return __atomic_compare_exchange_n(&phase,&from,to,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
const char *blocker() {
    if (!get(hiqRouted)) return "hiq";
    if (!barLock || !get(statusWord)) return "status";
    if (bootRestoreOnly || !queueOwnershipRequested || !get(queueOwnershipRouted)) return "queue";
    if (!get(clientWakeRouted) || !RenoirDmaUnwire::clientWakeBindingsReady()) return "client";
    if (!RenoirDmaUnwire::gateResourcesReady()) return "dma";
    if (!get(videoSubmitRouted) || !get(videoContextTable) || !videoDrained()) return "video";
    if (!get(powerPlayMailboxReady) || !get(ttlMailboxRoutesReady) || get(unsupportedMailboxWriter))
        return "mailbox";
    if (!get(ttlMailboxContext) || !verifiedTtlReplyBinding() || !RenoirMode2::nativeRecoveryBindingsReady())
        return "recovery";
    if (!get(mappingReleaseReady) || !nativeDisableGfxOff || !nativeEnableGfxOff ||
        !get(nativeMode2RoutesInstalled) || !get(nativeTtlServicesReady)) return "native";
    constexpr unsigned required=ProgramVmRoute|VmAckRoutes|GartAckRoute|WakeAcquireRoute|
        NativeWakeRoute|PowerPlayWakeRoute|(1u<<31)|0x38000|6;
    if ((get(installed)&required)!=required || (get(vmResetRoutes)&7)!=7) return "routes";
    const auto epoch=RenoirVm::hardwareResetEpoch.available();
    if (!verifiedRestore() || !epoch || !mappingsCurrent(epoch)) return "epoch";
    if (get(firstAllowChecks)!=63 || get(gc93Checks)!=RenoirGc93::Complete ||
        get(wakeRejected) || (get(wakePassed)&125)!=125 || get(cgpgRejected) ||
        get(mappingWakeFailed)) return "evidence";
    return nullptr;
}
void sample(unsigned state) {
    if (state || get(phase)!=Allowed) return;
    const auto now=mach_absolute_time();
    UInt64 empty=0;
    __atomic_compare_exchange_n(&firstOff,&empty,now,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    put(lastOff,now);
    __atomic_fetch_add(&offSamples,1u,__ATOMIC_RELAXED);
}
// Only access the always-on, read-only SMUIO mapping inside its lifetime.
// Stop observing before any native wake request, even if its reply fails.
#include "RtWindow.inc"
unsigned doorbell(bool before,void *ring,mach_vm_address_t caller,unsigned token) {
    if (get(phase)!=Allowed || get(swStart) || !barLock) return 0;
    const auto irq=IOSimpleLockLockDisableInterrupt(barLock);
    const auto ptr=get(statusWord);
    if (ptr && get(phase)==Allowed && !get(swStart) &&
        get(generation)==RenoirVm::hardwareResetEpoch.available()) {
        const auto state=RenoirWake::decode(*ptr);
        const auto now=mach_absolute_time();
        const auto window=get(windows);
        if (window && window<=64) {
            auto &w=rtWindows[window-1];
            ++(before ? w.beforeStates : w.afterStates)[unsigned(state)];
        }
        if (before) token=capture(get(windows),ring,caller,now,unsigned(state));
        else finish(get(windows),token,now,unsigned(state));
        if (before && state==RenoirWake::State::Off && !get(dbAwake)) {
            sample(0);
            put(dbOff,now);
        }
        if (state==RenoirWake::State::Awake && get(dbOff) && !get(dbAwake) && !get(swStart))
            put(dbAwake,now);
    }
    IOSimpleLockUnlockEnableInterrupt(barLock,irq);
    return token;
}
// Observe only a native Allow/Disallow pair. Never change firmware policy
// around a live MEC queue. A closed window is not proof of a gated interval.
bool context(void *smu) {
    const auto epoch=get(generation);
    const RenoirVm::RlcAccess access{epoch};
    return access.held && !gfxWakeRequired() && gc93ReadyForEnable(smu) &&
        epoch && epoch==RenoirVm::hardwareResetEpoch.available();
}
void observeStatus() {
    if (get(phase)!=Allowed || !barLock) return;
    const auto irq=IOSimpleLockLockDisableInterrupt(barLock);
    const auto ptr=get(statusWord);
    if (ptr && get(phase)==Allowed && !get(swStart) &&
        get(generation)==RenoirVm::hardwareResetEpoch.available())
        sample(unsigned(RenoirWake::decode(*ptr)));
    IOSimpleLockUnlockEnableInterrupt(barLock,irq);
}
// Early native Allow pairs end before an administrator can start a trace.
// Observe at most 64 pre-mapping wake entries. No mailbox or GC writes.
UInt64 earlyStart, earlyMax;
unsigned earlyFree, earlyNoHiq, earlySamples, earlyAwake, earlyOff, earlyDrained;
template<class Native>
UInt16 observeStartup(void *smu,UInt32 command,mach_vm_address_t caller,Native native) {
    if (command!=AllowGfxOff && command!=DisallowGfxOff && command!=PowerUpGfx)
        return native();
    const auto begin=__atomic_exchange_n(&earlyStart,UInt64{0},__ATOMIC_ACQ_REL);
    if (!smu || !caller || ml_at_interrupt_context() ||
        get(powerPlayMailboxThread)!=current_thread() || get(firstAllowChecks)!=63 ||
        get(hiqRouted)!=1 || RenoirVm::hardwareResetEpoch.available()!=1 ||
        get(mappingStarts) || get(earlySamples)>=64 || gfxWakeRequired() ||
        smu!=get(startupSmuOwner)) return native();
    if (command==AllowGfxOff && caller==allowReturn) {
        // Point observations under the native mailbox owner. Never
        // reserve the enable bit or make producers fail to collect data.
        const bool noHiq=!get(RenoirAdmission::outstanding[RenoirAdmission::Hiq]);
        const bool free=noHiq && !get(RenoirAdmission::state);
        const auto response=native();
        if (response==1 && !get(mappingStarts) && noHiq &&
            !get(RenoirAdmission::outstanding[RenoirAdmission::Hiq])) {
            put(earlyNoHiq,get(earlyNoHiq)+1);
            if (free && !get(RenoirAdmission::state)) put(earlyFree,get(earlyFree)+1);
        }
        if (response==1 && !get(mappingStarts)) put(earlyStart,mach_absolute_time());
        return response;
    }
    if (begin && command==DisallowGfxOff && caller==disallowReturn) {
        const auto end=mach_absolute_time();
        const auto ticket=hiqLifetime.proof(1);
        RenoirWake::State state=RenoirWake::State::Unavailable;
        const bool sampled=sampleDisabledOwner(smu,[&] {
            state=sampleWakeState(smu);
            return !get(mappingStarts) && RenoirVm::hardwareResetEpoch.available()==1;
        });
        if (sampled && end>=begin) {
            put(earlySamples,get(earlySamples)+1);
            if (state==RenoirWake::State::Awake) put(earlyAwake,get(earlyAwake)+1);
            if (state==RenoirWake::State::Off) put(earlyOff,get(earlyOff)+1);
            if (ticket && ticket==hiqLifetime.proof(1) && !get(RenoirAdmission::state))
                put(earlyDrained,get(earlyDrained)+1);
            if (end-begin>get(earlyMax)) put(earlyMax,end-begin);
        }
    }
    return native();
}
UInt16 send(void *smu,UInt32 command,mach_vm_address_t caller) {
    const auto native=[=] { return originalSend(smu,command); };
    const auto p=get(phase);
    if (p==Idle && !get(mappingStarts) && get(earlySamples)<64)
        return observeStartup(smu,command,caller,native);
    if (p!=CycleArmed && p!=Allowed && p!=Woke) return native();
    if (command!=AllowGfxOff && command!=DisallowGfxOff && command!=PowerUpGfx)
        return native();
    if (!smu || smu!=get(startupSmuOwner) || get(powerPlayMailboxThread)!=current_thread() ||
        ml_at_interrupt_context() || get(generation)!=RenoirVm::hardwareResetEpoch.available() ||
        gfxWakeRequired()) {
        put(phase,Failed);
        return native();
    }
    if (p==Allowed) {
        const auto irq=IOSimpleLockLockDisableInterrupt(barLock);
        put(swStart,mach_absolute_time());
        const auto number=get(windows);
        if (number && number<=64) sampleActivity(rtWindows[number-1].activityEnd);
        const auto index=get(windows);
        if (index && index<=64) rtWindows[index-1].headsAtEnd=get(rtHeads);
        IOSimpleLockUnlockEnableInterrupt(barLock,irq);
        if (command!=DisallowGfxOff || caller!=disallowReturn) {
            put(phase,Failed);
            return native();
        }
        // Measure from Allow reply to entry into the native wake path.
        // This bounds an opportunity, never residency.
        const auto start=get(replyTick), end=get(swStart);
        if (start && end>=start) {
            const auto elapsed=end-start;
            put(totalAllowed,get(totalAllowed)+elapsed);
            if (elapsed>get(longestAllowed)) put(longestAllowed,elapsed);
        }
        const bool remapped=get(mappingAtAllow)!=get(mappingStarts);
        if (remapped) put(changedWindows,get(changedWindows)+1);
        if (remapped || get(quietTicket)!=hiqLifetime.proof(get(generation)) ||
            get(RenoirAdmission::outstanding[RenoirAdmission::MappedDoorbell])) put(quietTicket,0);
        if (get(quietTicket)) put(quietWindows,get(quietWindows)+1);
        const auto before=sampleWakeState(smu);
        put(prior,before);
        sample(unsigned(before));
        put(ringBefore,get(realtimeTailWrites[PciDoorbell]));
        const auto result=native();
        put(wakeTick,mach_absolute_time());
        put(post,sampleWakeState(smu));
        const auto n=get(windows);
        if (n && n<=64) {
            auto &w=rtWindows[n-1];
            w.start=get(replyTick);
            w.cutoff=get(swStart);
            w.ticket=get(quietTicket);
            w.prior=unsigned(before);
            w.post=get(post);
        }
        move(Allowed,result==1 && get(post)==2 ? Woke : Failed);
        return result;
    }
    if (command!=AllowGfxOff || caller!=allowReturn) return native();
    // Read-only association with natural, physically drained intervals.
    // No lock or admission reservation spans an Apple mailbox call.
    const auto drained=hiqLifetime.proof(get(generation));
    if (!move(p,Busy)) return native();
    if (p==Woke) {
        put(ringAfter,get(realtimeTailWrites[PciDoorbell]));
        const bool ok=!get(mappingWakeFailed) && context(smu);
        put(restored,ok);
        if (!ok || get(offSamples) || get(windows)>=64) {
            put(phase,ok?Closed:Failed);
            return native();
        }
    } else {
        if (blocker()) { put(phase,Idle); return native(); }
        if (!context(smu)) { put(phase,Failed); return native(); }
        put(contextValid,1);
    }
    put(swStart,0); put(prior,4); put(post,4); put(restored,0);
    put(wakeTick,0); put(ringBefore,0); put(ringAfter,0);
    put(mappingAtAllow,get(mappingStarts));
    if (get(RenoirAdmission::outstanding[RenoirAdmission::MappedDoorbell]))
        put(mappedWindows,get(mappedWindows)+1);
    const bool quiet=drained && !get(RenoirAdmission::state) &&
        drained==hiqLifetime.proof(get(generation));
    put(quietTicket,quiet?drained:0);
    put(allowTick,mach_absolute_time());
    const auto result=native();
    put(replyTick,mach_absolute_time());
    if (get(mappingAtAllow)!=get(mappingStarts) || get(RenoirAdmission::state) || drained!=hiqLifetime.proof(get(generation)))
        put(quietTicket,0);
    const auto index=get(windows);
    if (index<64) {
        rtWindows[index].headsAtStart=get(rtHeads);
        sampleActivity(rtWindows[index].activityStart);
    }
    put(windows,index+1);
    put(phase,result==1?Allowed:Failed);
    return result;
}
}
