#pragma once
#include <array>
#include <cstdint>
#include <cstddef>
#include <Engine/Core.h>
#include <Engine/Graphics/ResourceHandle.h>
#include <Engine/Window.h>

namespace Zero::RHI
{
	using API = Zero::BackendType;
	using DrawSortKey = uint64_t;

	enum class RenderPass : uint64_t 
	{
        DepthPrepass = 0,
        Opaque       = 1,
        Sky          = 2,
        Transparent  = 3,
        UI           = 4
    };

	enum class DrawCmdType : uint8_t 
	{
		Arrays = 0,
		Indexed = 1,
		Instanced = 2,
		MultiDrawIndirect = 3,
		MultiDrawIndirectCount = 4,
		MultiDrawMeshTasksIndirect = 5,
		MultiDrawMeshTasksIndirectCount = 6
	};

	[[nodiscard]] static constexpr uint32_t QuantizeDepth(float ndcDepth)
    {
        return static_cast<uint32_t>(ndcDepth * 0x00FFFFFFu) & 0x00FFFFFFu;
    }

	[[nodiscard]] static constexpr DrawSortKey CreateSortKey(
    RenderPass pass, uint64_t subLayer, uint64_t pipelineId, uint64_t materialId, float depth)
	{
		uint64_t key = static_cast<uint64_t>(pass) << 60;
		key |= (subLayer & 0x0Full) << 56;

		if (pass == RenderPass::Transparent || pass == RenderPass::UI)
		{
			uint64_t invertedDepth = (~QuantizeDepth(depth)) & 0x00FFFFFFu;
			key |= (invertedDepth << 32);
			key |= (pipelineId << 16);
			key |= materialId;
		}
		else
		{
			uint64_t qDepth = QuantizeDepth(depth);
			key |= (pipelineId << 40);
			key |= (materialId << 24);
			key |= qDepth;
		}

		return key;
	}

	[[nodiscard]] static constexpr RenderPass GetRenderPassFromSortKey(DrawSortKey key) noexcept
	{
		return static_cast<RenderPass>((key >> 60) & 0xFull);
	}

	[[nodiscard]] static constexpr uint16_t GetPipelineIdFromSortKey(DrawSortKey key) noexcept
	{
		uint64_t pass = (key >> 60) & 0xFull;
		if (pass == static_cast<uint64_t>(RenderPass::Transparent) || pass == static_cast<uint64_t>(RenderPass::UI))
		{
			return static_cast<uint16_t>((key >> 16) & 0xFFFFu);
		}
		return static_cast<uint16_t>((key >> 40) & 0xFFFFu);
	}

	enum class IndexType : uint8_t
	{
		UInt32 = 0,
		UInt16 = 1
	};

	struct GeometryBinding
	{
		BufferHandle vertexBuffer;
		BufferHandle indexBuffer;
		IndexType indexType = IndexType::UInt32;
	};

	struct DrawPacket
	{
		DrawSortKey     sortKey;
		union {
			uint32_t packedHeader;
			struct {
				uint32_t transformIndex : 20;
				uint32_t geometryId     : 8;
				uint32_t cmdType        : 4; 
			};
		};

		union {
			struct {
				uint32_t vertexCount;
				uint32_t firstVertex;
			} arrays;

			struct {
				uint32_t indexCount;
				uint32_t firstIndex;
				int32_t vertexOffset;
			} indexed;

			struct {
				uint32_t indexCount;
				uint32_t instanceCount;
				uint32_t firstIndex;
				int32_t vertexOffset;
				uint32_t firstInstance;
			} instanced;

			struct {
				uint32_t indirectBufferId;
				uint32_t offset;
				uint32_t drawCount;
			} mdi;

			struct {
				uint32_t indirectBufferId;
				uint32_t countBufferId;
				uint32_t indirectOffset;
				uint32_t countOffset;
				uint32_t maxDrawCount;
			} mdiCount;
		};
	};

	static_assert(sizeof(DrawPacket) == 32, "DrawPacket must fit exactly in 32 bytes");

	struct DrawIndexedIndirectCommand
	{
		uint32_t indexCount;
		uint32_t instanceCount;
		uint32_t firstIndex;
		int32_t  vertexOffset;
		uint32_t firstInstance;
	};
	static_assert(sizeof(DrawIndexedIndirectCommand) == 20);

	struct DrawMeshTasksIndirectCommand
	{
		uint32_t groupCountX;
		uint32_t groupCountY;
		uint32_t groupCountZ;
	};
	static_assert(sizeof(DrawMeshTasksIndirectCommand) == 12);

	enum class ComputeBarrier : uint8_t
	{
		None = 0,
		ComputeToCompute = 1,
		ComputeToDrawIndirect = 2,
		ComputeToGraphics = 3,
		ComputeToHost = 4
	};

	struct alignas(16) ComputeDispatch
	{
		PipelineHandle pipeline;
		uint32_t groupCountX = 1;
		uint32_t groupCountY = 1;
		uint32_t groupCountZ = 1;
		uint32_t pushConstantSize = 0;
		ComputeBarrier barrier = ComputeBarrier::None;
		uint8_t padding[11]{};
		alignas(16) uint8_t pushConstants[128]{};
	};
	static_assert(sizeof(ComputeDispatch) == 160);
	static_assert(alignof(ComputeDispatch) == 16);
	static_assert(offsetof(ComputeDispatch, pushConstants) == 32);

	struct CullPushConstants
	{
		float frustumPlanes[24];
		uint64_t objectDataAddress;
		uint64_t indirectBufferAddress;
		uint64_t countBufferAddress;
		uint32_t maxObjects;
		uint32_t _pad;
	};
	static_assert(sizeof(CullPushConstants) == 128);
	static_assert(sizeof(CullPushConstants) <= sizeof(ComputeDispatch::pushConstants));
	static_assert(offsetof(CullPushConstants, frustumPlanes) == 0);
	static_assert(offsetof(CullPushConstants, objectDataAddress) == 96);
	static_assert(offsetof(CullPushConstants, indirectBufferAddress) == 104);
	static_assert(offsetof(CullPushConstants, countBufferAddress) == 112);
	static_assert(offsetof(CullPushConstants, maxObjects) == 120);

	inline constexpr uint32_t MAX_GPU_PROFILE_ZONES = 96;

	struct GpuZoneTiming
	{
		char name[48]{};
		float durationMs = 0.0f;
		uint16_t depth = 0;
		uint16_t repeatCount = 1;
		uint32_t pipelineId = 0xFFFFFFFFu;
		bool expanded = false;
	};

	struct FrameTimingStats
	{
		uint64_t frameIndex = 0;

		float cpuBeginFrameMs = 0.0f;
		float cpuFenceWaitMs = 0.0f;
		float cpuImageFenceWaitMs = 0.0f;
		float cpuQueryCollectMs = 0.0f;
		float cpuAcquireImageMs = 0.0f;
		float cpuDrawSortMs = 0.0f;
		float cpuTransfersMs = 0.0f;
		float cpuRenderRecordMs = 0.0f;
		float cpuSwapPresentMs = 0.0f;
		float cpuRenderTotalMs = 0.0f;
		float cpuPostFrameMs = 0.0f;
		float cpuQueuePopWaitMs = 0.0f;
		float cpuMainFrameMs = 0.0f;
		float cpuMainAcquireSlotMs = 0.0f;

		float gpuFrameMs = 0.0f;
		float gpuFrameGapMs = 0.0f;
		uint32_t zoneCount = 0;
		uint32_t attemptedZoneCount = 0;
		uint32_t stagingFlushCount = 0;
		uint32_t secondFenceWaitHit = 0;
		uint32_t swapchainImageCount = 0;
		uint64_t gpuSlotFrameOffset = 0;
		char presentModeName[32]{};
		std::array<GpuZoneTiming, MAX_GPU_PROFILE_ZONES> zones{};
		bool timestampsSupported = false;
		bool truncated = false;
	};
}
