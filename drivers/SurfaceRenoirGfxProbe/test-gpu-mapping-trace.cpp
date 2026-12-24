#include "GpuMappingTrace.hpp"

#include <cassert>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

using RenoirMappingTrace::Event;
using RenoirMappingTrace::Kind;
using RenoirMappingTrace::Recorder;
using RenoirMappingTrace::SnapshotStats;

static const Event *lastKind(const std::vector<Event> &events, Kind kind) {
    for (auto it = events.rbegin(); it != events.rend(); ++it)
        if (it->kind == static_cast<uint32_t>(kind)) return &*it;
    return nullptr;
}

int main() {
    constexpr uint32_t TextureReadFlags = 0x5a31;
    {
        Recorder recorder;
        int contextObject, backingObject, mappingObject, channelObject;
        const auto id = recorder.mapBegin(1, &contextObject, &backingObject,
                                          0x1f2a1f2a2000ull, 0x4000, 0x8000,
                                          TextureReadFlags, 1, 6);
        recorder.mapEnd(2, id, true, 1, 6);
        assert(recorder.commit(3, &contextObject, &mappingObject,
                               0x1f2a1f2a2000ull, 0x8000, true, 1, 6) == id);
        recorder.vmidAssign(4, &contextObject, &channelObject, 1, 1, 6, true);
        recorder.fence(5, &channelObject, 0, 19, 17, 8, 9);
        recorder.releaseBegin(6, &contextObject, &mappingObject,
                              0x1f2a1f2a2000ull, 0x8000, 1, 6);
        recorder.pteUpdate(7, &contextObject, &mappingObject,
                           0x1f2a1f2a2000ull, 0x8000, 2, 2, 1, true, 1, 6);
        recorder.releaseEnd(8, id, true, 2, 1, 6);
        recorder.fence(9, &channelObject, 0, 19, 19, 9, 19);

        Event events[16]{};
        SnapshotStats stats{};
        const auto count = recorder.copyRecent(events, 16, stats);
        assert(count == 9 && stats.activeMappings == 0 && stats.untrackedAllocations == 0);
        std::vector<Event> copy(events, events + count);
        const auto *map = lastKind(copy, Kind::MapBegin);
        const auto *pte = lastKind(copy, Kind::PteUpdate);
        const auto *fence = lastKind(copy, Kind::Fence);
        assert(map && map->gpuVa == 0x1f2a1f2a2000ull && map->size == 0x8000);
        assert(map->flags == TextureReadFlags && map->vmid0 == 1 && map->vmid1 == 6);
        assert(pte && pte->allocation == id && pte->result == 1);
        assert(fence && fence->channel == reinterpret_cast<uintptr_t>(&channelObject));
        assert(fence->submitted == 19 && fence->completed == 19 && fence->consumer == 19);
    }

    {
        // An unconfirmed PTE invalidation must leave the old range live. A VA
        // reused before confirmed retirement is explicitly marked as overlap.
        Recorder recorder;
        int contextObject, oldBacking, newBacking, oldMapping;
        const auto oldId = recorder.mapBegin(1, &contextObject, &oldBacking,
                                             0x900000, 0, 0x4000, 7, 2, 3);
        recorder.mapEnd(2, oldId, true, 2, 3);
        recorder.commit(3, &contextObject, &oldMapping, 0x900000, 0x4000, true, 2, 3);
        recorder.releaseBegin(4, &contextObject, &oldMapping, 0x900000, 0x4000, 2, 3);
        recorder.releaseEnd(5, oldId, true, 1, 2, 3);
        const auto newId = recorder.mapBegin(6, &contextObject, &newBacking,
                                             0x900000, 0, 0x4000, 7, 2, 3);
        assert(newId != oldId);
        Event events[16]{};
        SnapshotStats stats{};
        const auto count = recorder.copyRecent(events, 16, stats);
        std::vector<Event> copy(events, events + count);
        const auto *newMap = lastKind(copy, Kind::MapBegin);
        assert(newMap && newMap->allocation == newId && newMap->aux == 1);
        assert(stats.activeMappings == 2);
    }

    {
        // Failed VMID assignment must not create a channel binding or lend
        // its fence to mappings from a different successful assignment.
        Recorder recorder;
        int contextObject, channelObject;
        recorder.vmidAssign(1, &contextObject, &channelObject,
                            RenoirMappingTrace::UnknownVmid,
                            RenoirMappingTrace::UnknownVmid,
                            RenoirMappingTrace::UnknownVmid, false);
        recorder.fence(2, &channelObject, 0, 8, 4, 2, 3);
        Event events[4]{};
        SnapshotStats stats{};
        const auto count = recorder.copyRecent(events, 4, stats);
        assert(count == 2);
        assert(events[1].kind == static_cast<uint32_t>(Kind::Fence));
        assert(events[1].context == 0 && events[1].vmid0 == RenoirMappingTrace::UnknownVmid);
    }

    {
        // Separate contexts may use the same GPU VA without aliasing identity.
        Recorder recorder;
        int contexts[2], backings[2], maps[2];
        uint64_t ids[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            ids[i] = recorder.mapBegin(i + 1, &contexts[i], &backings[i],
                                       0x200000, 0, 0x1000, i, i, i + 4);
            recorder.mapEnd(i + 3, ids[i], true, i, i + 4);
            assert(recorder.commit(i + 5, &contexts[i], &maps[i],
                                   0x200000, 0x1000, true, i, i + 4) == ids[i]);
        }
        assert(ids[0] != ids[1]);
        Event events[16]{};
        SnapshotStats stats{};
        const auto count = recorder.copyRecent(events, 16, stats);
        assert(count == 6 && stats.activeMappings == 2);
        assert(events[0].aux == 0 && events[3].aux == 0);
    }

    {
        Recorder recorder;
        std::mutex lock;
        constexpr unsigned Threads = 8;
        constexpr unsigned Iterations = 80;
        std::vector<std::thread> threads;
        threads.reserve(Threads);
        for (unsigned t = 0; t < Threads; ++t) {
            threads.emplace_back([&, t] {
                const auto context = reinterpret_cast<const void *>(uintptr_t(0x10000 + t * 0x100));
                const auto backing = reinterpret_cast<const void *>(uintptr_t(0x20000 + t * 0x100));
                const auto mappingBase = uintptr_t(0x30000 + t * 0x100);
                for (unsigned i = 0; i < Iterations; ++i) {
                    const uint64_t va = 0x1000000ull + uint64_t(t) * 0x100000ull + uint64_t(i) * 0x1000;
                    uint64_t id;
                    {
                        std::lock_guard<std::mutex> guard(lock);
                        id = recorder.mapBegin(i, context, backing, va, 0, 0x1000, 0x11, t, t + 8);
                        recorder.mapEnd(i, id, true, t, t + 8);
                        recorder.commit(i, context, reinterpret_cast<const void *>(mappingBase + i),
                                        va, 0x1000, true, t, t + 8);
                        recorder.releaseBegin(i, context, reinterpret_cast<const void *>(mappingBase + i),
                                              va, 0x1000, t, t + 8);
                        recorder.pteUpdate(i, context, reinterpret_cast<const void *>(mappingBase + i),
                                           va, 0x1000, 2, 2, 1, true, t, t + 8);
                        recorder.releaseEnd(i, id, true, 2, t, t + 8);
                    }
                }
            });
        }
        for (auto &thread : threads) thread.join();
        Event events[RenoirMappingTrace::EventCapacity]{};
        SnapshotStats stats{};
        const auto count = recorder.copyRecent(events, RenoirMappingTrace::EventCapacity, stats);
        assert(stats.lastSequence == uint64_t(Threads) * Iterations * 6);
        assert(stats.overwritten > 0 && count == RenoirMappingTrace::EventCapacity);
        assert(stats.activeMappings == 0 && stats.untrackedAllocations == 0);
        for (size_t i = 1; i < count; ++i) assert(events[i - 1].sequence + 1 == events[i].sequence);
    }
    return 0;
}
