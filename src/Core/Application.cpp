#include "pch.h"
#include <Engine/Application.h>
#include <Engine/Layer.h>
#include <Engine/ApplicationEvent.h>
#include <Engine/Window.h>
#include <Engine/EventDispatcher.h>
#include <Engine/Log.h>
#include <Engine/Time.h>
#include <Engine/Scene/SceneManager.h>
#include <Engine/ConfigSystem.h>
#include <Engine/File/FileWatcher.h>
#include <Engine/UI/UIContext.h>
#include "Layers/LayerStack.h"
#ifdef ZERO_ENABLE_IMGUI_TOOLS
#include "Engine/Layers/ImGuiLayer.h"
#endif
#include "Platform/InputInternal.h"
#include "Graphics/Renderer/Renderer.h"
#include "JobSystem/BlockingThreadPool.h"
#include <Engine/Thread/ScopedLock.h>
#include <Engine/Profiler/Profiler.h>
#include <Engine/Ecs/EcsRegistry.h>
#include <Engine/Ecs/EcsCommandQueue.h>
#include <Engine/Ecs/Scheduler.h>
#include <Engine/Ecs/Systems/PhysicsSyncSystem.h>
#include <Engine/Physics/PhysicsSystemAPI.h>
#include <algorithm>
#include <cstdint>
#include <thread>
#include <chrono>

namespace Zero
{
    // ECS runtime & registration state — pimpl'd so Application.h stays free of
    // heavy ECS headers. Declared in RAII order: systemHolders destroy first
    // (detaching any CachedViews), then registry, then commandQueue.
    struct EcsState
    {
        PhysicsWorld                        physicsWorld;
        EcsCommandQueue                     commandQueue;
        EcsRegistry                         registry;
        std::vector<SystemDescriptor>       systemDescriptors;
        std::vector<std::shared_ptr<void>>  systemHolders; // keeps system instances alive
        PhaseSchedule                       schedule;
        bool                                systemDirty = false;
    };

    Application* Application::s_Instance = nullptr;

    Application& Application::Get()
    {
        return *s_Instance;
    }

    Application::Application()
    {
        ZERO_CORE_ASSERT(!s_Instance, "Application already exists!");
        s_Instance = this;

        Zero::Log::Init();

        m_ecsState = std::make_unique<EcsState>();

        m_LayerStack = std::make_unique<LayerStack>();
        
        if (!ConfigSystem::Get().Load("config.ini"))
        {
            ConfigSystem::Get().SetString("Window", "Title", "Zero");
            ConfigSystem::Get().SetUInt("Window", "Width", 1920);
            ConfigSystem::Get().SetUInt("Window", "Height", 1080);
            ConfigSystem::Get().SetBool("Window", "Fullscreen", false);
            ConfigSystem::Get().SetBool("Window", "VSync", true);
            ConfigSystem::Get().SetBool("Window", "Resizable", true);
            ConfigSystem::Get().SetBool("Window", "Visible", true);
            ConfigSystem::Get().SetUInt("Window", "Backend", static_cast<uint32_t>(BackendType::Vulkan));
            
            ConfigSystem::Get().SetUInt("Workers", "Number", 0);

            ConfigSystem::Get().Save("config.ini");
        }

        std::string Title = ConfigSystem::Get().GetString("Window", "Title", "Zero");
        uint32_t Width = ConfigSystem::Get().GetUInt("Window", "Width", 1920);
        uint32_t Height = ConfigSystem::Get().GetUInt("Window", "Height", 1080);
        bool Fullscreen = ConfigSystem::Get().GetBool("Window", "Fullscreen", false);
        bool VSync = ConfigSystem::Get().GetBool("Window", "VSync", true);
        bool Resizable = ConfigSystem::Get().GetBool("Window", "Resizable", true);
        bool Visible = ConfigSystem::Get().GetBool("Window", "Visible", true);
        RHI::API api = static_cast<RHI::API>(ConfigSystem::Get().GetUInt("Window", "Backend", static_cast<uint32_t>(BackendType::Vulkan)));
        WindowProps props(Title, api, Width, Height, Fullscreen, VSync, Resizable, Visible);

        uint32_t NumWorkers = ConfigSystem::Get().GetUInt("Workers", "Number", 0);
        if (NumWorkers > std::thread::hardware_concurrency()) // limit to avaible cores
        {
            NumWorkers = 0;
        }

        m_Window = std::make_unique<Zero::Window>(props);
        m_Window->SetEventCallback(BIND_EVENT_FN(Application::OnEvent));

        Renderer::Get().Init(api, m_Window.get());
        SceneManager::Get().Init();
        BlockingThreadPool::Get().Init(NumWorkers);
        FileWatcher::Get().Init();

        m_UIContext = std::make_unique<UIContext>();
        {
            auto [winW, winH] = m_Window->GetWindowSize();
            auto [fbW, fbH] = m_Window->GetFrameBufferSize();
            m_UIContext->SetViewport(winW, winH, fbW, fbH, m_Window->GetContentScale(), m_uiScale, m_surfaceRevision);
        }

        m_ecsState->physicsWorld.Init(PhysicsWorldConfig::Default());
        EcsIntegration<PhysicsSyncSystem>::PushSystem(*this, m_ecsState->physicsWorld);

#ifdef ZERO_ENABLE_IMGUI_TOOLS
        auto imGuiLayer = std::make_unique<ImGuiLayer>();
        m_ImGuiLayer = imGuiLayer.get();
        PushOverlay(std::move(imGuiLayer));
#endif
    }

    Application::~Application()
    {
        FileWatcher::Get().Shutdown();
        Renderer::Get().WaitIdle();

        m_LayerStack.reset();

        // Tear down PhysicsWorld BEFORE stopping BlockingThreadPool so JoltJobSystemAdapter
        // cannot have any jobs in-flight during pool teardown.
        if (m_ecsState)
            m_ecsState->physicsWorld.Shutdown();

        // Seal -> Drain -> Join -> Destroy
        BlockingThreadPool::Get().StopAcceptingJobs();
        BlockingThreadPool::Get().wait_idle();
        BlockingThreadPool::Get().Shutdown();

        m_ecsState.reset();
        Renderer::Get().Shutdown();
        m_UIContext.reset();
        SceneManager::Get().Shutdown();
    }

    UIContext& Application::GetUIContext()
    {
        ZERO_CORE_ASSERT(m_UIContext, "UIContext is null!");
        return *m_UIContext;
    }

    const UIContext& Application::GetUIContext() const
    {
        ZERO_CORE_ASSERT(m_UIContext, "UIContext is null!");
        return *m_UIContext;
    }

    void Application::PushLayer(std::unique_ptr<Layer> layer)
    {
        Layer* raw = m_LayerStack->PushLayer(std::move(layer));
        raw->OnAttach();
    }

    void Application::PushOverlay(std::unique_ptr<Layer> overlay)
    {
        Layer* raw = m_LayerStack->PushOverlay(std::move(overlay));
        raw->OnAttach();
    }

    void Application::EnqueueEcsCommand(std::function<void(EcsRegistry&)> cmd)
    {
        Zero::ScopedLock lock(m_ecsCommandMutex);
        m_ecsCommands.push_back(std::move(cmd));
    }

    void Application::FlushEcsCommands(EcsRegistry& reg)
    {
        // Swap under the lock, execute outside it — producers (any thread)
        // never block on command execution.
        {
            Zero::ScopedLock lock(m_ecsCommandMutex);
            if (m_ecsCommands.empty())
                return;
            m_pendingEcsCommands.swap(m_ecsCommands);
        }

        while (!m_pendingEcsCommands.empty())
        {
            auto cmd = std::move(m_pendingEcsCommands.front());
            m_pendingEcsCommands.pop_front();
            cmd(reg);
        }
    }

    void Application::RegisterEcsSystem(SystemDescriptor desc, std::shared_ptr<void> holder)
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        m_ecsState->systemDescriptors.push_back(std::move(desc));
        m_ecsState->systemHolders.push_back(std::move(holder));
        m_ecsState->systemDirty = true;
    }

    EcsRegistry& Application::GetEcsRegistry()
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        return m_ecsState->registry;
    }

    const EcsRegistry& Application::GetEcsRegistry() const
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        return m_ecsState->registry;
    }

    EcsCommandQueue& Application::GetEcsCommandQueue()
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        return m_ecsState->commandQueue;
    }

    const EcsCommandQueue& Application::GetEcsCommandQueue() const
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        return m_ecsState->commandQueue;
    }

    PhysicsWorld& Application::GetPhysicsWorld()
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        return m_ecsState->physicsWorld;
    }

    const PhysicsWorld& Application::GetPhysicsWorld() const
    {
        ZERO_CORE_ASSERT(m_ecsState, "Application ECS state not allocated");
        return m_ecsState->physicsWorld;
    }

    void Application::SetFixedTimestep(float dtSeconds) noexcept
    {
        if (dtSeconds > 0.0f)
            m_fixedTimestep = dtSeconds;
    }

    void Application::SetMaxFixedSubsteps(uint32_t maxSubsteps) noexcept
    {
        m_maxFixedSubsteps = std::max(1u, maxSubsteps);
    }

    void Application::Run()
    {
        ZERO_CORE_TRACE("Application started.");
        ZERO_PROFILE_THREAD("Main Thread");

        Time::Init();

        EcsRegistry&     ecsReg = m_ecsState->registry;
        EcsCommandQueue& ecsQ   = m_ecsState->commandQueue;

        // Execute anything queued during app construction / layer attach.
        FlushEcsCommands(ecsReg);
        m_ecsState->schedule    = BuildPhaseSchedule(m_ecsState->systemDescriptors);
        m_ecsState->systemDirty = false;
        ecsReg.FlushCommands(ecsQ);

        // Main loop
        uint64_t frameIndex      = 0;
        float    fixedAccumulator = 0.0f;
#ifdef ZERO_ENABLE_PROFILING
        using Clock = std::chrono::steady_clock;
        auto elapsedMs = [](Clock::time_point start, Clock::time_point end) -> float {
            return std::chrono::duration<float, std::milli>(end - start).count();
        };
        auto prevMainEnd = Clock::now();
#endif

        while (m_Running)
        {
            Input::UpdateInput();
            m_Window->PollEvents(); // Poll OS events
            if (m_UIContext)
            {
#ifdef ZERO_ENABLE_IMGUI_TOOLS
                const bool toolMouse = m_ImGuiLayer ? m_ImGuiLayer->WantsCaptureMouse() : false;
                const bool toolKey = m_ImGuiLayer ? m_ImGuiLayer->WantsCaptureKeyboard() : false;
#else
                const bool toolMouse = false;
                const bool toolKey = false;
#endif
                m_UIContext->SyncGameplayInputState(toolMouse, toolKey);
            }
            FileWatcher::Get().Poll();
            Time::Update();

            if (m_Minimized)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
#ifdef ZERO_ENABLE_PROFILING
                prevMainEnd = Clock::now();
#endif
                continue;
            }

            const float rawDt = Time::GetDeltaTime();
            const float maxFrameDt = m_fixedTimestep * static_cast<float>(m_maxFixedSubsteps);
            const float dt = std::clamp(rawDt, 0.0f, maxFrameDt);

            // Execute ECS registration commands pushed since the last frame
            // (PushComponent / PushSystem — safe from any thread).
            FlushEcsCommands(ecsReg);
            if (m_ecsState->systemDirty)
            {
                m_ecsState->schedule    = BuildPhaseSchedule(m_ecsState->systemDescriptors);
                m_ecsState->systemDirty = false;
            }

            // Game layer updates
            for (auto& layer : *m_LayerStack)
            {
                layer->OnUpdate(dt);
            }

            // Commit structural commands enqueued by layers before PrePhysics.
            ecsReg.FlushCommands(ecsQ);

            // Phase 1: PrePhysics (variable dt — gameplay, AI, kinematic intent)
            DispatchPhase(m_ecsState->schedule, SchedulePhase::PrePhysics,
                          ecsReg, ecsQ, BlockingThreadPool::Get(), dt);
            ecsReg.FlushCommands(ecsQ);

            // Phase 2: FixedStep (fixed-dt accumulator — physics pre-sync, step, write-back)
            // Clear frame-scoped contact events once per frame before substeps so
            // PostPhysics sees collisions from ALL substeps in this frame.
            m_ecsState->physicsWorld.ClearContactEvents();
            fixedAccumulator += dt;
            uint32_t substeps = 0;
            while (fixedAccumulator >= m_fixedTimestep && substeps < m_maxFixedSubsteps)
            {
                DispatchPhase(m_ecsState->schedule, SchedulePhase::FixedStep,
                              ecsReg, ecsQ, BlockingThreadPool::Get(), m_fixedTimestep);
                ecsReg.FlushCommands(ecsQ);
                fixedAccumulator -= m_fixedTimestep;
                ++m_simTick;
                ++substeps;
            }
            if (substeps == m_maxFixedSubsteps && fixedAccumulator >= m_fixedTimestep)
                fixedAccumulator = 0.0f;

            const float alpha = (m_fixedTimestep > 0.0f)
                ? std::clamp(fixedAccumulator / m_fixedTimestep, 0.0f, 1.0f)
                : 1.0f;
            m_interpolationAlpha = alpha;
            ecsReg.SetInterpolationAlpha(alpha);

            // Phase 3: PostPhysics (variable dt — camera follow, post-sim gameplay)
            DispatchPhase(m_ecsState->schedule, SchedulePhase::PostPhysics,
                          ecsReg, ecsQ, BlockingThreadPool::Get(), dt);
            ecsReg.FlushCommands(ecsQ);

            // Phase 4: RenderSync (main-thread Scene synchronization)
            DispatchPhase(m_ecsState->schedule, SchedulePhase::RenderSync,
                          ecsReg, ecsQ, BlockingThreadPool::Get(), dt);
            ecsReg.FlushCommands(ecsQ);

            // End-of-frame tombstone clear — preserves pool capacity (zero allocations).
            ecsReg.ClearTombstones();

#ifdef ZERO_ENABLE_IMGUI_TOOLS
            m_ImGuiLayer->Begin();

            for (auto& layer : *m_LayerStack)
            {
                layer->OnImGuiRender();
            }
#endif

            SceneManager::Get().FlushCommands();

            // Build frame
#ifdef ZERO_ENABLE_PROFILING
            const auto tAcquireSlotStart = Clock::now();
            Renderer::Get().RequestFrame(); // must add a timeout
            const float mainAcquireSlotMs = elapsedMs(tAcquireSlotStart, Clock::now());
#else
            Renderer::Get().RequestFrame(); // must add a timeout
#endif

            FrameData* frame = SceneManager::Get().BuildFrame(frameIndex, dt);

            if (frame && m_UIContext)
            {
                auto [winW, winH] = m_Window->GetWindowSize();
                auto [fbW, fbH] = m_Window->GetFrameBufferSize();
                m_UIContext->SetViewport(winW, winH, fbW, fbH, m_Window->GetContentScale(), m_uiScale, m_surfaceRevision);

                UIBuilder& ui = m_UIContext->BeginLayout();
                for (auto& layer : *m_LayerStack)
                {
                    layer->OnUIBuild(ui);
                }
                m_UIContext->EndLayout(frame->ui);
            }

            for (auto& layer : *m_LayerStack)
            {
                layer->OnRender(frame);
            }

#ifdef ZERO_ENABLE_IMGUI_TOOLS
            m_ImGuiLayer->End(frame);
#endif

            Renderer::Get().SubmitFrame(frame);
#ifdef ZERO_ENABLE_PROFILING
            const auto tMainEnd = Clock::now();
            Renderer::Get().ReportMainThreadTimings(elapsedMs(prevMainEnd, tMainEnd), mainAcquireSlotMs);
            prevMainEnd = tMainEnd;
#endif
            frameIndex++;
            ZERO_PROFILE_FRAME();
        }
    }

    void Application::OnEvent(Event& e)
    {
        EventDispatcher dispatcher(e);
        dispatcher.Dispatch<WindowCloseEvent>(BIND_EVENT_FN(Application::OnWindowClose));
        dispatcher.Dispatch<RenderSurfaceResize>(BIND_EVENT_FN(Application::OnRenderSurfaceResize));

#ifdef ZERO_ENABLE_IMGUI_TOOLS
        if (m_ImGuiLayer && !e.Handled)
        {
            m_ImGuiLayer->OnEvent(e);
        }
#endif

        if (m_UIContext && !e.Handled)
        {
#ifdef ZERO_ENABLE_IMGUI_TOOLS
            const bool toolMouse = m_ImGuiLayer ? m_ImGuiLayer->WantsCaptureMouse() : false;
            const bool toolKey = m_ImGuiLayer ? m_ImGuiLayer->WantsCaptureKeyboard() : false;
#else
            const bool toolMouse = false;
            const bool toolKey = false;
#endif
            m_UIContext->HandleEvent(e, toolMouse, toolKey);
        }

        ZERO_CORE_ASSERT(m_LayerStack, "LayerStack is null!");

        for (auto it = m_LayerStack->rbegin(); it != m_LayerStack->rend(); ++it)
        {
            if (e.Handled)
                break;
#ifdef ZERO_ENABLE_IMGUI_TOOLS
            if ((*it).get() == m_ImGuiLayer)
                continue;
#endif
            (*it)->OnEvent(e);
        }
    }

    bool Application::OnWindowClose(WindowCloseEvent& e)
    {
        m_Running = false;
        return true;
    }

    bool Application::OnRenderSurfaceResize(RenderSurfaceResize& e)
    {
        if (e.GetWidth() == 0 || e.GetHeight() == 0)
        {
            m_Minimized = true;
            return false;
        }

        m_Minimized = false;
        ++m_surfaceRevision;
        if (m_UIContext && m_Window)
        {
            auto [winW, winH] = m_Window->GetWindowSize();
            auto [fbW, fbH] = m_Window->GetFrameBufferSize();
            m_UIContext->SetViewport(winW, winH, fbW, fbH, m_Window->GetContentScale(), m_uiScale, m_surfaceRevision);
        }
        Renderer::Get().OnRenderSurfaceResize();
        return true; // the layers don't need to see this event
    }

}
