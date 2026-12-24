#pragma once

#include <stdint.h>
#include <stddef.h>

namespace RenoirMappingTrace {

enum class Kind : uint32_t {
    MapBegin = 1,
    MapEnd,
    Commit,
    ReleaseBegin,
    ReleaseEnd,
    PteUpdate,
    VmidAssign,
    VmidRelease,
    Fence,
};

enum class State : uint32_t { Pending, Mapped, Retiring, Retired, Failed };

constexpr uint32_t UnknownVmid = UINT32_MAX;
constexpr size_t EventCapacity = 2048;
constexpr size_t MappingCapacity = 512;
constexpr size_t BindingCapacity = 128;

struct Event {
    uint64_t sequence;
    uint64_t tick;
    uint64_t allocation;
    uint64_t context;
    uint64_t backing;
    uint64_t mapping;
    uint64_t channel;
    uint64_t gpuVa;
    uint64_t size;
    uint64_t offset;
    uint64_t submitted;
    uint64_t completed;
    uint64_t consumer;
    uint32_t kind;
    uint32_t vmid0;
    uint32_t vmid1;
    uint32_t flags;
    uint32_t result;
    uint32_t aux;
};

struct SnapshotStats {
    uint64_t firstSequence;
    uint64_t lastSequence;
    uint64_t overwritten;
    uint64_t untrackedAllocations;
    uint32_t activeMappings;
};

// The caller serializes every method. The kernel adapter uses one short
// IOSimpleLock critical section; native GPU calls never run under this lock.
// This recorder observes transitions and never changes mapping decisions.
class Recorder {
public:
    Recorder() = default;
    Recorder(const Recorder &) = delete;
    Recorder &operator=(const Recorder &) = delete;

    uint64_t mapBegin(uint64_t tick, const void *context, const void *backing,
                      uint64_t gpuVa, uint64_t offset, uint64_t size, uint32_t flags,
                      uint32_t vmid0, uint32_t vmid1) {
        const uint64_t id = nextAllocation++;
        Mapping *slot = reusableSlot();
        uint32_t overlap = 0;
        if (size && gpuVa <= UINT64_MAX - (size - 1)) {
            for (auto &entry : mappings) {
                if (!entry.occupied || entry.state == State::Retired || entry.state == State::Failed ||
                    entry.context != reinterpret_cast<uintptr_t>(context))
                    continue;
                if (overlaps(gpuVa, size, entry.gpuVa, entry.size) && overlap != UINT32_MAX)
                    ++overlap;
            }
        }
        if (slot) {
            *slot = {};
            slot->occupied = true;
            slot->id = id;
            slot->context = reinterpret_cast<uintptr_t>(context);
            slot->backing = reinterpret_cast<uintptr_t>(backing);
            slot->gpuVa = gpuVa;
            slot->offset = offset;
            slot->size = size;
            slot->flags = flags;
            slot->vmid0 = vmid0;
            slot->vmid1 = vmid1;
            slot->state = State::Pending;
        } else {
            ++untrackedAllocations;
        }
        Event e = event(Kind::MapBegin, tick, id, context, backing, nullptr,
                        gpuVa, size, offset, vmid0, vmid1, flags);
        e.aux = overlap;
        push(e);
        return id;
    }

    void mapEnd(uint64_t tick, uint64_t id, bool result, uint32_t vmid0, uint32_t vmid1) {
        Mapping *entry = byId(id);
        Event e = event(Kind::MapEnd, tick, id, entry ? ptr(entry->context) : nullptr,
                        entry ? ptr(entry->backing) : nullptr, nullptr,
                        entry ? entry->gpuVa : 0, entry ? entry->size : 0,
                        entry ? entry->offset : 0, vmid0, vmid1,
                        entry ? entry->flags : 0);
        e.result = result ? 1 : 0;
        if (entry) {
            entry->vmid0 = vmid0;
            entry->vmid1 = vmid1;
            entry->releaseConfirmed = false;
            entry->fenceSeen = false;
            entry->state = result ? State::Mapped : State::Failed;
            for (auto &binding : bindings) {
                if (!binding.occupied || binding.context != entry->context)
                    continue;
                if (binding.vmid == vmid0 || binding.vmid == vmid1) {
                    entry->channel = binding.channel;
                    break;
                }
            }
        }
        push(e);
    }

    uint64_t commit(uint64_t tick, const void *context, const void *mapping,
                    uint64_t gpuVa, uint64_t size, bool result,
                    uint32_t vmid0, uint32_t vmid1) {
        Mapping *entry = find(context, gpuVa, size, nullptr);
        const uint64_t id = entry ? entry->id : 0;
        Event e = event(Kind::Commit, tick, id, context,
                        entry ? ptr(entry->backing) : nullptr, mapping,
                        gpuVa, size, entry ? entry->offset : 0, vmid0, vmid1,
                        entry ? entry->flags : 0);
        e.result = result ? 1 : 0;
        if (entry && mapping)
            entry->mapping = reinterpret_cast<uintptr_t>(mapping);
        if (entry) {
            entry->vmid0 = vmid0;
            entry->vmid1 = vmid1;
        }
        push(e);
        return id;
    }

    uint64_t releaseBegin(uint64_t tick, const void *context, const void *mapping,
                          uint64_t gpuVa, uint64_t size, uint32_t vmid0, uint32_t vmid1) {
        Mapping *entry = findMapping(context, mapping, gpuVa, size);
        const uint64_t id = entry ? entry->id : 0;
        Event e = event(Kind::ReleaseBegin, tick, id, context,
                        entry ? ptr(entry->backing) : nullptr, mapping,
                        gpuVa, size, entry ? entry->offset : 0, vmid0, vmid1,
                        entry ? entry->flags : 0);
        if (entry) {
            entry->state = State::Retiring;
            e.channel = entry->channel;
            e.submitted = entry->submitted;
            e.completed = entry->completed;
            e.consumer = entry->consumer;
            e.aux = static_cast<uint32_t>(entry->submitted - entry->consumer);
        }
        push(e);
        return id;
    }

    void releaseEnd(uint64_t tick, uint64_t id, bool result, uint32_t pteCompletion,
                    uint32_t vmid0, uint32_t vmid1) {
        Mapping *entry = byId(id);
        Event e = event(Kind::ReleaseEnd, tick, id,
                        entry ? ptr(entry->context) : nullptr,
                        entry ? ptr(entry->backing) : nullptr,
                        entry ? ptr(entry->mapping) : nullptr,
                        entry ? entry->gpuVa : 0, entry ? entry->size : 0,
                        entry ? entry->offset : 0, vmid0, vmid1,
                        entry ? entry->flags : 0);
        e.result = result ? 1 : 0;
        e.aux = pteCompletion;
        if (entry) {
            entry->vmid0 = vmid0;
            entry->vmid1 = vmid1;
            entry->releaseConfirmed = result && pteCompletion == 2;
            e.channel = entry->channel;
            e.submitted = entry->submitted;
            e.completed = entry->completed;
            e.consumer = entry->consumer;
            entry->state = entry->releaseConfirmed &&
                (!entry->channel || (entry->fenceSeen && cursorReached(entry->consumer, entry->submitted))) ?
                State::Retired : State::Retiring;
        }
        push(e);
    }

    void pteUpdate(uint64_t tick, const void *context, const void *mapping,
                   uint64_t gpuVa, uint64_t size, uint32_t operation,
                   uint32_t completion, uint32_t batches, bool result,
                   uint32_t vmid0, uint32_t vmid1) {
        Mapping *entry = findMapping(context, mapping, gpuVa, size);
        Event e = event(Kind::PteUpdate, tick, entry ? entry->id : 0,
                        context, entry ? ptr(entry->backing) : nullptr, mapping,
                        gpuVa, size, entry ? entry->offset : 0, vmid0, vmid1,
                        entry ? entry->flags : 0);
        e.result = result ? 1 : 0;
        e.aux = (operation & 0xffffu) | ((completion & 0xffu) << 16) | ((batches & 0xffu) << 24);
        push(e);
    }

    void vmidAssign(uint64_t tick, const void *context, const void *channel,
                    uint32_t vmid, uint32_t vmid0, uint32_t vmid1, bool result) {
        if (result && vmid != UnknownVmid) {
            Binding *binding = bindingFor(context, channel, true);
            if (binding) {
                binding->vmid = vmid;
                binding->vmid0 = vmid0;
                binding->vmid1 = vmid1;
                for (auto &entry : mappings) {
                    if (!entry.occupied || entry.context != reinterpret_cast<uintptr_t>(context) ||
                        entry.state == State::Retired || entry.state == State::Failed)
                        continue;
                    if (vmid == entry.vmid0 || vmid == entry.vmid1)
                        entry.channel = reinterpret_cast<uintptr_t>(channel);
                }
            }
        }
        Event e = event(Kind::VmidAssign, tick, 0, context, nullptr, nullptr,
                        0, 0, 0, vmid0, vmid1, 0);
        e.channel = reinterpret_cast<uintptr_t>(channel);
        e.result = result ? 1 : 0;
        e.aux = vmid;
        push(e);
    }

    void vmidRelease(uint64_t tick, const void *context, uint32_t vmid0, uint32_t vmid1) {
        for (auto &binding : bindings) {
            if (binding.occupied && binding.context == reinterpret_cast<uintptr_t>(context))
                binding.occupied = false;
        }
        Event e = event(Kind::VmidRelease, tick, 0, context, nullptr, nullptr,
                        0, 0, 0, vmid0, vmid1, 0);
        push(e);
    }

    void fence(uint64_t tick, const void *channel, uint32_t index,
               uint64_t submitted, uint64_t completed,
               uint64_t consumerBefore, uint64_t consumerAfter) {
        const Binding *binding = bindingFor(channel);
        Event e = event(Kind::Fence, tick, 0, binding ? ptr(binding->context) : nullptr,
                        nullptr, nullptr, 0, 0, 0,
                        binding ? binding->vmid0 : UnknownVmid,
                        binding ? binding->vmid1 : UnknownVmid, 0);
        e.channel = reinterpret_cast<uintptr_t>(channel);
        e.submitted = submitted;
        e.completed = completed;
        e.consumer = consumerAfter;
        e.result = static_cast<uint32_t>(consumerBefore);
        e.aux = index;
        if (binding) {
            for (auto &entry : mappings) {
                if (!entry.occupied || entry.context != binding->context ||
                    entry.channel != reinterpret_cast<uintptr_t>(channel) ||
                    entry.state == State::Retired || entry.state == State::Failed)
                    continue;
                entry.submitted = submitted;
                entry.completed = completed;
                entry.consumer = consumerAfter;
                entry.fenceSeen = true;
                if (entry.releaseConfirmed && cursorReached(consumerAfter, submitted))
                    entry.state = State::Retired;
            }
        }
        push(e);
    }

    size_t copyRecent(Event *out, size_t capacity, SnapshotStats &stats) const {
        if (!out || !capacity) {
            stats = {0, sequence, overwritten, untrackedAllocations, activeMappings()};
            return 0;
        }
        const uint64_t count = sequence < capacity ? sequence : capacity;
        const uint64_t first = count ? sequence - count + 1 : 0;
        for (uint64_t i = 0; i < count; ++i) {
            const uint64_t seq = first + i;
            out[i] = events[(seq - 1) % EventCapacity];
        }
        stats = {first, sequence, overwritten, untrackedAllocations, activeMappings()};
        return static_cast<size_t>(count);
    }

private:
    struct Mapping {
        bool occupied = false;
        State state = State::Failed;
        uint64_t id = 0;
        uintptr_t context = 0;
        uintptr_t backing = 0;
        uintptr_t mapping = 0;
        uintptr_t channel = 0;
        uint64_t gpuVa = 0;
        uint64_t size = 0;
        uint64_t offset = 0;
        uint64_t submitted = 0;
        uint64_t completed = 0;
        uint64_t consumer = 0;
        uint32_t vmid0 = UnknownVmid;
        uint32_t vmid1 = UnknownVmid;
        uint32_t flags = 0;
        bool releaseConfirmed = false;
        bool fenceSeen = false;
    };

    struct Binding {
        bool occupied = false;
        uintptr_t context = 0;
        uintptr_t channel = 0;
        uint32_t vmid = UnknownVmid;
        uint32_t vmid0 = UnknownVmid;
        uint32_t vmid1 = UnknownVmid;
    };

    static bool overlaps(uint64_t a, uint64_t as, uint64_t b, uint64_t bs) {
        if (!as || !bs || a > UINT64_MAX - (as - 1) || b > UINT64_MAX - (bs - 1))
            return false;
        return a <= b ? b - a < as : a - b < bs;
    }

    static bool cursorReached(uint64_t consumer, uint64_t submitted) {
        return static_cast<int32_t>(static_cast<uint32_t>(consumer) -
                                    static_cast<uint32_t>(submitted)) >= 0;
    }

    static const void *ptr(uintptr_t value) { return reinterpret_cast<const void *>(value); }

    static Event event(Kind kind, uint64_t tick, uint64_t id, const void *context,
                       const void *backing, const void *mapping, uint64_t gpuVa,
                       uint64_t size, uint64_t offset, uint32_t vmid0,
                       uint32_t vmid1, uint32_t flags) {
        Event e{};
        e.tick = tick;
        e.allocation = id;
        e.context = reinterpret_cast<uintptr_t>(context);
        e.backing = reinterpret_cast<uintptr_t>(backing);
        e.mapping = reinterpret_cast<uintptr_t>(mapping);
        e.gpuVa = gpuVa;
        e.size = size;
        e.offset = offset;
        e.kind = static_cast<uint32_t>(kind);
        e.vmid0 = vmid0;
        e.vmid1 = vmid1;
        e.flags = flags;
        return e;
    }

    Mapping *byId(uint64_t id) {
        if (!id)
            return nullptr;
        for (auto &entry : mappings)
            if (entry.occupied && entry.id == id)
                return &entry;
        return nullptr;
    }

    Mapping *find(const void *context, uint64_t gpuVa, uint64_t size, const void *backing) {
        Mapping *best = nullptr;
        for (auto &entry : mappings) {
            if (!entry.occupied || entry.context != reinterpret_cast<uintptr_t>(context) ||
                entry.gpuVa != gpuVa || entry.size != size ||
                (backing && entry.backing != reinterpret_cast<uintptr_t>(backing)) ||
                entry.state == State::Retired || entry.state == State::Failed)
                continue;
            if (!best || entry.id > best->id)
                best = &entry;
        }
        return best;
    }

    Mapping *findMapping(const void *context, const void *mapping, uint64_t gpuVa, uint64_t size) {
        if (mapping) {
            for (auto &entry : mappings)
                if (entry.occupied && entry.mapping == reinterpret_cast<uintptr_t>(mapping) &&
                    entry.state != State::Retired && entry.state != State::Failed)
                    return &entry;
        }
        return find(context, gpuVa, size, nullptr);
    }

    Mapping *reusableSlot() {
        Mapping *oldest = nullptr;
        for (auto &entry : mappings) {
            if (!entry.occupied)
                return &entry;
            if ((entry.state == State::Retired || entry.state == State::Failed) &&
                (!oldest || entry.id < oldest->id))
                oldest = &entry;
        }
        return oldest;
    }

    Binding *bindingFor(const void *context, const void *channel, bool create) {
        Binding *free = nullptr;
        for (auto &entry : bindings) {
            if (entry.occupied && entry.context == reinterpret_cast<uintptr_t>(context) &&
                entry.channel == reinterpret_cast<uintptr_t>(channel))
                return &entry;
            if (!entry.occupied && !free)
                free = &entry;
        }
        if (!create || !free)
            return nullptr;
        *free = {};
        free->occupied = true;
        free->context = reinterpret_cast<uintptr_t>(context);
        free->channel = reinterpret_cast<uintptr_t>(channel);
        return free;
    }

    const Binding *bindingFor(const void *channel) const {
        for (const auto &entry : bindings)
            if (entry.occupied && entry.channel == reinterpret_cast<uintptr_t>(channel))
                return &entry;
        return nullptr;
    }

    void push(Event e) {
        e.sequence = ++sequence;
        events[(sequence - 1) % EventCapacity] = e;
        overwritten = sequence > EventCapacity ? sequence - EventCapacity : 0;
    }

    uint32_t activeMappings() const {
        uint32_t count = 0;
        for (const auto &entry : mappings)
            if (entry.occupied && entry.state != State::Retired && entry.state != State::Failed)
                ++count;
        return count;
    }

    Event events[EventCapacity]{};
    Mapping mappings[MappingCapacity]{};
    Binding bindings[BindingCapacity]{};
    uint64_t nextAllocation = 1;
    uint64_t sequence = 0;
    uint64_t overwritten = 0;
    uint64_t untrackedAllocations = 0;
};

} // namespace RenoirMappingTrace
