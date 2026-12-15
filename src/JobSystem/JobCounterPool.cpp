#include "pch.h"
#include "JobCounterPool.h"
#include <algorithm>
#include <bit>

namespace Zero
{
    JobCounterPool& JobCounterPool::Get()
    {
        static JobCounterPool instance;
        return instance;
    }

    JobCounterPool::JobCounterPool(size_t maxRetained)
    {
        if (maxRetained > 0)
        {
            m_capacity = std::bit_ceil(maxRetained);
            m_mask = m_capacity - 1;
            m_buffer = std::make_unique<Cell[]>(m_capacity);
            for (size_t i = 0; i < m_capacity; ++i)
                m_buffer[i].sequence.store(i, std::memory_order_relaxed);
        }
    }

    JobCounterPool::~JobCounterPool()
    {
        Clear();
    }

    JobCounter& JobCounterPool::Allocate()
    {
        if (m_capacity > 0)
        {
            Cell* cell = nullptr;
            size_t pos = m_dequeuePos.load(std::memory_order_relaxed);
            for (;;)
            {
                cell = &m_buffer[pos & m_mask];
                const size_t seq = cell->sequence.load(std::memory_order_acquire);
                const intptr_t diff = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos + 1);
                if (diff == 0)
                {
                    if (m_dequeuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                        break;
                }
                else if (diff < 0)
                {
                    return *(new JobCounter{});
                }
                else
                {
                    pos = m_dequeuePos.load(std::memory_order_relaxed);
                }
            }

            JobCounter* node = cell->data;
            cell->data = nullptr;
            cell->sequence.store(pos + m_mask + 1, std::memory_order_release);
            node->pending.store(0, std::memory_order_relaxed);
            node->m_next = nullptr;
            return *node;
        }

        return *(new JobCounter{});
    }

    void JobCounterPool::Free(JobCounter* counter)
    {
        if (!counter)
            return;

        if (m_capacity > 0)
        {
            Cell* cell = nullptr;
            size_t pos = m_enqueuePos.load(std::memory_order_relaxed);
            for (;;)
            {
                cell = &m_buffer[pos & m_mask];
                const size_t seq = cell->sequence.load(std::memory_order_acquire);
                const intptr_t diff = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
                if (diff == 0)
                {
                    if (m_enqueuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                        break;
                }
                else if (diff < 0)
                {
                    delete counter;
                    return;
                }
                else
                {
                    pos = m_enqueuePos.load(std::memory_order_relaxed);
                }
            }

            cell->data = counter;
            cell->sequence.store(pos + 1, std::memory_order_release);
            return;
        }

        delete counter;
    }

    void JobCounterPool::Clear()
    {
        if (m_capacity == 0)
            return;

        for (;;)
        {
            Cell* cell = nullptr;
            size_t pos = m_dequeuePos.load(std::memory_order_relaxed);
            bool popped = false;
            for (;;)
            {
                cell = &m_buffer[pos & m_mask];
                const size_t seq = cell->sequence.load(std::memory_order_acquire);
                const intptr_t diff = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos + 1);
                if (diff == 0)
                {
                    if (m_dequeuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
                    {
                        popped = true;
                        break;
                    }
                }
                else if (diff < 0)
                {
                    return;
                }
                else
                {
                    pos = m_dequeuePos.load(std::memory_order_relaxed);
                }
            }

            if (popped)
            {
                JobCounter* node = cell->data;
                cell->data = nullptr;
                cell->sequence.store(pos + m_mask + 1, std::memory_order_release);
                delete node;
            }
        }
    }

    size_t JobCounterPool::FreeCount() const noexcept
    {
        const size_t enq = m_enqueuePos.load(std::memory_order_acquire);
        const size_t deq = m_dequeuePos.load(std::memory_order_acquire);
        if (enq < deq)
            return 0;
        return std::min(enq - deq, m_capacity);
    }
}
