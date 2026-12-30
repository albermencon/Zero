#include "pch.h"
#include <Engine/Window.h>
#include <Engine/Log.h>
#include <Engine/Thread/ScopedLock.h>
#include <Engine/Profiler/Profiler.h>
#include <chrono>
#include <semaphore>
#include <algorithm>
#include "Graphics/core/GraphicsCore.h"
#include "Graphics/core/Buffer.h"
#include "Graphics/core/Texture.h"
#include "Graphics/BackendFactory/GraphicsBackendFactory.h"
#include "Graphics/Renderer/RenderInterfaceImpl.h"
#include "Graphics/Renderer/Renderer.h"
#include "Graphics/core/Pipeline.h"

namespace Zero
{
	static bool initialized = false;

	Renderer& Renderer::Get()
	{
		static Renderer instance;
		return instance;
	}

	Renderer::Renderer()
	{
	}

	Renderer::~Renderer()
	{
	}

	void Renderer::Init(RHI::API api, Window* window)
	{
		ZERO_CORE_ASSERT(!m_initialized.load(), "Renderer already initialized");
		m_API = api;
		m_window = window;

		m_backend = GraphicsBackend::Create(api, *window);
		ZERO_CORE_ASSERT(m_backend, "Failed to create RenderBackend");
		m_backend->SetGpuProfilerEnabled(m_gpuProfilerEnabled.load(std::memory_order_relaxed));
		auto& riImpl = RenderInterfaceImpl::Get();
		riImpl.bindlessCapacity = m_backend->GetBindlessCapacity();
		riImpl.supportsSceneDepthSampling = m_backend->SupportsSceneDepthSampling();
		riImpl.supportsStorageImages = m_backend->SupportsStorageImages();
		riImpl.supportsMeshShaders = m_backend->SupportsMeshShaders();

		// 
		m_running.store(true, std::memory_order_release);

		// Backend must exist before the thread starts
		m_renderThread = Thread(&Renderer::RenderLoop, this);
		m_initialized.store(true);
		ZERO_CORE_INFO("Renderer initialized");
	}

	void Renderer::Shutdown()
	{
		if (!m_initialized.load(std::memory_order_acquire)) return;

		m_running.store(false, std::memory_order_release);
		m_queue.Notify();

		if (m_renderThread.Joinable())
			m_renderThread.Join();

		if (m_backend)
		{
			m_backend->OnFinished();

			auto& impl = RenderInterfaceImpl::Get();
			
			ReclaimDeferredDestroys(true);
			impl.bufferRegistry.ForEach([this](BufferHandle h, Buffer* b) {
				if (b) m_backend->DestroyBuffer(b);
			});
			ReclaimRetiredTextures(true);
			impl.textureRegistry.ForEach([this, &impl](TextureHandle h, Texture* t) {
				if (t)
				{
					m_backend->UnregisterBindlessTexture(h.GetIndex(), t);
					m_backend->DestroyTexture(t);
					impl.liveNativeTextures.fetch_sub(1, std::memory_order_relaxed);
				}
			});
			impl.pipelineRegistry.ForEach([this](PipelineHandle, Pipeline* pipeline) {
				if (!pipeline)
					return;
				if (pipeline->IsCompute())
					m_backend->DestroyComputePipeline(static_cast<ComputePipeline*>(pipeline));
				else
					m_backend->DestroyGraphicsPipeline(static_cast<GraphicsPipeline*>(pipeline));
			});

			m_retiredTextures.clear();
			m_carriedTextureOps.clear();
			m_scratchRenderCommands.clear();
			m_scratchBufferCreates.clear();
			m_scratchBufferOps.clear();
			m_scratchPipelineCreates.clear();
			m_scratchComputePipelineCreates.clear();
			m_scratchResourceDestroys.clear();
			m_scratchTextureOps.clear();
			m_scratchTextureCreateCommits.clear();
			m_scratchTextureUpdateCommits.clear();
			m_scratchDestroyedTextureIds.clear();
			impl.Clear();
			m_deferredDestroys.clear();
		}

		m_backend.reset();
		m_initialized.store(false, std::memory_order_release);
		ZERO_CORE_WARN("Renderer shut down");
	}

	void Renderer::WaitIdle()
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_running.load(std::memory_order_acquire))
			return;

		for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
			m_queue.Adquire();
		for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i)
			m_queue.FrameConsumed();

		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, &sem]() {
			if (m_backend)
			{
				m_backend->OnFinished();
				ReclaimRetiredTextures(true);
				ReclaimDeferredDestroys(true);
			}
			sem.release();
		});
		sem.acquire();
	}

	void Renderer::OnRenderSurfaceResize()
	{
		m_backend->OnRenderSurfaceResize();
	}

	void Renderer::RequestFrame()
	{
		m_queue.Adquire();
	}

	void Renderer::SubmitFrame(FrameData* frame)
	{
		(void)m_queue.Push(frame);
	}

	void Renderer::SubmitRenderCommand(std::move_only_function<void()> cmd)
	{
		{
			Zero::ScopedLock lock(m_CommandMutex);
			m_RenderCommands.push_back(std::move(cmd));
			m_hasPendingCommands.store(true, std::memory_order_release);
		}
		m_queue.Notify();
	}

	void Renderer::ExecuteRenderCommands()
	{
		if (!m_hasPendingCommands.load(std::memory_order_acquire))
			return;

		m_scratchRenderCommands.clear();
		{
			Zero::ScopedLock lock(m_CommandMutex);
			m_scratchRenderCommands.swap(m_RenderCommands);
			m_hasPendingCommands.store(false, std::memory_order_release);
		}
		for (auto& cmd : m_scratchRenderCommands)
		{
			cmd();
		}
		m_scratchRenderCommands.clear();
	}

#ifdef ZERO_ENABLE_IMGUI_TOOLS
	void Renderer::InitImGui()
	{
		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, &sem]() {
			m_backend->InitImGui();
			sem.release();
		});
		sem.acquire();
	}

	void Renderer::ShutdownImGui()
	{
		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, &sem]() {
			m_backend->ShutdownImGui();
			sem.release();
		});
		sem.acquire();
	}

	void Renderer::UpdateImGuiTextures()
	{
		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, &sem]() {
			m_backend->UpdateImGuiTextures();
			sem.release();
		});
		sem.acquire();
	}
#endif

	bool Renderer::ReadbackTexture(TextureHandle handle, std::vector<uint8_t>& outBytes)
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_running.load(std::memory_order_acquire) || !handle.IsValid())
			return false;

		bool ok = false;
		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, handle, &outBytes, &ok, &sem]() {
			if (m_backend)
			{
				auto& impl = RenderInterfaceImpl::Get();
				Texture* tex = impl.textureRegistry.GetBackendResource(handle);
				if (tex)
					ok = m_backend->ReadbackTexture(tex, outBytes);
			}
			sem.release();
		});
		sem.acquire();
		return ok;
	}

	void Renderer::ArmFrameCapture()
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_running.load(std::memory_order_acquire))
			return;

		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, &sem]() {
			if (m_backend)
				m_backend->ArmFrameCapture();
			sem.release();
		});
		sem.acquire();
	}

	bool Renderer::ReadCapturedFrame(std::vector<uint8_t>& outRgba, uint32_t& outWidth, uint32_t& outHeight)
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_running.load(std::memory_order_acquire))
			return false;

		bool ok = false;
		std::binary_semaphore sem(0);
		SubmitRenderCommand([this, &outRgba, &outWidth, &outHeight, &ok, &sem]() {
			if (m_backend)
				ok = m_backend->ReadCapturedFrame(outRgba, outWidth, outHeight);
			sem.release();
		});
		sem.acquire();
		return ok;
	}

	void Renderer::RenderLoop()
	{
		m_renderThread.SetName("RendererThread");
		m_renderThread.SetPriority(ThreadPriority::High);
		ZERO_CORE_INFO("Initialized render thread");

		ZERO_PROFILE_THREAD("RendererThread");
		ZERO_PROFILE_FUNCTION();
#ifdef ZERO_ENABLE_PROFILING
		using Clock = std::chrono::steady_clock;
		auto elapsedMs = [](Clock::time_point start, Clock::time_point end) -> float {
			return std::chrono::duration<float, std::milli>(end - start).count();
		};
		float accumPostFrameMs = 0.0f;
		float accumQueuePopWaitMs = 0.0f;
#endif
		constexpr int kSpinIterations = 48;
		while (m_running.load(std::memory_order_acquire))
		{
#ifdef ZERO_ENABLE_PROFILING
			const auto tLoopTop = Clock::now();
#endif
			ExecuteRenderCommands();

#ifdef ZERO_ENABLE_PROFILING
			const auto tPopStart = Clock::now();
#endif
			FrameData* frame = nullptr;
			bool gotFrame = m_queue.Pop(frame);
			if (!gotFrame)
			{
				for (int i = 0; i < kSpinIterations; ++i)
				{
					Thread::CpuRelax();
					if (m_queue.Pop(frame))
					{
						gotFrame = true;
						break;
					}
					if (m_hasPendingCommands.load(std::memory_order_acquire) ||
						!m_running.load(std::memory_order_acquire))
						break;
				}
			}
			if (!gotFrame)
			{
				if (m_hasPendingCommands.load(std::memory_order_acquire) ||
					!m_running.load(std::memory_order_acquire))
				{
#ifdef ZERO_ENABLE_PROFILING
					const auto tNow = Clock::now();
					accumQueuePopWaitMs += elapsedMs(tPopStart, tNow);
					accumPostFrameMs += elapsedMs(tLoopTop, tNow);
#endif
					continue;
				}

				const uint32_t observedEpoch = m_queue.GetWakeEpoch();
				if (m_queue.Pop(frame))
				{
					gotFrame = true;
				}
				else if (!m_hasPendingCommands.load(std::memory_order_acquire) &&
					m_running.load(std::memory_order_acquire))
				{
					m_queue.WaitForWake(observedEpoch);
#ifdef ZERO_ENABLE_PROFILING
					const auto tNow = Clock::now();
					accumQueuePopWaitMs += elapsedMs(tPopStart, tNow);
					accumPostFrameMs += elapsedMs(tLoopTop, tNow);
#endif
					continue;
				}
			}
#ifdef ZERO_ENABLE_PROFILING
			const auto tPopEnd = Clock::now();
			const float thisQueuePopWaitMs = accumQueuePopWaitMs + elapsedMs(tPopStart, tPopEnd);
			const float thisPostFrameMs = accumPostFrameMs + elapsedMs(tLoopTop, tPopEnd);
			accumQueuePopWaitMs = 0.0f;
			accumPostFrameMs = 0.0f;
#endif
			if (!gotFrame)
				continue;

#ifdef ZERO_ENABLE_PROFILING
			const auto tFrameStart = tPopEnd;
			const bool frameBegan = m_backend->BeginFrame();
			const auto tAfterBegin = Clock::now();
			if (!frameBegan)
#else
			if (!m_backend->BeginFrame())
#endif
			{
				if (frame)
				{
					m_backend->CommitFrameAllocations(frame, false);
					frame->Clear();
				}
				ProcessTextureRequests(false);
				AdvanceRetiredTextureSubmits(false);
				AdvanceDeferredDestroySubmits(false);
				ReclaimRetiredTextures(false);
				ReclaimDeferredDestroys(false);
				m_queue.FrameConsumed();
				Thread::Sleep(1);
#ifdef ZERO_ENABLE_PROFILING
				accumPostFrameMs = 0.0f;
				accumQueuePopWaitMs = 0.0f;
#endif
				continue;
			}

			ProcessResourceRequests();

			if (frame && !frame->drawPackets.empty())
			{
				std::sort(frame->drawPackets.begin(), frame->drawPackets.end(),
					[](const RHI::DrawPacket& a, const RHI::DrawPacket& b) noexcept {
						return a.sortKey < b.sortKey;
					});
			}

#ifdef ZERO_ENABLE_PROFILING
			const auto tBeforeTransfers = Clock::now();
			m_backend->FlushTransfers();
			const auto tBeforeRender = Clock::now();
			m_backend->RenderFrame(frame);
			const auto tBeforeSwap = Clock::now();
			m_backend->SwapBuffers();
			const auto tFrameEnd = Clock::now();

			RHI::FrameTimingStats stats = m_backend->GetLastFrameTimings();
			stats.frameIndex = ++m_completedFrameCount;
			stats.cpuBeginFrameMs = elapsedMs(tFrameStart, tAfterBegin);
			stats.cpuDrawSortMs = elapsedMs(tAfterBegin, tBeforeTransfers);
			stats.cpuTransfersMs = elapsedMs(tBeforeTransfers, tBeforeRender);
			stats.cpuRenderRecordMs = std::max(0.0f, elapsedMs(tBeforeRender, tBeforeSwap) - stats.cpuImageFenceWaitMs);
			stats.cpuSwapPresentMs = elapsedMs(tBeforeSwap, tFrameEnd);
			stats.cpuRenderTotalMs = elapsedMs(tFrameStart, tFrameEnd);
			stats.cpuPostFrameMs = thisPostFrameMs;
			stats.cpuQueuePopWaitMs = thisQueuePopWaitMs;
			stats.cpuMainFrameMs = m_mainFrameMs.load(std::memory_order_relaxed);
			stats.cpuMainAcquireSlotMs = m_mainAcquireSlotMs.load(std::memory_order_relaxed);

			{
				Zero::ScopedLock lock(m_timingsMutex);
				m_latestTimings = stats;
			}
#else
			m_backend->FlushTransfers();
			m_backend->RenderFrame(frame);
			m_backend->SwapBuffers();
#endif

#ifdef ZERO_ENABLE_PROFILING
			const auto tPostStart = Clock::now();
#endif
			if (frame)
			{
				m_backend->CommitFrameAllocations(frame, true);
				frame->graph.clear();
				frame->sceneGraph = {};
			}
			m_queue.FrameConsumed();
			AdvanceRetiredTextureSubmits(true);
			AdvanceDeferredDestroySubmits(true);
			ZERO_PROFILE_FRAME_NAME("Render");
#ifdef ZERO_ENABLE_PROFILING
			accumPostFrameMs = elapsedMs(tPostStart, Clock::now());
#endif
		}
	}

	RHI::FrameTimingStats Renderer::GetFrameTimings() const
	{
#ifdef ZERO_ENABLE_PROFILING
		Zero::ScopedLock lock(m_timingsMutex);
		return m_latestTimings;
#else
		return {};
#endif
	}

	void Renderer::SetGpuProfilerEnabled(bool enabled)
	{
		m_gpuProfilerEnabled.store(enabled, std::memory_order_relaxed);
		if (m_backend)
			m_backend->SetGpuProfilerEnabled(enabled);
	}

	void Renderer::ToggleGpuProfilePipelineExpanded(uint32_t pipelineId)
	{
		if (m_backend)
			m_backend->ToggleGpuProfilePipelineExpanded(pipelineId);
	}

	bool Renderer::IsGpuProfilerEnabled() const noexcept
	{
#ifdef ZERO_ENABLE_PROFILING
		if (m_backend)
			return m_backend->IsGpuProfilerEnabled();
		return m_gpuProfilerEnabled.load(std::memory_order_relaxed);
#else
		return false;
#endif
	}

	uint64_t Renderer::GetLastSubmittedEpoch() const noexcept
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_backend)
			return 0;
		return m_backend->GetLastSubmittedEpoch();
	}

	uint64_t Renderer::GetCompletedGpuEpoch() const noexcept
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_backend)
			return 0;
		return m_backend->GetCompletedGpuEpoch();
	}

	FrameAllocation Renderer::AllocateFrameBuffer(FrameData& frame, uint64_t byteSize, uint64_t alignment) noexcept
	{
		if (!m_initialized.load(std::memory_order_acquire) || !m_backend)
			return {};
		return m_backend->AllocateFrameBuffer(frame, byteSize, alignment);
	}

	void Renderer::ReportMainThreadTimings(float frameMs, float acquireSlotMs) noexcept
	{
#ifdef ZERO_ENABLE_PROFILING
		m_mainFrameMs.store(frameMs, std::memory_order_relaxed);
		m_mainAcquireSlotMs.store(acquireSlotMs, std::memory_order_relaxed);
#else
		(void)frameMs;
		(void)acquireSlotMs;
#endif
	}

	void Renderer::ProcessResourceRequests()
	{
		auto& impl = RenderInterfaceImpl::Get();

		m_scratchBufferCreates.clear();
		m_scratchBufferOps.clear();
		m_scratchPipelineCreates.clear();
		m_scratchComputePipelineCreates.clear();
		m_scratchResourceDestroys.clear();

		{
			Zero::ScopedLock lock(impl.queueMutex);
			m_scratchBufferCreates.swap(impl.pendingBuffers);
			m_scratchBufferOps.swap(impl.pendingBufferOps);
			m_scratchPipelineCreates.swap(impl.pendingPipelines);
			m_scratchComputePipelineCreates.swap(impl.pendingComputePipelines);
			m_scratchResourceDestroys.swap(impl.pendingDestroys);
		}

		// Process Buffer Creations
		for (auto& req : m_scratchBufferCreates)
		{
			if (!req.ownedInitialData.empty())
			{
				req.desc.initialData = req.ownedInitialData.data();
				req.desc.initialDataSize = req.ownedInitialData.size();
			}
			Buffer* buffer = m_backend->CreateBuffer(req.desc);
			if (buffer)
			{
				const uint32_t idx = req.handle.GetIndex();
				if (idx > 0 && idx < impl.bufferMeta.size())
				{
					uint8_t access = 0;
					if (req.desc.memory == MemoryDomain::GPUtoCPU)
						access = kBufferHostRead;
					else if (req.desc.memory == MemoryDomain::CPUtoGPU || req.desc.memory == MemoryDomain::CPUtoGPU_Coherent)
						access = kBufferHostWrite;
					void* ptr = access ? buffer->GetMappedPtr() : nullptr;
					impl.bufferMeta[idx].mappedPtr.store(ptr, std::memory_order_release);
					impl.bufferMeta[idx].byteSize.store(ptr ? static_cast<uint64_t>(buffer->GetSize()) : 0u, std::memory_order_release);
					impl.bufferMeta[idx].hostAccess.store(ptr ? access : 0u, std::memory_order_release);
				}
				if (!impl.bufferRegistry.MarkReady(req.handle, buffer))
				{
					if (idx > 0 && idx < impl.bufferMeta.size())
					{
						impl.bufferMeta[idx].hostAccess.store(0u, std::memory_order_release);
						impl.bufferMeta[idx].mappedPtr.store(nullptr, std::memory_order_release);
						impl.bufferMeta[idx].byteSize.store(0u, std::memory_order_release);
					}
					m_backend->DestroyBuffer(buffer);
				}
			}
			else
			{
				ZERO_CORE_ERROR("Failed to create buffer for handle {0}", req.handle.GetId());
				impl.bufferRegistry.MarkFailed(req.handle);
			}
		}

		// Process Buffer Updates and Copies in FIFO order
		for (const auto& req : m_scratchBufferOps)
		{
			if (req.type == BufferOpRequest::Type::Update)
			{
				Buffer* buffer = impl.bufferRegistry.GetBackendResource(req.dst);
				if (buffer)
				{
					m_backend->UpdateBuffer(buffer, req.dstOffset, req.data.data(), req.data.size());
				}
			}
			else
			{
				Buffer* src = impl.bufferRegistry.GetBackendResource(req.src);
				Buffer* dst = impl.bufferRegistry.GetBackendResource(req.dst);
				if (!src || !dst)
				{
					ZERO_CORE_ERROR("CopyBuffer dropped: missing backend buffer (src={}, dst={})",
									req.src.GetId(), req.dst.GetId());
					continue;
				}
				if (req.srcOffset > src->GetSize() || req.size > src->GetSize() - req.srcOffset ||
					req.dstOffset > dst->GetSize() || req.size > dst->GetSize() - req.dstOffset)
				{
					ZERO_CORE_ERROR("CopyBuffer out of bounds (srcOffset={}, dstOffset={}, size={}, srcSize={}, dstSize={})",
									req.srcOffset, req.dstOffset, req.size, src->GetSize(), dst->GetSize());
					continue;
				}
				if (src == dst && req.srcOffset < req.dstOffset + req.size && req.dstOffset < req.srcOffset + req.size)
				{
					ZERO_CORE_ERROR("CopyBuffer rejected overlapping self-copy");
					continue;
				}
				if (!hasUsage(src->GetUsage(), BufferUsage::TransferSrc) ||
					(!hasUsage(dst->GetUsage(), BufferUsage::TransferDst) && dst->GetMemoryDomain() != MemoryDomain::GPU))
				{
					ZERO_CORE_ERROR("CopyBuffer missing TransferSrc/TransferDst usage flags");
					continue;
				}
				m_backend->CopyBuffer(src, req.srcOffset, dst, req.dstOffset, req.size);
			}
		}

		// Process Texture Creations, Updates, and Retirements
		ProcessTextureRequests(true);
		ReclaimRetiredTextures(false);

		// Process Graphics Pipeline Creations
		for (auto& req : m_scratchPipelineCreates)
		{
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
			req.desc.debugName = req.ownedDebugName.empty() ? nullptr : req.ownedDebugName.c_str();
#endif
			GraphicsPipeline* pipeline = m_backend->CreateGraphicsPipeline(req.desc);
			if (pipeline)
			{
				Pipeline* basePipeline = pipeline;
				impl.pipelineRegistry.MarkReady(req.handle, basePipeline);
			}
			else
			{
				ZERO_CORE_ERROR("Failed to create graphics pipeline for handle {0}", req.handle.GetId());
				impl.pipelineRegistry.MarkFailed(req.handle);
			}
		}

		// Process Compute Pipeline Creations
		for (auto& req : m_scratchComputePipelineCreates)
		{
#if defined(ZERO_DEBUG) || defined(ZERO_ENABLE_PROFILING)
			req.desc.debugName = req.ownedDebugName.empty() ? nullptr : req.ownedDebugName.c_str();
#endif
			ComputePipeline* pipeline = m_backend->CreateComputePipeline(req.desc);
			if (pipeline)
			{
				Pipeline* basePipeline = pipeline;
				impl.pipelineRegistry.MarkReady(req.handle, basePipeline);
			}
			else
			{
				ZERO_CORE_ERROR("Failed to create compute pipeline for handle {0}", req.handle.GetId());
				impl.pipelineRegistry.MarkFailed(req.handle);
			}
		}

		for (const auto& req : m_scratchResourceDestroys)
		{
			m_deferredDestroys.push_back(DeferredDestroyEntry{
				req.handleValue,
				static_cast<uint32_t>(req.type),
				MAX_FRAMES_IN_FLIGHT,
				0u
			});
		}

		ReclaimDeferredDestroys(false);

		m_scratchBufferCreates.clear();
		m_scratchBufferOps.clear();
		m_scratchPipelineCreates.clear();
		m_scratchComputePipelineCreates.clear();
		m_scratchResourceDestroys.clear();
	}

	void Renderer::ProcessTextureRequests(bool canStageUploads)
	{
		auto& impl = RenderInterfaceImpl::Get();
		m_scratchTextureOps.clear();
		m_scratchTextureOps.swap(m_carriedTextureOps);
		m_scratchTextureCreateCommits.clear();
		m_scratchTextureUpdateCommits.clear();
		m_scratchDestroyedTextureIds.clear();

		{
			Zero::ScopedLock lock(impl.queueMutex);
			if (!impl.pendingTextureOps.empty())
			{
				m_scratchTextureOps.insert(
					m_scratchTextureOps.end(),
					std::make_move_iterator(impl.pendingTextureOps.begin()),
					std::make_move_iterator(impl.pendingTextureOps.end())
				);
				impl.pendingTextureOps.clear();
			}
		}

		for (auto& op : m_scratchTextureOps)
		{
			switch (op.type)
			{
			case TextureOpRequest::Type::Create:
			{
				impl.pendingTextureCreates.fetch_sub(1, std::memory_order_relaxed);
				if (impl.textureRegistry.GetState(op.handle) != ResourceState::Pending)
				{
					// Canceled before native allocation
					break;
				}

				op.desc.debugName = op.ownedDebugName.empty() ? nullptr : op.ownedDebugName.c_str();
				Texture* tex = m_backend->CreateTexture(op.desc);
				if (!tex)
				{
					ZERO_CORE_ERROR("Failed to create texture for handle {}", op.handle.GetId());
					impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
					impl.textureRegistry.MarkFailed(op.handle);
					break;
				}

				m_backend->RegisterBindlessTexture(op.handle.GetIndex(), tex);
				{
					const uint32_t texMips = tex->GetMipLevels();
					const uint32_t mipCount = std::min(texMips, kMaxTextureMipLevels);
					TextureMetaCreateCommit commit{};
					commit.index = op.handle.GetIndex();
					commit.generation = op.handle.GetGeneration();
					commit.mipLevels = texMips;
					for (uint32_t mip = 0; mip < kMaxTextureMipLevels; ++mip)
						commit.storageBindlessIndices[mip] = mip < mipCount ? m_backend->GetStorageBindlessIndex(tex, mip) : UINT32_MAX;
					m_scratchTextureCreateCommits.push_back(commit);
				}

				if (!impl.textureRegistry.MarkReady(op.handle, tex))
				{
					m_backend->DestroyTexture(tex);
					break;
				}
				impl.liveNativeTextures.fetch_add(1, std::memory_order_relaxed);
				break;
			}

			case TextureOpRequest::Type::Update:
			{
				const ResourceState state = impl.textureRegistry.GetState(op.handle);
				if (!canStageUploads)
				{
					if (state == ResourceState::Pending || state == ResourceState::Ready)
						m_carriedTextureOps.push_back(std::move(op));
					break;
				}

				if (state != ResourceState::Ready)
					break;

				Texture* tex = impl.textureRegistry.GetBackendResource(op.handle);
				if (!tex)
					break;

				TextureUpdate upd{};
				upd.data = op.data.data();
				upd.dataSize = op.data.size();
				upd.mipLevel = op.mipLevel;
				upd.arrayLayer = op.arrayLayer;
				upd.width = op.width;
				upd.height = op.height;
				upd.dstX = op.dstX;
				upd.dstY = op.dstY;
				upd.dstZ = op.dstZ;
				upd.depth = op.depth;
				upd.srcRowPitch = 0;

				if (m_backend->UpdateTexture(tex, upd))
				{
					impl.totalTextureUploadedBytes.fetch_add(op.data.size(), std::memory_order_relaxed);
					m_scratchTextureUpdateCommits.push_back(TextureMetaUpdateCommit{
						op.handle.GetIndex(),
						op.handle.GetGeneration()
					});
				}
				else
				{
					impl.failedTextureRequests.fetch_add(1, std::memory_order_relaxed);
				}
				break;
			}

			case TextureOpRequest::Type::Destroy:
			{
				m_scratchDestroyedTextureIds.push_back(op.handle.GetId());

				Texture* tex = impl.textureRegistry.GetBackendResource(op.handle);
				if (!tex)
				{
					impl.textureRegistry.ReclaimSlot(op.handle);
				}
				else
				{
					m_retiredTextures.push_back(RetiredTexture{
						op.handle,
						tex,
						MAX_FRAMES_IN_FLIGHT,
						0
					});
					impl.retiredTexturesPendingFence.fetch_add(1, std::memory_order_relaxed);
				}
				break;
			}
			}
		}

		FilterByRemovedKeys(
			m_carriedTextureOps,
			m_scratchDestroyedTextureIds,
			m_scratchDestroyedTextureSet,
			[](const TextureOpRequest& carried) { return carried.handle.GetId(); });

		if (!m_scratchTextureCreateCommits.empty() || !m_scratchTextureUpdateCommits.empty())
		{
			Zero::ScopedLock lock(impl.queueMutex);
			for (const auto& commit : m_scratchTextureCreateCommits)
			{
				auto& meta = impl.textureMeta[commit.index];
				if (meta.alive && meta.generation == commit.generation)
				{
					for (uint32_t mip = 0; mip < kMaxTextureMipLevels; ++mip)
						meta.storageBindlessIndices[mip].store(
							commit.storageBindlessIndices[mip],
							std::memory_order_release);
					meta.mipLevels.store(commit.mipLevels, std::memory_order_release);
				}
			}
			for (const auto& commit : m_scratchTextureUpdateCommits)
			{
				auto& meta = impl.textureMeta[commit.index];
				if (meta.alive && meta.generation == commit.generation)
					++meta.stagedUpdates;
			}
		}

		m_scratchTextureCreateCommits.clear();
		m_scratchTextureUpdateCommits.clear();
		m_scratchDestroyedTextureIds.clear();
		m_scratchTextureOps.clear();
	}

	void Renderer::AdvanceRetiredTextureSubmits(bool wasSubmitted)
	{
		if (m_retiredTextures.empty())
			return;

		const uint64_t epoch = m_backend->GetLastSubmittedEpoch();
		for (auto& r : m_retiredTextures)
		{
			if (r.pendingQueueSubmits > 0)
			{
				--r.pendingQueueSubmits;
				if (r.pendingQueueSubmits == 0)
				{
					r.retireFenceEpoch = wasSubmitted ? epoch : m_backend->GetLastSubmittedEpoch();
				}
			}
		}
	}

	void Renderer::ReclaimRetiredTextures(bool forceDrainAll)
	{
		if (m_retiredTextures.empty())
			return;

		auto& impl = RenderInterfaceImpl::Get();
		const uint64_t completedEpoch = m_backend->GetCompletedGpuEpoch();

		CompactUnorderedIf(m_retiredTextures, [&](RetiredTexture& r) -> bool
		{
			const bool fenceDone = forceDrainAll ||
				(r.pendingQueueSubmits == 0 && completedEpoch >= r.retireFenceEpoch);
			if (!fenceDone)
				return false;

			if (r.resource)
			{
				m_backend->UnregisterBindlessTexture(r.handle.GetIndex(), r.resource);
				m_backend->DestroyTexture(r.resource);
				impl.liveNativeTextures.fetch_sub(1, std::memory_order_relaxed);
			}
			impl.textureRegistry.ReclaimSlot(r.handle);
			impl.retiredTexturesPendingFence.fetch_sub(1, std::memory_order_relaxed);
			return true;
		});
	}

	void Renderer::AdvanceDeferredDestroySubmits(bool wasSubmitted)
	{
		if (m_deferredDestroys.empty())
			return;

		(void)wasSubmitted;
		Zero::AdvanceDeferredDestroySubmits(m_deferredDestroys, m_backend->GetLastSubmittedEpoch());
	}

	void Renderer::ReclaimDeferredDestroys(bool forceDrainAll)
	{
		if (m_deferredDestroys.empty())
			return;

		auto& impl = RenderInterfaceImpl::Get();
		const uint64_t completedEpoch = m_backend->GetCompletedGpuEpoch();

		CompactUnorderedIf(m_deferredDestroys, [&](DeferredDestroyEntry& item) -> bool
		{
			uint32_t activeHostAccess = 0u;
			if (item.type == static_cast<uint32_t>(ResourceDestroyRequest::Type::Buffer))
			{
				BufferHandle handle{ item.handleValue };
				const uint32_t idx = handle.GetIndex();
				if (idx > 0 && idx < impl.bufferMeta.size())
					activeHostAccess = impl.bufferMeta[idx].activeHostAccess.load(std::memory_order_acquire);
			}

			if (!CanReclaimDeferredDestroy(item, completedEpoch, activeHostAccess, forceDrainAll))
				return false;

			if (item.type == static_cast<uint32_t>(ResourceDestroyRequest::Type::Buffer))
			{
				BufferHandle handle{ item.handleValue };
				Buffer* buffer = impl.bufferRegistry.GetBackendResource(handle);
				if (buffer) m_backend->DestroyBuffer(buffer);
				const uint32_t idx = handle.GetIndex();
				if (idx > 0 && idx < impl.bufferMeta.size())
				{
					impl.bufferMeta[idx].hostAccess.store(0u, std::memory_order_release);
					impl.bufferMeta[idx].mappedPtr.store(nullptr, std::memory_order_release);
					impl.bufferMeta[idx].byteSize.store(0u, std::memory_order_release);
				}
				impl.bufferRegistry.ReclaimSlot(handle);
			}
			else if (item.type == static_cast<uint32_t>(ResourceDestroyRequest::Type::Texture))
			{
				TextureHandle handle{ item.handleValue };
				impl.textureRegistry.ReclaimSlot(handle);
			}
			else if (item.type == static_cast<uint32_t>(ResourceDestroyRequest::Type::Pipeline))
			{
				PipelineHandle handle{ item.handleValue };
				Pipeline* pipeline = impl.pipelineRegistry.GetBackendResource(handle);
				if (pipeline)
				{
					if (pipeline->IsCompute())
						m_backend->DestroyComputePipeline(static_cast<ComputePipeline*>(pipeline));
					else
						m_backend->DestroyGraphicsPipeline(static_cast<GraphicsPipeline*>(pipeline));
				}
				impl.pipelineRegistry.ReclaimSlot(handle);
			}

			return true;
		});
	}
}
