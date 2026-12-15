#include <doctest.h>

#include <Engine/Scene/Scene.h>
#include <Engine/Scene/SceneManager.h>
#include <Engine/Scene/SceneTypes.h>
#include <Engine/File/FileWatcher.h>
#include <Engine/JobSystem/JobCounter.h>
#include <Engine/Thread/Thread.h>
#include <Engine/Graphics/FrameData.h>

#include "Scene/SceneData.h"
#include "UI/UIFontSystem.h"
#include "UI/ClayBackend.h"
#include "UI/UIGeometryEncoder.h"
#include "JobSystem/JobCounterPool.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace Zero
{
    struct SceneTestAccess
    {
        static const RenderableStore& Renderables(const Scene& scene)
        {
            return scene.m_impl->renderables;
        }
        static const LightStore& Lights(const Scene& scene)
        {
            return scene.m_impl->lights;
        }
        static void Flush(Scene& scene)
        {
            Scene_FlushCommands(scene);
        }
    };

    struct FileWatcherTestAccess
    {
        static void Init(FileWatcher& fw) { fw.Init(); }
        static void Shutdown(FileWatcher& fw) { fw.Shutdown(); }
        static void Poll(FileWatcher& fw) { fw.Poll(); }
        static size_t CallbackCount(const FileWatcher& fw) { return fw.DebugCallbackCount(); }
        static size_t ActiveWatchCount(const FileWatcher& fw) { return fw.DebugActiveWatchCount(); }
        static WatchHandle EnqueueUncheckedWatch(FileWatcher& fw,
                                                 const std::filesystem::path& path,
                                                 bool isDir,
                                                 FileWatcher::FileCallback cb,
                                                 void* userData)
        {
            return fw.DebugEnqueueUncheckedWatch(path, isDir, cb, userData);
        }
    };
}

using namespace Zero;

TEST_CASE("Scene - Slot recycling bounds slotToIndex and rejects stale handles across churn")
{
    SceneManager::Get().Init();
    const SceneId sid = SceneManager::Get().CreateScene("SlotChurn", RenderPath::CPUDriven);
    Scene* scene = SceneManager::Get().GetScene(sid);
    REQUIRE(scene != nullptr);

    RenderableDesc rDesc{};
    rDesc.boundsMin = { -1.0f, -1.0f, -1.0f };
    rDesc.boundsMax = {  1.0f,  1.0f,  1.0f };
    rDesc.transform = Mat4::Identity();

    DirectionalLightDesc dDesc{};
    PointLightDesc pDesc{};

    // Pre-flush Update + Remove in the same frame
    {
        const RenderableHandle rPre = scene->AddRenderable(rDesc);
        CHECK(rPre.IsValid());
        Mat4 moved = Mat4::Identity();
        moved.m[12] = 42.0f;
        scene->UpdateTransform(rPre, moved);
        scene->UpdateBounds(rPre, { -2.0f, -2.0f, -2.0f }, { 2.0f, 2.0f, 2.0f });
        SceneTestAccess::Flush(*scene);
        CHECK(scene->GetRenderableCount() == 1);
        CHECK(SceneTestAccess::Renderables(*scene).transforms[0].m[12] == doctest::Approx(42.0f));
        CHECK(SceneTestAccess::Renderables(*scene).boundsMaxX[0] == doctest::Approx(2.0f));

        scene->RemoveRenderable(rPre);
        SceneTestAccess::Flush(*scene);
        CHECK(scene->GetRenderableCount() == 0);
    }

    // Churn 5000 cycles of 8 live renderables, 4 dir lights, 8 point lights
    constexpr uint32_t kBatchRenderables = 8;
    constexpr uint32_t kBatchDirLights = 4;
    constexpr uint32_t kBatchPointLights = 8;
    constexpr uint32_t kCycles = 500;

    std::vector<RenderableHandle> staleRenderables;
    std::vector<LightHandle> staleDirLights;
    std::vector<LightHandle> stalePointLights;

    for (uint32_t c = 0; c < kCycles; ++c)
    {
        std::vector<RenderableHandle> rHandles;
        std::vector<LightHandle> dHandles;
        std::vector<LightHandle> pHandles;
        rHandles.reserve(kBatchRenderables);
        dHandles.reserve(kBatchDirLights);
        pHandles.reserve(kBatchPointLights);

        for (uint32_t i = 0; i < kBatchRenderables; ++i)
            rHandles.push_back(scene->AddRenderable(rDesc));
        for (uint32_t i = 0; i < kBatchDirLights; ++i)
            dHandles.push_back(scene->AddDirectionalLight(dDesc));
        for (uint32_t i = 0; i < kBatchPointLights; ++i)
            pHandles.push_back(scene->AddPointLight(pDesc));

        SceneTestAccess::Flush(*scene);
        CHECK(scene->GetRenderableCount() == kBatchRenderables);
        CHECK(SceneTestAccess::Lights(*scene).dirLights.size() == kBatchDirLights);
        CHECK(SceneTestAccess::Lights(*scene).pointLights.size() == kBatchPointLights);

        // Update across reused slots
        Mat4 tx = Mat4::Identity();
        tx.m[13] = static_cast<float>(c + 1);
        scene->UpdateTransform(rHandles[0], tx);
        scene->UpdatePointLightPosition(pHandles[0], { 1.0f, static_cast<float>(c + 1), 3.0f });
        SceneTestAccess::Flush(*scene);

        if (c == 0)
        {
            staleRenderables = rHandles;
            staleDirLights = dHandles;
            stalePointLights = pHandles;
        }
        else if (c == 10)
        {
            // Stale handles from cycle 0 must not corrupt live cycle 10 objects
            Mat4 badTx = Mat4::Identity();
            badTx.m[13] = -999.0f;
            scene->UpdateTransform(staleRenderables[0], badTx);
            scene->RemoveRenderable(staleRenderables[0]);
            scene->UpdatePointLightPosition(stalePointLights[0], { -999.0f, -999.0f, -999.0f });
            scene->RemoveLight(staleDirLights[0]);
            scene->RemoveLight(stalePointLights[0]);
            SceneTestAccess::Flush(*scene);

            CHECK(scene->GetRenderableCount() == kBatchRenderables);
            CHECK(SceneTestAccess::Lights(*scene).dirLights.size() == kBatchDirLights);
            CHECK(SceneTestAccess::Lights(*scene).pointLights.size() == kBatchPointLights);
        }

        for (auto h : rHandles) scene->RemoveRenderable(h);
        for (auto h : dHandles) scene->RemoveLight(h);
        for (auto h : pHandles) scene->RemoveLight(h);
        SceneTestAccess::Flush(*scene);

        CHECK(scene->GetRenderableCount() == 0);
        CHECK(SceneTestAccess::Lights(*scene).dirLights.empty());
        CHECK(SceneTestAccess::Lights(*scene).pointLights.empty());
    }

    const auto& rStore = SceneTestAccess::Renderables(*scene);
    const auto& lStore = SceneTestAccess::Lights(*scene);

    // Slot tables stay bounded by peak concurrent objects (plus small margin for any concurrent slot), not kCycles * batch
    CHECK(rStore.slotToIndex.size() <= kBatchRenderables + 2);
    CHECK(rStore.slots.HighWaterMark() <= kBatchRenderables + 1);
    CHECK(lStore.dirSlotToIndex.size() <= kBatchDirLights + 2);
    CHECK(lStore.dirSlots.HighWaterMark() <= kBatchDirLights + 1);
    CHECK(lStore.pointSlotToIndex.size() <= kBatchPointLights + 2);
    CHECK(lStore.pointSlots.HighWaterMark() <= kBatchPointLights + 1);

    // Concurrent multi-threaded add + main-thread remove/flush check
    {
        constexpr int kThreads = 4;
        constexpr int kPerThread = 250;
        std::vector<std::thread> workers;
        std::vector<std::vector<RenderableHandle>> threadHandles(kThreads);

        for (int t = 0; t < kThreads; ++t)
        {
            workers.emplace_back([&, t]() {
                for (int i = 0; i < kPerThread; ++i)
                    threadHandles[t].push_back(scene->AddRenderable(rDesc));
            });
        }
        for (auto& w : workers)
            w.join();

        SceneTestAccess::Flush(*scene);
        CHECK(scene->GetRenderableCount() == kThreads * kPerThread);

        for (int t = 0; t < kThreads; ++t)
            for (auto h : threadHandles[t])
                scene->RemoveRenderable(h);

        SceneTestAccess::Flush(*scene);
        CHECK(scene->GetRenderableCount() == 0);
        CHECK(rStore.slotToIndex.size() <= static_cast<size_t>(kThreads * kPerThread) + 2);
    }

    SceneManager::Get().DestroyScene(sid);
    SceneManager::Get().Shutdown();
}

TEST_CASE("UIFontSystem - Logical metric cache and empty-bitmap glyphs are bounded")
{
    UIFontSystem fonts(128, 128, 128ull * 128 * 4 * 2);
    UIGlyphRun run;

    // Query > 5000 distinct (glyph, fontSize) combinations in measurement mode
    const std::string ascii = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789!@#$%^&*()";
    for (uint16_t sz = 10; sz < 90; ++sz)
    {
        fonts.BeginFrame(sz);
        UITextStyle style{};
        style.fontSize = sz;
        fonts.BuildGlyphRun(ascii, style, false, run);
    }

    const UIFontSystemStats metricStats = fonts.GetStats();
    CHECK(metricStats.logicalMetricCacheCount <= 4096);
    CHECK(metricStats.logicalMetricCacheCount > 0);

    // Query > 2500 distinct empty-bitmap glyph (space) sizes in emitQuads mode
    for (uint16_t sz = 10; sz < 2600; ++sz)
    {
        fonts.BeginFrame(sz);
        UITextStyle style{};
        style.fontSize = sz;
        fonts.BuildGlyphRun(" ", style, true, run);
    }

    const UIFontSystemStats emptyStats = fonts.GetStats();
    CHECK(emptyStats.atlasGlyphCacheCount <= 2048);
}

TEST_CASE("JobCounterPool - Alloc, free, bounded retention, and teardown")
{
    constexpr size_t kMaxRetained = 8;
    JobCounterPool pool(kMaxRetained);

    std::vector<JobCounter*> burst;
    burst.reserve(32);
    for (int i = 0; i < 32; ++i)
    {
        JobCounter& c = pool.Allocate();
        CHECK(c.pending.load() == 0);
        burst.push_back(&c);
    }
    CHECK(pool.FreeCount() == 0);

    for (JobCounter* c : burst)
        pool.Free(c);

    // Excess beyond kMaxRetained were deleted rather than pinned
    CHECK(pool.FreeCount() == kMaxRetained);

    // Reallocating reuses pooled nodes
    JobCounter* reused = &pool.Allocate();
    CHECK(pool.FreeCount() == kMaxRetained - 1);
    pool.Free(reused);
    CHECK(pool.FreeCount() == kMaxRetained);

    pool.Clear();
    CHECK(pool.FreeCount() == 0);

    // Concurrent lock-free stress across multiple threads
    {
        JobCounterPool mtPool(64);
        constexpr int kThreads = 4;
        constexpr int kIters = 1000;
        std::vector<std::thread> workers;
        for (int t = 0; t < kThreads; ++t)
        {
            workers.emplace_back([&]() {
                for (int i = 0; i < kIters; ++i)
                {
                    JobCounter& c = mtPool.Allocate();
                    c.pending.store(1, std::memory_order_relaxed);
                    c.Decrement();
                    c.Wait();
                    mtPool.Free(&c);
                }
            });
        }
        for (auto& w : workers)
            w.join();

        CHECK(mtPool.FreeCount() <= 64);
        mtPool.Clear();
        CHECK(mtPool.FreeCount() == 0);
    }
}

TEST_CASE("FileWatcher - Failed watch cleanup and safe Shutdown/Init/Poll cycle")
{
    auto& fw = FileWatcher::Get();
    auto noopCb = [](const FileEvent&, void*) {};

    // Cycle 1: Init -> Poll -> Enqueue failing watch -> Poll -> Shutdown
    FileWatcherTestAccess::Init(fw);
    FileWatcherTestAccess::Poll(fw);

    const std::filesystem::path missingPath = "Z:/zero_nonexistent_watch_dir_987654321";
    const WatchHandle badHandle = FileWatcherTestAccess::EnqueueUncheckedWatch(fw, missingPath, true, noopCb, nullptr);
    CHECK(badHandle != InvalidWatchHandle);

    // Wait briefly for libuv loop thread to process the failed Watch command
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (FileWatcherTestAccess::CallbackCount(fw) > 0 && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    CHECK(FileWatcherTestAccess::CallbackCount(fw) == 0);
    CHECK(FileWatcherTestAccess::ActiveWatchCount(fw) == 0);

    FileWatcherTestAccess::Poll(fw);
    FileWatcherTestAccess::Shutdown(fw);

    // Cycle 2: Re-Init and Poll on the same thread must not touch a dangling ConsumerToken
    FileWatcherTestAccess::Init(fw);
    FileWatcherTestAccess::Poll(fw);

    // Valid directory watch + unwatch cycle
    const std::filesystem::path tempDir = std::filesystem::temp_directory_path();
    const WatchHandle validHandle = fw.WatchDirectory(tempDir, noopCb, nullptr);
    CHECK(validHandle != InvalidWatchHandle);

    const auto watchDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (FileWatcherTestAccess::ActiveWatchCount(fw) == 0 && std::chrono::steady_clock::now() < watchDeadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(FileWatcherTestAccess::ActiveWatchCount(fw) == 1);
    CHECK(FileWatcherTestAccess::CallbackCount(fw) == 1);

    fw.UnWatch(validHandle);
    CHECK(FileWatcherTestAccess::CallbackCount(fw) == 0);

    FileWatcherTestAccess::Poll(fw);
    FileWatcherTestAccess::Shutdown(fw);
}

TEST_CASE("FrameByteArena - Multi-slab reuse and trimming on Reset")
{
    FrameByteArena arena;

    // Slab 0: 16KB
    void* p0 = arena.Allocate(12 * 1024);
    REQUIRE(p0 != nullptr);
    CHECK(arena.SlabCount() == 1);

    // Slab 1: 16KB
    void* p1 = arena.Allocate(12 * 1024);
    REQUIRE(p1 != nullptr);
    CHECK(arena.SlabCount() == 2);

    // Slab 2: oversized 32KB
    void* p2 = arena.Allocate(32 * 1024);
    REQUIRE(p2 != nullptr);
    CHECK(arena.SlabCount() == 3);

    // Slab 3 and Slab 4: 16KB each -> exceeds MaxRetainedSlabs (4)
    REQUIRE(arena.Allocate(12 * 1024) != nullptr);
    REQUIRE(arena.Allocate(12 * 1024) != nullptr);
    CHECK(arena.SlabCount() == 5);

    // Reset trims back to MaxRetainedSlabs (4)
    arena.Reset();
    CHECK(arena.SlabCount() == FrameByteArena::MaxRetainedSlabs);

    // Next frame: fill slab 0 (12KB), then request 24KB -> must skip 16KB slab 1 and reuse 32KB slab 2!
    REQUIRE(arena.Allocate(12 * 1024) != nullptr);
    REQUIRE(arena.Allocate(24 * 1024) != nullptr);
    CHECK(arena.SlabCount() == FrameByteArena::MaxRetainedSlabs);
}

TEST_CASE("UIGeometryEncoder - Reuses glyph run scratch vector across EmitText calls")
{
    UIFontSystem fonts;
    UIGeometryEncoder encoder;
    UIFrame frame;

    const char* textStr = "ZeroEngineTextScratchReuseTest0123456789";
    Clay_RenderCommand cmd{};
    cmd.commandType = CLAY_RENDER_COMMAND_TYPE_TEXT;
    cmd.boundingBox = Clay_BoundingBox{ 10.0f, 10.0f, 400.0f, 30.0f };
    cmd.renderData.text.stringContents = Clay_StringSlice{ static_cast<int32_t>(std::strlen(textStr)), textStr, textStr };
    cmd.renderData.text.textColor = Clay_Color{ 255.0f, 255.0f, 255.0f, 255.0f };
    cmd.renderData.text.fontId = 0;
    cmd.renderData.text.fontSize = 16;

    Clay_RenderCommandArray arr{};
    arr.internalArray = &cmd;
    arr.length = 1;
    arr.capacity = 1;

    encoder.Encode(arr, 800.0f, 600.0f, 800, 600, 1, 1, &fonts, frame);
    const size_t capAfterFirst = encoder.GlyphRunScratchCapacity();
    CHECK(capAfterFirst >= std::strlen(textStr));
    CHECK(!frame.vertices.empty());

    // Second encode with shorter text retains existing scratch capacity
    const char* shortStr = "Short";
    cmd.renderData.text.stringContents = Clay_StringSlice{ static_cast<int32_t>(std::strlen(shortStr)), shortStr, shortStr };
    encoder.Encode(arr, 800.0f, 600.0f, 800, 600, 1, 2, &fonts, frame);
    CHECK(encoder.GlyphRunScratchCapacity() == capAfterFirst);
}
