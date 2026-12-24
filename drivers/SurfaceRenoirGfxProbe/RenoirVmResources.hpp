#pragma once

#include <stdint.h>
#include <stddef.h>

#include "VmInvalidation.hpp"

namespace RenoirVm {

// The page-table deallocator consumes the six native GLK head words. Any
// linked elements remain allocator-owned. The old context record can be
// cleared by Apple's freeVmBlock after its head is moved here.
struct NativePageTableHead {
    uint64_t words[6];
};
static_assert(sizeof(NativePageTableHead) == 0x30);

using ReleaseBlock = void (*)(void *vmm, NativePageTableHead *);
using ReleaseVmid = void (*)(void *vmm, void *context);
using UnwireBacking = void (*)(void *backing);
using ObjectReference = void (*)(const void *);

struct GpuVaRange {
    uint64_t start;
    uint64_t size;

    bool valid() const { return size && start <= UINT64_MAX - (size - 1); }

    // mapVA uses an exclusive context limit. Avoid wrapping start+size.
    bool fits(uint64_t base, uint64_t limit) const {
        return size && start >= base && start < limit && size <= limit - start;
    }

    bool operator==(GpuVaRange other) const { return start == other.start && size == other.size; }

    bool overlaps(GpuVaRange other) const {
        return start <= other.start ? other.start - start < size : start - other.start < other.size;
    }
};

// Snapshot before exposing a retirement. Native settlement drops holds
// outside eventsLock, so the overlap test must not read a moving owner.
struct ContextReservation {
    const void *context = nullptr;
    GpuVaRange allocation{}, pages{};
    bool blocks(const void *target, GpuVaRange candidate) const {
        return target && context == target &&
            (!candidate.valid() || !pages.valid() || !allocation.valid() ||
             pages.overlaps(candidate) || allocation.overlaps(candidate));
    }
};

using ReleaseAddress = void (*)(void *allocator, GpuVaRange range);
using ReleaseScopedAddress = void (*)(void *allocator, GpuVaRange range, void *cookie);

struct DeferredBlock {
    void *vmm;
    ReleaseBlock release;
    NativePageTableHead head;
};

// Backing and VMIDs can be shared by several pending mappings. Only the
// last consumer discharges the deferred native operation.
class BackingRetirement {
public:
    BackingRetirement() = default;
    BackingRetirement(const BackingRetirement &) = delete;
    BackingRetirement &operator=(const BackingRetirement &) = delete;

    bool defer(void *memory, UnwireBacking unwire) {
        if (!users || backing != memory || !unwire || (deferred && deferred != unwire))
            return false;
        deferred = unwire;
        return true;
    }

private:
    friend class NativeResources;

    bool take(void *memory, ObjectReference retain, ObjectReference release) {
        if (!memory || changing || deferred ||
            (users && (backing != memory || releaseReference != release)) || users == SIZE_MAX)
            return false;
        if (!users) {
            changing = true;
            backing = memory;
            releaseReference = release;
            retain(backing);
            changing = false;
        }
        ++users;
        return true;
    }

    void drop() {
        if (--users)
            return;
        changing = true;
        if (deferred)
            deferred(backing);
        deferred = nullptr;
        releaseReference(backing);
        backing = nullptr;
        releaseReference = nullptr;
        changing = false;
    }

    void *backing = nullptr;
    size_t users = 0;
    ObjectReference releaseReference = nullptr;
    UnwireBacking deferred = nullptr;
    bool changing = false;
};

class ContextRetirement {
public:
    ContextRetirement() = default;
    ContextRetirement(const ContextRetirement &) = delete;
    ContextRetirement &operator=(const ContextRetirement &) = delete;

    bool defer(void *vmm, void *object, ReleaseVmid release) {
        if (!users || context != object || !vmm || !release ||
            (owner && owner != vmm) || (releaseVmid && releaseVmid != release))
            return false;
        owner = vmm;
        releaseVmid = release;
        return true;
    }

    // Native context close includes a VMID release. Prefer it if both
    // operations arrived independently while the context was held.
    bool deferClose(void *vmm, void *object, ReleaseVmid release) {
        if (!users || context != object || !vmm || !release ||
            (owner && owner != vmm) || (closeContext && closeContext != release))
            return false;
        owner = vmm;
        closeContext = release;
        return true;
    }

private:
    friend class NativeResources;

    bool take(void *object, ObjectReference retain, ObjectReference release) {
        if (!object || changing || releaseVmid || closeContext ||
            (users && (context != object || releaseReference != release)) || users == SIZE_MAX)
            return false;
        if (!users) {
            changing = true;
            context = object;
            releaseReference = release;
            retain(context);
            changing = false;
        }
        ++users;
        return true;
    }

    void drop() {
        if (--users)
            return;
        changing = true;
        if (closeContext)
            closeContext(owner, context);
        else if (releaseVmid)
            releaseVmid(owner, context);
        releaseVmid = nullptr;
        closeContext = nullptr;
        releaseReference(context);
        context = nullptr;
        owner = nullptr;
        releaseReference = nullptr;
        changing = false;
    }

    void *context = nullptr;
    void *owner = nullptr;
    size_t users = 0;
    ObjectReference releaseReference = nullptr;
    ReleaseVmid releaseVmid = nullptr;
    ReleaseVmid closeContext = nullptr;
    bool changing = false;
};

// Serialize with the native map, context and backing operations. Reserve
// block storage before unmap can enter Apple's void free callback. An unmap
// that cannot reserve all its potentially retired blocks cannot mutate PTEs.
// The enclosing owner keeps these records and the VMM allocator alive until
// settlement returns, including during callbacks that drop native objects.
class NativeResources {
public:
    NativeResources() = default;
    NativeResources(const NativeResources &) = delete;
    NativeResources &operator=(const NativeResources &) = delete;

    bool retain(const void *nativeMapping, void *nativeTask, void *vaAllocator, GpuVaRange range,
                void *nativeBacking, BackingRetirement &backingOwner,
                void *nativeContext, ContextRetirement *contextOwner, ObjectReference take, ObjectReference release,
                DeferredBlock *blockStorage, size_t blockCapacity) {
        if (held || changing || !nativeMapping || !nativeTask || !vaAllocator || !range.valid() || !take || !release ||
            (nativeContext && !contextOwner) || (!nativeContext && contextOwner) ||
            (blockCapacity && (!blockStorage || !nativeContext)))
            return false;
        changing = true;
        if (!backingOwner.take(nativeBacking, take, release)) {
            changing = false;
            return false;
        }
        if (contextOwner && !contextOwner->take(nativeContext, take, release)) {
            backingOwner.drop();
            changing = false;
            return false;
        }
        mapping = nativeMapping;
        task = nativeTask;
        allocator = vaAllocator;
        va = range;
        backing = &backingOwner;
        context = contextOwner;
        drop = release;
        blocks = blockStorage;
        capacity = blockCapacity;
        take(task);
        take(mapping);
        held = true;
        addressReserved = true;
        changing = false;
        return true;
    }

    bool ownsMapping(const void *object) const { return held && mapping == object; }
    const void *heldMapping() const { return held ? mapping : nullptr; }
    const void *heldTask() const { return held ? task : nullptr; }
    GpuVaRange heldRange() const { return held ? va : GpuVaRange{}; }
    bool hasHold() const { return held; }
    void *heldContext() const { return held && context ? context->context : nullptr; }
    bool ownsContext(const void *object) const {
        return object && heldContext() == object;
    }
    bool ownsRange(GpuVaRange range) const { return held && va == range; }
    bool ownsAddress(const void *owner, GpuVaRange range) const {
        return allocator == owner && ownsRange(range);
    }

    // Fixed VA assignment must also check pending reservations, since it
    // can install an address without going through the native allocator.
    bool reservesAddress(const void *owner, GpuVaRange candidate) const {
        return addressReserved && allocator == owner && candidate.valid() && va.overlaps(candidate);
    }

    bool deferAddress(const void *owner, GpuVaRange range, ReleaseAddress release) {
        if (!ownsAddress(owner, range) || !release || releaseScopedAddress ||
            (releaseAddress && releaseAddress != release))
            return false;
        releaseAddress = release;
        return true;
    }

    bool deferScopedAddress(const void *owner, GpuVaRange range, ReleaseScopedAddress release, void *cookie) {
        if (!ownsAddress(owner, range) || !release || !cookie || releaseAddress ||
            (releaseScopedAddress && (releaseScopedAddress != release || addressCookie != cookie)))
            return false;
        releaseScopedAddress = release;
        addressCookie = cookie;
        return true;
    }

    bool deferContext(void *vmm, void *object, ReleaseVmid release, bool close) {
        return ownsContext(object) &&
            (close ? context->deferClose(vmm, object, release) : context->defer(vmm, object, release));
    }

    bool reserveBlocks(DeferredBlock *storage, size_t count) {
        if (!held || !context || blocks || blockCount || !storage || !count)
            return false;
        blocks = storage;
        capacity = count;
        return true;
    }

    bool canDeferBlocks(size_t count) const { return held && context && count <= capacity - blockCount; }

    bool deferBlock(void *vmm, const NativePageTableHead &head, ReleaseBlock release) {
        if (!held || !context || !vmm || !release || blockCount == capacity)
            return false;
        blocks[blockCount++] = {vmm, release, head};
        return true;
    }

    // The enclosing transaction calls this after all consumers settled or
    // recovery discharged them. Native cleanup no longer matches the
    // retirement lease, while the reservation remains visible to admission
    // until the allocator release has returned.
    bool settle(Outcome outcome) {
        if (!held || (outcome == Outcome::Unchanged && (blockCount || releaseAddress || releaseScopedAddress)))
            return false;
        held = false;
        changing = true;
        for (size_t index = 0; index < blockCount; ++index)
            blocks[index].release(blocks[index].vmm, &blocks[index].head);
        if (releaseAddress)
            releaseAddress(allocator, va);
        else if (releaseScopedAddress)
            releaseScopedAddress(allocator, va, addressCookie);
        addressReserved = false;
        if (context)
            context->drop();
        backing->drop();
        drop(mapping);
        drop(task);
        blockCount = 0;
        releaseAddress = nullptr;
        releaseScopedAddress = nullptr;
        addressCookie = nullptr;
        changing = false;
        return true;
    }

private:
    const void *mapping = nullptr;
    void *task = nullptr;
    void *allocator = nullptr;
    GpuVaRange va{};
    BackingRetirement *backing = nullptr;
    ContextRetirement *context = nullptr;
    ObjectReference drop = nullptr;
    DeferredBlock *blocks = nullptr;
    size_t capacity = 0;
    size_t blockCount = 0;
    ReleaseAddress releaseAddress = nullptr;
    ReleaseScopedAddress releaseScopedAddress = nullptr;
    void *addressCookie = nullptr;
    bool held = false;
    bool addressReserved = false;
    bool changing = false;
};

} // namespace RenoirVm
