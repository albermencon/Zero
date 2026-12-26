#include "pch.h"

#ifdef ZERO_ENABLE_PROFILING

#include "Graphics/backend/Vulkan/Debug/VulkanGpuProfiler.h"
#include <Engine/Log.h>
#include <algorithm>
#include <cstring>

namespace Zero
{
    namespace
    {
        void CopyZoneName(char (&dst)[48], const char* src) noexcept
        {
            const char* safeSrc = (src && src[0] != '\0') ? src : "Unnamed";
            size_t i = 0;
            for (; i + 1 < sizeof(dst) && safeSrc[i] != '\0'; ++i)
                dst[i] = safeSrc[i];
            dst[i] = '\0';
        }
    }

    void VulkanGpuProfiler::Init(
        const vk::raii::PhysicalDevice& physicalDevice,
        const vk::raii::Device& device,
        uint32_t graphicsQueueFamilyIndex)
    {
        Shutdown();

        const auto props = physicalDevice.getProperties();
        const auto queueProps = physicalDevice.getQueueFamilyProperties();

        uint32_t validBits = 0;
        if (graphicsQueueFamilyIndex < queueProps.size())
            validBits = queueProps[graphicsQueueFamilyIndex].timestampValidBits;

        m_timestampPeriodNs = props.limits.timestampPeriod;
        m_supported = (validBits > 0) && (m_timestampPeriodNs > 0.0f);
        if (!m_supported)
        {
            ZERO_CORE_WARN("Vulkan GPU timestamps unsupported on graphics queue family {0}", graphicsQueueFamilyIndex);
            return;
        }

        m_validMask = (validBits >= 64) ? ~0ULL : ((1ULL << validBits) - 1ULL);

        vk::QueryPoolCreateInfo poolInfo{};
        poolInfo.queryType = vk::QueryType::eTimestamp;
        poolInfo.queryCount = MAX_QUERIES_PER_FRAME;

        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
        {
            m_frames[i].queryPool = vk::raii::QueryPool(device, poolInfo);
            ResetFrameState(i);
        }
    }

    void VulkanGpuProfiler::Shutdown()
    {
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
        {
            ResetFrameState(i);
            m_frames[i].queryPool.clear();
        }
        m_supported = false;
        m_timestampPeriodNs = 0.0f;
        m_validMask = ~0ULL;
        m_submitSeq = 0;
        ClearGapState();
    }

    void VulkanGpuProfiler::SetEnabled(bool enabled) noexcept
    {
        const bool prev = m_enabled.exchange(enabled, std::memory_order_relaxed);
        if (prev != enabled && !enabled)
            ResetGapTracking();
    }

    void VulkanGpuProfiler::ResetGapTracking() noexcept
    {
        m_gapResetVersion.fetch_add(1u, std::memory_order_release);
    }

    void VulkanGpuProfiler::SyncGapReset() noexcept
    {
        const uint64_t version = m_gapResetVersion.load(std::memory_order_acquire);
        if (version != m_observedGapResetVersion)
        {
            m_observedGapResetVersion = version;
            ClearGapState();
        }
    }

    void VulkanGpuProfiler::ClearGapState() noexcept
    {
        m_prevFrameEndTick = 0;
        m_prevSubmitSeq = 0;
        m_hasPrevFrameEndTick = false;
    }

    void VulkanGpuProfiler::Collect(uint32_t frameIndex, RHI::FrameTimingStats& output)
    {
        output.zoneCount = 0;
        output.attemptedZoneCount = 0;
        output.gpuFrameMs = 0.0f;
        output.gpuFrameGapMs = 0.0f;
        output.timestampsSupported = m_supported;
        output.truncated = false;

        SyncGapReset();

        if (!m_supported || !IsEnabled())
        {
            ClearGapState();
            return;
        }
        if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;

        FrameState& frame = m_frames[frameIndex];
        if (!frame.submitted || !frame.recordingActive || frame.recordedZoneCount == 0 || !*frame.queryPool)
            return;

        const uint32_t queryCount = std::min(frame.allocatedQueryCount, MAX_QUERIES_PER_FRAME);
        if (queryCount == 0)
            return;

        std::array<uint64_t, MAX_QUERIES_PER_FRAME> timestamps{};
        constexpr vk::QueryResultFlags resultFlags = vk::QueryResultFlagBits::e64;

        if (frame.queryPool.getDispatcher()->vkGetQueryPoolResults(
                static_cast<VkDevice>(frame.queryPool.getDevice()),
                static_cast<VkQueryPool>(*frame.queryPool),
                0,
                queryCount,
                static_cast<size_t>(queryCount) * sizeof(uint64_t),
                timestamps.data(),
                sizeof(uint64_t),
                static_cast<VkQueryResultFlags>(resultFlags)) != VK_SUCCESS)
            return;

        uint64_t frameStartTick = 0;
        uint64_t frameEndTick = 0;
        bool hasFrameZone = false;

        for (uint32_t i = 0; i < frame.recordedZoneCount; ++i)
        {
            const ZoneRecord& zone = frame.zones[i];
            if (!zone.valid || zone.startQuery >= queryCount || zone.endQuery >= queryCount)
                continue;

            const uint64_t startTs = timestamps[zone.startQuery];
            const uint64_t endTs = timestamps[zone.endQuery];
            const uint64_t deltaTicks = (endTs - startTs) & m_validMask;
            const float durationMs = static_cast<float>(static_cast<double>(deltaTicks) * static_cast<double>(m_timestampPeriodNs) * 1e-6);

            if (output.zoneCount < MAX_ZONES_PER_FRAME)
            {
                RHI::GpuZoneTiming& dst = output.zones[output.zoneCount++];
                std::memcpy(dst.name, zone.name, sizeof(dst.name));
                dst.durationMs = durationMs;
                dst.depth = zone.depth;
                dst.repeatCount = zone.repeatCount;
                dst.pipelineId = zone.pipelineId;
                dst.expanded = zone.expanded;
            }

            if (std::strcmp(zone.name, "GPU::Frame") == 0)
            {
                output.gpuFrameMs = durationMs;
                frameStartTick = startTs;
                frameEndTick = endTs;
                hasFrameZone = true;
            }
        }

        if (hasFrameZone)
        {
            if (m_hasPrevFrameEndTick && frame.submitSeq == m_prevSubmitSeq + 1u)
            {
                const uint64_t gapTicks = (frameStartTick - m_prevFrameEndTick) & m_validMask;
                if (gapTicks <= (m_validMask >> 1))
                {
                    const double gapMs = static_cast<double>(gapTicks) * static_cast<double>(m_timestampPeriodNs) * 1e-6;
                    if (gapMs >= 0.0 && gapMs <= 500.0)
                        output.gpuFrameGapMs = static_cast<float>(gapMs);
                }
            }
            m_prevFrameEndTick = frameEndTick;
            m_prevSubmitSeq = frame.submitSeq;
            m_hasPrevFrameEndTick = true;
        }

        output.attemptedZoneCount = frame.attemptedZoneCount;
        output.truncated = (frame.attemptedZoneCount > MAX_ZONES_PER_FRAME);
    }

    void VulkanGpuProfiler::ResetFrameState(uint32_t frameIndex)
    {
        if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;

        FrameState& frame = m_frames[frameIndex];
        for (uint32_t i = 0; i < frame.recordedZoneCount; ++i)
            frame.zones[i].valid = false;
        frame.submitSeq = 0;
        frame.openDepth = 0;
        frame.overflowDepth = 0;
        frame.activeRecordedDepth = 0;
        frame.attemptedZoneCount = 0;
        frame.recordedZoneCount = 0;
        frame.allocatedQueryCount = 0;
        frame.recordingActive = false;
        frame.submitted = false;
    }

    void VulkanGpuProfiler::BeginCommandBuffer(uint32_t frameIndex, vk::raii::CommandBuffer& cmd)
    {
        if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;

        SyncGapReset();

        FrameState& frame = m_frames[frameIndex];
        if (!m_supported || !IsEnabled() || !*frame.queryPool)
        {
            frame.recordingActive = false;
            ClearGapState();
            return;
        }

        frame.recordingActive = true;
        cmd.resetQueryPool(*frame.queryPool, 0, MAX_QUERIES_PER_FRAME);
    }

    void VulkanGpuProfiler::MarkSubmitted(uint32_t frameIndex)
    {
        if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;
        FrameState& frame = m_frames[frameIndex];
        if (!frame.recordingActive)
            return;
        frame.submitted = true;
        frame.submitSeq = ++m_submitSeq;
    }

    void VulkanGpuProfiler::TogglePipelineExpanded(uint32_t pipelineId) noexcept
    {
        if (pipelineId >= 256u)
            return;
        const uint64_t bit = uint64_t{1} << (pipelineId & 63u);
        m_expandedPipelineMask[pipelineId >> 6u].fetch_xor(bit, std::memory_order_relaxed);
    }

    bool VulkanGpuProfiler::IsPipelineExpanded(uint32_t pipelineId) const noexcept
    {
        if (pipelineId >= 256u)
            return false;
        const uint64_t bit = uint64_t{1} << (pipelineId & 63u);
        return (m_expandedPipelineMask[pipelineId >> 6u].load(std::memory_order_relaxed) & bit) != 0ULL;
    }

    void VulkanGpuProfiler::BeginZone(
        uint32_t frameIndex,
        vk::raii::CommandBuffer& cmd,
        const char* name,
        uint32_t pipelineId,
        uint16_t repeatCount,
        bool expanded)
    {
        if (!m_supported || !IsEnabled() || frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;

        FrameState& frame = m_frames[frameIndex];
        if (!frame.recordingActive)
            return;
        ++frame.attemptedZoneCount;

        if (frame.openDepth >= MAX_ZONE_DEPTH)
        {
            ++frame.overflowDepth;
            return;
        }

        if (!*frame.queryPool ||
            frame.recordedZoneCount >= MAX_ZONES_PER_FRAME ||
            (frame.allocatedQueryCount + 2) > MAX_QUERIES_PER_FRAME)
        {
            frame.openStack[frame.openDepth++] = INVALID_ZONE;
            return;
        }

        const uint16_t zoneIdx = static_cast<uint16_t>(frame.recordedZoneCount++);
        ZoneRecord& rec = frame.zones[zoneIdx];
        CopyZoneName(rec.name, name);
        rec.depth = frame.activeRecordedDepth++;
        rec.startQuery = static_cast<uint16_t>(frame.allocatedQueryCount++);
        rec.endQuery = 0;
        rec.repeatCount = repeatCount;
        rec.pipelineId = pipelineId;
        rec.expanded = expanded;
        rec.valid = false;

        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eBottomOfPipe, *frame.queryPool, rec.startQuery);
        frame.openStack[frame.openDepth++] = zoneIdx;
    }

    void VulkanGpuProfiler::UpdateOpenZoneMeta(uint32_t frameIndex, uint16_t repeatCount, const char* name)
    {
        if (!m_supported || !IsEnabled() || frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;

        FrameState& frame = m_frames[frameIndex];
        if (!frame.recordingActive || frame.overflowDepth > 0 || frame.openDepth == 0)
            return;

        const uint16_t zoneIdx = frame.openStack[frame.openDepth - 1];
        if (zoneIdx == INVALID_ZONE || zoneIdx >= frame.recordedZoneCount)
            return;

        ZoneRecord& rec = frame.zones[zoneIdx];
        rec.repeatCount = repeatCount;
        if (name && name[0] != '\0')
            CopyZoneName(rec.name, name);
    }

    void VulkanGpuProfiler::EndZone(uint32_t frameIndex, vk::raii::CommandBuffer& cmd)
    {
        if (!m_supported || !IsEnabled() || frameIndex >= MAX_FRAMES_IN_FLIGHT)
            return;

        FrameState& frame = m_frames[frameIndex];
        if (!frame.recordingActive)
            return;
        if (frame.overflowDepth > 0)
        {
            --frame.overflowDepth;
            return;
        }
        if (frame.openDepth == 0)
            return;

        const uint16_t zoneIdx = frame.openStack[--frame.openDepth];
        if (zoneIdx == INVALID_ZONE || zoneIdx >= frame.recordedZoneCount)
            return;

        if (frame.activeRecordedDepth > 0)
            --frame.activeRecordedDepth;

        ZoneRecord& rec = frame.zones[zoneIdx];
        if (!*frame.queryPool || frame.allocatedQueryCount >= MAX_QUERIES_PER_FRAME)
            return;

        rec.endQuery = static_cast<uint16_t>(frame.allocatedQueryCount++);
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eBottomOfPipe, *frame.queryPool, rec.endQuery);
        rec.valid = true;
    }
}

#endif
