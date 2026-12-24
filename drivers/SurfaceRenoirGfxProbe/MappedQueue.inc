// Queue preparation publishes a doorbell independently of channel attachment.
// Native failure may recurse into completeQueue. The first and last callbacks
// observe the two ownership fields, under the binding lock. Never hold
// that lock over allocation, cleanup or a hardware operation.
RenoirAdmission::QueueOwnership mappedQueues;
// Transfer the producer's admission to the mapping set before publication.
// Per-callback ownership cannot cover direct writes by a client between calls.
// One lifetime for the entire set, including partial mappings, re-entry and
// epoch changes. This owns no wake reference and never blocks a producer.
// The lock serializes ownership transfers. A new lifetime invalidates
// interval evidence even when its final cleanup precedes Disallow.
unsigned long long mappingStarts, mappingEnds, firstMapping;
bool mappingSetOwned; // schedulerWritebackLock

bool (*originalPrepareUserQueue)(void *);
void (*originalCompleteUserQueue)(void *);

// Read inside serialized enable without taking a scheduler lock under
// PowerPlay. This is a veto only. It cannot establish hardware wake.
unsigned long long mappedEpoch=RenoirAdmission::QueueOwnership::Empty;
bool mappingsCurrent(unsigned long long epoch) {
    const auto publishedEpoch=__atomic_load_n(&mappedEpoch,__ATOMIC_ACQUIRE);
    return epoch && (publishedEpoch==RenoirAdmission::QueueOwnership::Empty || publishedEpoch==epoch);
}

bool queueMappingPresent(void *queue) {
    return schedulerField<UInt8>(queue, 0x118) || schedulerField<void *>(queue, 0xd0);
}

void beginQueueMapping(void *queue, unsigned long long epoch, bool preparing) {
    const auto irq = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    if (!mappingSetOwned) {
        RenoirAdmission::retainOutstanding(RenoirAdmission::MappedDoorbell);
        __atomic_fetch_add(&mappingStarts,1ULL,__ATOMIC_RELEASE);
        mappingSetOwned=true;
    }
    __atomic_store_n(&mappedEpoch,0ULL,__ATOMIC_RELEASE);
    // prepareQueue short-circuits at +0xd for a prepared queue.
    // Neither that success nor partial cleanup dates an existing mapping.
    mappedQueues.beginObserved(queue, epoch, [queue, preparing] {
        return preparing && !queueMappingPresent(queue);
    });
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, irq);
}

void finishQueueMapping(void *queue) {
    const auto irq = IOSimpleLockLockDisableInterrupt(schedulerWritebackLock);
    mappedQueues.finish(queue, [queue] {
        return queueMappingPresent(queue);
    });
    const auto epoch=mappedQueues.mappingEpoch();
    __atomic_store_n(&mappedEpoch,epoch,__ATOMIC_RELEASE);
    // Only the outermost native cleanup may return the final ownership.
    if (mappingSetOwned && epoch==RenoirAdmission::QueueOwnership::Empty) {
        mappingSetOwned=false;
        __atomic_fetch_add(&mappingEnds,1ULL,__ATOMIC_RELEASE);
        RenoirAdmission::releaseOutstanding(RenoirAdmission::MappedDoorbell);
    }
    IOSimpleLockUnlockEnableInterrupt(schedulerWritebackLock, irq);
}

bool prepareUserQueue(void *queue) {
    const RenoirAdmission::Producer preparing;
    const auto epoch=RenoirVm::hardwareResetEpoch.available();
    if (!preparing.ready() || !mappedQueueReady(queue))
        return false;
    beginQueueMapping(queue,epoch,true);
    // Fail before native publication if readiness spanned a reset.
    if (epoch!=RenoirVm::hardwareResetEpoch.available()) {
        finishQueueMapping(queue);
        return false;
    }
    noteFirst(firstMapping);
    const bool prepared = originalPrepareUserQueue(queue);
    finishQueueMapping(queue);
    return prepared;
}

void completeUserQueue(void *queue) {
    beginQueueMapping(queue,RenoirVm::hardwareResetEpoch.available(),false);
    originalCompleteUserQueue(queue);
    finishQueueMapping(queue);
}
