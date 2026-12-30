#pragma once
#include <cstdint>
#include <memory>
#include <Engine/Core.h>
#include "Graphics/Renderer/core/Framequeue.h"
#include "Graphics/Renderer/core/GpuEpochTracker.h"
#include "Graphics/Renderer/core/RenderQueueCompaction.h"
#include <Engine/Thread/Thread.h>
#include <Engine/Thread/Mutex.h>
#include <functional>
#include <vector>
#include <Engine/Window.h>
#include <Engine/Graphics/RHITypes.h>
#include "Graphics/Renderer/RenderInterfaceImpl.h"

namespace Zero
{
	class GraphicsDevice;
	class Texture;

	class Renderer
	{
	private:
		Renderer();
		Renderer(const Renderer&) = delete;
		Renderer& operator=(const Renderer&) = delete;
	public:
		~Renderer();

		static Renderer& Get();

		void Init(RHI::API api, Window* window);
		void Shutdown();
		void WaitIdle();

#ifdef ZERO_ENABLE_IMGUI_TOOLS
		void InitImGui();
		void ShutdownImGui();

		// Uploads pending Dear ImGui texture updates synchronously on the render
		// thread (blocks until done). Safe to call from the main thread.
		void UpdateImGuiTextures();
#endif

		void OnRenderSurfaceResize();

		// Called from main thread
		void RequestFrame();

		void SubmitFrame(FrameData* frame);

		void SubmitRenderCommand(std::move_only_function<void()> cmd);

		bool ReadbackTexture(TextureHandle handle, std::vector<uint8_t>& outBytes);
		void ArmFrameCapture();
		bool ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight);

		[[nodiscard]] RHI::FrameTimingStats GetFrameTimings() const;
		void SetGpuProfilerEnabled(bool enabled);
		[[nodiscard]] bool IsGpuProfilerEnabled() const noexcept;
		void ToggleGpuProfilePipelineExpanded(uint32_t pipelineId);
		[[nodiscard]] uint64_t GetLastSubmittedEpoch() const noexcept;
		[[nodiscard]] uint64_t GetCompletedGpuEpoch() const noexcept;
		[[nodiscard]] FrameAllocation AllocateFrameBuffer(FrameData& frame, uint64_t byteSize, uint64_t alignment = 0) noexcept;
		void ReportMainThreadTimings(float frameMs, float acquireSlotMs) noexcept;

	private:
		void RenderLoop();
		void ProcessResourceRequests();
		void ProcessTextureRequests(bool canStageUploads);
		void ReclaimRetiredTextures(bool forceDrainAll);
		void AdvanceRetiredTextureSubmits(bool wasSubmitted);
		void ReclaimDeferredDestroys(bool forceDrainAll);
		void AdvanceDeferredDestroySubmits(bool wasSubmitted);
		void ExecuteRenderCommands();

	private:
		Zero::Mutex m_CommandMutex;
		std::vector<std::move_only_function<void()>> m_RenderCommands;
		std::unique_ptr<class GraphicsDevice> m_backend;
		Window* m_window = nullptr;
		RHI::API m_API = RHI::API::Vulkan;

		FrameQueue m_queue;
		Thread m_renderThread;
		std::atomic<bool> m_running{false};
		std::atomic<bool> m_initialized{ false };
		std::atomic<bool> m_hasPendingCommands{false};
		std::atomic<bool> m_gpuProfilerEnabled{true};

		std::vector<DeferredDestroyEntry> m_deferredDestroys;

		struct RetiredTexture {
			TextureHandle handle{};
			Texture* resource = nullptr;
			uint32_t pendingQueueSubmits = 0;
			uint64_t retireFenceEpoch = 0;
		};
		std::vector<RetiredTexture> m_retiredTextures;
		std::vector<TextureOpRequest> m_carriedTextureOps;
		std::vector<std::move_only_function<void()>> m_scratchRenderCommands;
		std::vector<BufferCreateRequest> m_scratchBufferCreates;
		std::vector<BufferOpRequest> m_scratchBufferOps;
		std::vector<PipelineCreateRequest> m_scratchPipelineCreates;
		std::vector<ComputePipelineCreateRequest> m_scratchComputePipelineCreates;
		std::vector<ResourceDestroyRequest> m_scratchResourceDestroys;
		struct TextureMetaCreateCommit {
			uint16_t index = 0;
			uint16_t generation = 0;
			uint32_t mipLevels = 0;
			std::array<uint32_t, kMaxTextureMipLevels> storageBindlessIndices{};
		};
		struct TextureMetaUpdateCommit {
			uint16_t index = 0;
			uint16_t generation = 0;
		};
		std::vector<TextureOpRequest> m_scratchTextureOps;
		std::vector<TextureMetaCreateCommit> m_scratchTextureCreateCommits;
		std::vector<TextureMetaUpdateCommit> m_scratchTextureUpdateCommits;
		std::vector<uint32_t> m_scratchDestroyedTextureIds;
		FlatKeySet m_scratchDestroyedTextureSet;

#ifdef ZERO_ENABLE_PROFILING
		mutable Zero::Mutex m_timingsMutex;
		RHI::FrameTimingStats m_latestTimings{};
		uint64_t m_completedFrameCount = 0;
		std::atomic<float> m_mainFrameMs{0.0f};
		std::atomic<float> m_mainAcquireSlotMs{0.0f};
#endif
	};
}
