#pragma once
#include <Engine/JobSystem/JobCounter.h>
#include <atomic>
#include <cstddef>
#include <memory>

namespace Zero
{
    class JobCounterPool
    {
    public:
        static constexpr size_t DefaultMaxRetained = 256;

        static JobCounterPool& Get();

        explicit JobCounterPool(size_t maxRetained = DefaultMaxRetained);
        ~JobCounterPool();

        JobCounterPool(const JobCounterPool&) = delete;
        JobCounterPool& operator=(const JobCounterPool&) = delete;

        JobCounter& Allocate();
        void Free(JobCounter* counter);
        void Clear();
        [[nodiscard]] size_t FreeCount() const noexcept;

    private:
        struct Cell
        {
            std::atomic<size_t> sequence{ 0 };
            JobCounter*         data = nullptr;
        };

        std::unique_ptr<Cell[]> m_buffer;
        size_t                  m_capacity = 0;
        size_t                  m_mask = 0;
        alignas(64) std::atomic<size_t> m_enqueuePos{ 0 };
        alignas(64) std::atomic<size_t> m_dequeuePos{ 0 };
    };
}
