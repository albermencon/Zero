#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <vector>
#include <string>
#include <atomic>
#include <mutex>
#include <Engine/Math/Mat4.h>
#include <Engine/Math/Vec3.h>
#include <Engine/Scene/SceneTypes.h>
#include <Engine/Scene/Scene.h>
#include <concurrentqueue.h>
#include "Scene/SceneCommand.h"

namespace Zero
{
    // SlotAllocator
    //   Lock-free free-list with per-slot generation tags for O(1) alloc/free
    //   of uint32_t handle IDs. Slot 0 is reserved as "invalid".
    class SlotAllocator
    {
    public:
        static constexpr uint32_t SlotBits = 20;
        static constexpr uint32_t SlotMask = (1u << SlotBits) - 1u;
        static constexpr uint32_t GenShift = SlotBits;

        static constexpr uint32_t ChunkBits = 10;
        static constexpr uint32_t ChunkSize = 1u << ChunkBits;
        static constexpr uint32_t ChunkMask = ChunkSize - 1u;
        static constexpr uint32_t MaxChunks = 1u << (SlotBits - ChunkBits);

        explicit SlotAllocator(uint32_t reserveCapacity = 0, uint32_t genMask = 0xFFFu)
            : m_genMask(genMask)
        {
            (void)reserveCapacity;
        }

        ~SlotAllocator()
        {
            for (auto& c : m_chunks)
            {
                delete c.load(std::memory_order_relaxed);
                c.store(nullptr, std::memory_order_relaxed);
            }
        }

        SlotAllocator(const SlotAllocator&) = delete;
        SlotAllocator& operator=(const SlotAllocator&) = delete;

        [[nodiscard]] static constexpr uint32_t DecodeSlot(uint32_t handleId) noexcept
        {
            return handleId & SlotMask;
        }

        [[nodiscard]] static constexpr uint16_t DecodeGen(uint32_t handleId, uint32_t genMask) noexcept
        {
            return static_cast<uint16_t>((handleId >> GenShift) & genMask);
        }

        [[nodiscard]] uint32_t GenMask() const noexcept { return m_genMask; }

        [[nodiscard]] uint32_t Alloc()
        {
            uint64_t head = m_freeHead.load(std::memory_order_acquire);
            for (;;)
            {
                const uint32_t slot = static_cast<uint32_t>(head & 0xFFFFFFFFu);
                if (slot == 0)
                    break;

                SlotMeta& meta = GetMeta(slot);
                const uint32_t next = meta.nextFree.load(std::memory_order_acquire);
                const uint32_t nextTag = static_cast<uint32_t>(head >> 32) + 1u;
                const uint64_t nextHead = (static_cast<uint64_t>(nextTag) << 32) | next;
                if (m_freeHead.compare_exchange_weak(head, nextHead, std::memory_order_acq_rel, std::memory_order_acquire))
                {
                    m_freeCount.fetch_sub(1, std::memory_order_relaxed);
                    const uint32_t gen = meta.generation.load(std::memory_order_relaxed);
                    return (gen << GenShift) | slot;
                }
            }

            uint32_t slot = m_nextSlot.load(std::memory_order_relaxed);
            for (;;)
            {
                if (slot > SlotMask)
                    return 0;
                if (m_nextSlot.compare_exchange_weak(slot, slot + 1, std::memory_order_relaxed))
                    break;
            }

            SlotMeta& meta = EnsureMeta(slot);
            const uint32_t gen = meta.generation.load(std::memory_order_relaxed);
            return (gen << GenShift) | slot;
        }

        void Free(uint32_t slot)
        {
            if (slot == 0 || slot > SlotMask)
                return;

            Chunk* chunk = m_chunks[slot >> ChunkBits].load(std::memory_order_acquire);
            if (!chunk)
                return;

            SlotMeta& meta = chunk->slots[slot & ChunkMask];
            const uint16_t nextGen = static_cast<uint16_t>((meta.generation.load(std::memory_order_relaxed) + 1u) & m_genMask);
            meta.generation.store(nextGen, std::memory_order_relaxed);

            uint64_t head = m_freeHead.load(std::memory_order_relaxed);
            for (;;)
            {
                meta.nextFree.store(static_cast<uint32_t>(head & 0xFFFFFFFFu), std::memory_order_relaxed);
                const uint32_t nextTag = static_cast<uint32_t>(head >> 32) + 1u;
                const uint64_t nextHead = (static_cast<uint64_t>(nextTag) << 32) | slot;
                if (m_freeHead.compare_exchange_weak(head, nextHead, std::memory_order_release, std::memory_order_relaxed))
                {
                    m_freeCount.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
            }
        }

        [[nodiscard]] uint32_t HighWaterMark() const noexcept
        {
            const uint32_t next = m_nextSlot.load(std::memory_order_relaxed);
            return next > 1 ? std::min(next - 1, SlotMask) : 0;
        }

        [[nodiscard]] uint32_t FreeCount() const noexcept
        {
            return m_freeCount.load(std::memory_order_relaxed);
        }

        [[nodiscard]] uint32_t Used() const noexcept
        {
            const uint32_t hwm = HighWaterMark();
            const uint32_t fc = FreeCount();
            return hwm >= fc ? (hwm - fc) : 0;
        }

    private:
        struct SlotMeta
        {
            std::atomic<uint32_t> nextFree{ 0 };
            std::atomic<uint16_t> generation{ 1 };
        };

        struct Chunk
        {
            SlotMeta slots[ChunkSize];
        };

        SlotMeta& GetMeta(uint32_t slot) const noexcept
        {
            Chunk* chunk = m_chunks[slot >> ChunkBits].load(std::memory_order_acquire);
            return chunk->slots[slot & ChunkMask];
        }

        SlotMeta& EnsureMeta(uint32_t slot)
        {
            const uint32_t chunkIdx = slot >> ChunkBits;
            Chunk* chunk = m_chunks[chunkIdx].load(std::memory_order_acquire);
            if (!chunk)
            {
                Chunk* fresh = new Chunk{};
                if (m_chunks[chunkIdx].compare_exchange_strong(chunk, fresh, std::memory_order_release, std::memory_order_acquire))
                    chunk = fresh;
                else
                    delete fresh;
            }
            return chunk->slots[slot & ChunkMask];
        }

        std::array<std::atomic<Chunk*>, MaxChunks> m_chunks{};
        alignas(64) std::atomic<uint64_t> m_freeHead{ 0 };
        alignas(64) std::atomic<uint32_t> m_nextSlot{ 1 };
        std::atomic<uint32_t>             m_freeCount{ 0 };
        uint32_t                          m_genMask = 0xFFFu;
    };

    // RenderableStore
    //   SoA storage for renderables. Parallel arrays — index i = same object.
    //
    //   HOT  (culling)  : bounds components, contiguous floats
    //   WARM (sorting)  : sortKeys, transformIndex
    //   COLD (draw)     : GPU handles, draw params, transforms
    //
    //   slotToIndex[] maps decoded slot → dense array index.
    //   Removal swaps with last element (swap-and-pop) to keep arrays dense.
    struct RenderableStore
    {
        static constexpr uint32_t DefaultCapacity = 4096;
        static constexpr uint16_t VacantGen = 0xFFFFu;

        // Slot allocator — assigns recycled slot + generation tags
        SlotAllocator slots{ DefaultCapacity, 0xFFFu };

        // slotToIndex[slot] = dense index (UINT32_MAX = not present)
        std::vector<uint32_t> slotToIndex;
        std::vector<uint16_t> slotGenerations;
        // indexToSlot[denseIdx] = slot id (for swap-and-pop fixup)
        std::vector<uint32_t> indexToSlot;

        // HOT: culling
        std::vector<float> boundsMinX;
        std::vector<float> boundsMinY;
        std::vector<float> boundsMinZ;
        std::vector<float> boundsMaxX;
        std::vector<float> boundsMaxY;
        std::vector<float> boundsMaxZ;

        // WARM: sorting 
        std::vector<uint32_t> transformIndex; // index into transforms[]
        std::vector<uint64_t> sortKeys;       // pre-built, updated on change

        // COLD: draw 
        std::vector<BufferHandle> vertexBuffers;
        std::vector<BufferHandle> indexBuffers;
        std::vector<PipelineHandle> pipelines;
        std::vector<uint32_t> indexCount;
        std::vector<uint32_t> firstIndex;
        std::vector<uint32_t> vertexOffset;
        std::vector<uint16_t> materialId;
        std::vector<uint16_t> pipelineId;
        std::vector<uint8_t> castsShadow;
        std::vector<uint8_t> isTransparent;

        // Transforms — 1:1 with dense entries (each renderable owns its transform)
        std::vector<Mat4> transforms;

        // Count 
        [[nodiscard]] uint32_t Count() const noexcept
        {
            return static_cast<uint32_t>(boundsMinX.size());
        }

        void Reserve(uint32_t n)
        {
            slotToIndex.reserve(n + 1);
            slotGenerations.reserve(n + 1);
            indexToSlot.reserve(n);
            boundsMinX.reserve(n); boundsMinY.reserve(n); boundsMinZ.reserve(n);
            boundsMaxX.reserve(n); boundsMaxY.reserve(n); boundsMaxZ.reserve(n);
            transformIndex.reserve(n); sortKeys.reserve(n);
            vertexBuffers.reserve(n); indexBuffers.reserve(n); pipelines.reserve(n);
            indexCount.reserve(n); firstIndex.reserve(n); vertexOffset.reserve(n);
            materialId.reserve(n); pipelineId.reserve(n);
            castsShadow.reserve(n); isTransparent.reserve(n);
            transforms.reserve(n);
        }

        // Insert — returns dense index
        uint32_t Insert(uint32_t handleId, const RenderableDescPOD& d)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, slots.GenMask());
            if (slot == 0)
                return UINT32_MAX;

            if (slot >= slotToIndex.size())
            {
                slotToIndex.resize(slot + 1, UINT32_MAX);
                slotGenerations.resize(slot + 1, VacantGen);
            }
            if (slotToIndex[slot] != UINT32_MAX)
                return slotToIndex[slot];

            uint32_t idx = Count();
            slotToIndex[slot] = idx;
            slotGenerations[slot] = gen;
            indexToSlot.push_back(slot);

            boundsMinX.push_back(d.boundsMin.x);
            boundsMinY.push_back(d.boundsMin.y);
            boundsMinZ.push_back(d.boundsMin.z);
            boundsMaxX.push_back(d.boundsMax.x);
            boundsMaxY.push_back(d.boundsMax.y);
            boundsMaxZ.push_back(d.boundsMax.z);

            transformIndex.push_back(idx);
            sortKeys.push_back(0u);
            transforms.push_back(d.transform);

            // Reconstruct RHI handles from stored IDs
            BufferHandle   vb{ d.vertexBufferId };
            BufferHandle   ib{ d.indexBufferId };
            PipelineHandle pso{ d.pipelineId_ };

            vertexBuffers.push_back(vb);
            indexBuffers.push_back(ib);
            pipelines.push_back(pso);
            indexCount.push_back(d.indexCount);
            firstIndex.push_back(d.firstIndex);
            vertexOffset.push_back(d.vertexOffset);
            materialId.push_back(d.materialId);
            pipelineId.push_back(d.pipelineId);
            castsShadow.push_back(d.castsShadow);
            isTransparent.push_back(d.isTransparent);

            return idx;
        }

        // Swap-and-pop removal — O(1), keeps arrays dense
        void Remove(uint32_t handleId)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, slots.GenMask());
            if (slot == 0 || slot >= slotToIndex.size() || slotGenerations[slot] != gen) return;
            uint32_t idx = slotToIndex[slot];
            if (idx == UINT32_MAX || Count() == 0) return;
            uint32_t last = Count() - 1;

            if (idx != last)
            {
                // Move last element into the removed slot
                uint32_t lastSlot = indexToSlot[last];

                boundsMinX[idx] = boundsMinX[last]; boundsMinY[idx] = boundsMinY[last]; boundsMinZ[idx] = boundsMinZ[last];
                boundsMaxX[idx] = boundsMaxX[last]; boundsMaxY[idx] = boundsMaxY[last]; boundsMaxZ[idx] = boundsMaxZ[last];
                transformIndex[idx] = idx; // rebased — transform is 1:1 with dense index now
                sortKeys[idx] = sortKeys[last];
                vertexBuffers[idx] = vertexBuffers[last];
                indexBuffers[idx] = indexBuffers[last];
                pipelines[idx] = pipelines[last];
                indexCount[idx] = indexCount[last];
                firstIndex[idx] = firstIndex[last];
                vertexOffset[idx] = vertexOffset[last];
                materialId[idx] = materialId[last];
                pipelineId[idx] = pipelineId[last];
                castsShadow[idx] = castsShadow[last];
                isTransparent[idx] = isTransparent[last];
                transforms[idx] = transforms[last];

                // Fixup index mapping for moved element
                slotToIndex[lastSlot] = idx;
                indexToSlot[idx] = lastSlot;
            }

            // Pop last
            boundsMinX.pop_back(); boundsMinY.pop_back(); boundsMinZ.pop_back();
            boundsMaxX.pop_back(); boundsMaxY.pop_back(); boundsMaxZ.pop_back();
            transformIndex.pop_back(); sortKeys.pop_back();
            vertexBuffers.pop_back(); indexBuffers.pop_back(); pipelines.pop_back();
            indexCount.pop_back(); firstIndex.pop_back(); vertexOffset.pop_back();
            materialId.pop_back(); pipelineId.pop_back();
            castsShadow.pop_back(); isTransparent.pop_back();
            transforms.pop_back();
            indexToSlot.pop_back();

            slotToIndex[slot] = UINT32_MAX;
            slotGenerations[slot] = VacantGen;
            slots.Free(slot);
        }

        void UpdateTransform(uint32_t handleId, const Mat4& t)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, slots.GenMask());
            if (slot == 0 || slot >= slotToIndex.size() || slotGenerations[slot] != gen) return;
            uint32_t idx = slotToIndex[slot];
            if (idx == UINT32_MAX) return;
            transforms[idx] = t;
        }

        void UpdateBounds(uint32_t handleId, const Vec3& mn, const Vec3& mx)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, slots.GenMask());
            if (slot == 0 || slot >= slotToIndex.size() || slotGenerations[slot] != gen) return;
            uint32_t idx = slotToIndex[slot];
            if (idx == UINT32_MAX) return;
            boundsMinX[idx] = mn.x; boundsMinY[idx] = mn.y; boundsMinZ[idx] = mn.z;
            boundsMaxX[idx] = mx.x; boundsMaxY[idx] = mx.y; boundsMaxZ[idx] = mx.z;
        }
    };

    // LightStore
    //   Slot-based dense storage for lights.
    struct LightStore
    {
        static constexpr uint32_t DirBit = 1u << 31;
        static constexpr uint32_t TypeMask = ~DirBit;
        static constexpr uint32_t LightGenMask = 0x7FFu; // 11 bits (bit 31 reserved for DirBit)
        static constexpr uint16_t VacantGen = 0xFFFFu;

        // Directional lights
        SlotAllocator dirSlots{ 64, LightGenMask };
        std::vector<uint32_t> dirSlotToIndex;
        std::vector<uint16_t> dirSlotGenerations;
        std::vector<uint32_t> dirIndexToSlot;
        std::vector<DirectionalLightDesc> dirLights;

        // Point lights
        SlotAllocator pointSlots{ 256, LightGenMask };
        std::vector<uint32_t> pointSlotToIndex;
        std::vector<uint16_t> pointSlotGenerations;
        std::vector<uint32_t> pointIndexToSlot;
        std::vector<PointLightDesc> pointLights;

        LightStore()
        {
            dirSlotToIndex.reserve(65);
            dirSlotGenerations.reserve(65);
            pointSlotToIndex.reserve(257);
            pointSlotGenerations.reserve(257);
        }

        uint32_t AddDirectionalLight(uint32_t handleId, const DirectionalLightDesc& desc)
        {
            return AddLightImpl(handleId, desc, dirSlots, dirSlotToIndex, dirSlotGenerations, dirIndexToSlot, dirLights);
        }

        uint32_t AddPointLight(uint32_t handleId, const PointLightDesc& desc)
        {
            return AddLightImpl(handleId, desc, pointSlots, pointSlotToIndex, pointSlotGenerations, pointIndexToSlot, pointLights);
        }

        void RemoveDirectionalLight(uint32_t handleId)
        {
            RemoveLightImpl(handleId, dirSlots, dirSlotToIndex, dirSlotGenerations, dirIndexToSlot, dirLights);
        }

        void RemovePointLight(uint32_t handleId)
        {
            RemoveLightImpl(handleId, pointSlots, pointSlotToIndex, pointSlotGenerations, pointIndexToSlot, pointLights);
        }

        void UpdatePointLightPosition(uint32_t handleId, const Vec3& pos)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, pointSlots.GenMask());
            if (slot == 0 || slot >= pointSlotToIndex.size() || pointSlotGenerations[slot] != gen) return;
            uint32_t idx = pointSlotToIndex[slot];
            if (idx == UINT32_MAX) return;
            pointLights[idx].position = pos;
        }

    private:
        template<typename DescT>
        static uint32_t AddLightImpl(uint32_t handleId,
                                     const DescT& desc,
                                     const SlotAllocator& slots,
                                     std::vector<uint32_t>& slotToIndex,
                                     std::vector<uint16_t>& slotGenerations,
                                     std::vector<uint32_t>& indexToSlot,
                                     std::vector<DescT>& lights)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, slots.GenMask());
            if (slot == 0)
                return UINT32_MAX;

            if (slot >= slotToIndex.size())
            {
                slotToIndex.resize(slot + 1, UINT32_MAX);
                slotGenerations.resize(slot + 1, VacantGen);
            }
            if (slotToIndex[slot] != UINT32_MAX)
                return slotToIndex[slot];

            uint32_t idx = static_cast<uint32_t>(lights.size());
            slotToIndex[slot] = idx;
            slotGenerations[slot] = gen;
            indexToSlot.push_back(slot);
            lights.push_back(desc);
            return idx;
        }

        template<typename DescT>
        static void RemoveLightImpl(uint32_t handleId,
                                    SlotAllocator& slots,
                                    std::vector<uint32_t>& slotToIndex,
                                    std::vector<uint16_t>& slotGenerations,
                                    std::vector<uint32_t>& indexToSlot,
                                    std::vector<DescT>& lights)
        {
            const uint32_t slot = SlotAllocator::DecodeSlot(handleId);
            const uint16_t gen = SlotAllocator::DecodeGen(handleId, slots.GenMask());
            if (slot == 0 || slot >= slotToIndex.size() || slotGenerations[slot] != gen) return;
            uint32_t idx = slotToIndex[slot];
            if (idx == UINT32_MAX || lights.empty()) return;

            uint32_t last = static_cast<uint32_t>(lights.size()) - 1;
            if (idx != last)
            {
                uint32_t lastSlot = indexToSlot[last];
                lights[idx] = lights[last];
                slotToIndex[lastSlot] = idx;
                indexToSlot[idx] = lastSlot;
            }
            lights.pop_back();
            indexToSlot.pop_back();
            slotToIndex[slot] = UINT32_MAX;
            slotGenerations[slot] = VacantGen;
            slots.Free(slot);
        }
    };

    struct Scene::Impl
    {
        uint32_t    id;
        std::string name;
        RenderPath  renderPath = RenderPath::CPUDriven;  // set at creation

        RenderableStore    renderables;
        LightStore         lights;
        CameraDesc         camera{};
        mutable std::mutex cameraPosMutex;
        RVec3              latestCameraPosition{};
        GPUDrivenBatch     gpuBatch{};

        moodycamel::ConcurrentQueue<SceneCommand> commands;

        Impl(uint32_t id_, std::string_view name_, RenderPath path)
            : id(id_), name(name_), renderPath(path)
        {
            renderables.Reserve(RenderableStore::DefaultCapacity);
        }
    };
}
