#include "pch.h"
#include <Engine/Core.h>
#include <Engine/Log.h>
#include "Framequeue.h"

namespace Zero
{

	FrameQueue::FrameQueue(size_t frames_inflight)
		: m_queue(frames_inflight), m_availableSlots(frames_inflight)
	{
	}

	void FrameQueue::Push(FrameData* frame)
	{
		bool ok = m_queue.try_enqueue(std::move(frame));
		ZERO_CORE_ASSERT(ok, "Invariant broken: queue must have space after acquire");
		Notify();
	}

	bool FrameQueue::TryPush(FrameData* frame)
	{
		if (!m_availableSlots.try_acquire())
			return false;
		const bool ok = m_queue.try_enqueue(std::move(frame));
		if (ok)
			Notify();
		else
			m_availableSlots.release();
		return ok;
	}

	bool FrameQueue::Pop(FrameData*& out)
	{
		return m_queue.try_dequeue(out);
	}

	void FrameQueue::FrameConsumed()
	{
		m_availableSlots.release();
	}

	bool FrameQueue::TryAdquire()
	{
		return m_availableSlots.try_acquire();
	}

	void FrameQueue::Adquire()
	{
		m_availableSlots.acquire();
	}

	void FrameQueue::Notify() noexcept
	{
		m_wakeEpoch.fetch_add(1u, std::memory_order_release);
		m_wakeEpoch.notify_one();
	}

	uint32_t FrameQueue::GetWakeEpoch() const noexcept
	{
		return m_wakeEpoch.load(std::memory_order_acquire);
	}

	void FrameQueue::WaitForWake(uint32_t observedEpoch) const noexcept
	{
		m_wakeEpoch.wait(observedEpoch, std::memory_order_acquire);
	}
}
