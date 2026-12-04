#pragma once

#include <Engine/Core.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace Zero
{
    struct alignas(16) PhysicsSnapshotSlice
    {
        uint64_t simTick{ UINT64_MAX }; // Offset  0.. 7 (8 B)
        uint32_t byteOffset{ 0 };       // Offset  8..11 (4 B): offset inside circular byte arena
        uint32_t byteSize{ 0 };         // Offset 12..15 (4 B): exact recorded snapshot size
    };
    static_assert(sizeof(PhysicsSnapshotSlice) == 16);
    static_assert(alignof(PhysicsSnapshotSlice) == 16);
    static_assert(std::is_trivially_copyable_v<PhysicsSnapshotSlice>);

    // Fast FNV-1a 64-bit hash over raw snapshot bytes.
    [[nodiscard]] constexpr uint64_t HashSnapshotBytes(std::span<const uint8_t> bytes) noexcept
    {
        uint64_t h = 14695981039346656037ULL;
        for (uint8_t b : bytes)
        {
            h ^= static_cast<uint64_t>(b);
            h *= 1099511628211ULL;
        }
        return h;
    }

    class ZERO_API PhysicsStateRecorder
    {
    public:
        PhysicsStateRecorder();
        ~PhysicsStateRecorder();

        PhysicsStateRecorder(const PhysicsStateRecorder&)            = delete;
        PhysicsStateRecorder& operator=(const PhysicsStateRecorder&) = delete;
        PhysicsStateRecorder(PhysicsStateRecorder&&) noexcept;
        PhysicsStateRecorder& operator=(PhysicsStateRecorder&&) noexcept;

        void Clear();
        void Rewind();
        void SetValidating(bool validating) noexcept;
        [[nodiscard]] bool     IsValidating() const noexcept;
        [[nodiscard]] bool     IsFailed() const noexcept;
        [[nodiscard]] size_t   GetDataSize() const;
        [[nodiscard]] uint64_t ComputeHash() const;
        [[nodiscard]] bool     IsEqual(PhysicsStateRecorder& reference) const;

        struct Impl;
        [[nodiscard]] Impl*       GetImpl() noexcept { return m_impl.get(); }
        [[nodiscard]] const Impl* GetImpl() const noexcept { return m_impl.get(); }

    private:
        std::unique_ptr<Impl> m_impl;
    };
}
