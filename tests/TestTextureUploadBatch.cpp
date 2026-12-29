#include "doctest.h"
#include "Graphics/Renderer/core/TextureUploadBatch.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{
    using Zero::PendingTextureUpload;
    using Zero::RecordBatchedTextureUploads;
    using Zero::TextureTransition;
    using Zero::TextureUploadBatchResult;
    using Zero::TextureUploadBatchScratch;
    using Zero::TextureUploadState;

    struct RecordedBarrierBatch
    {
        std::vector<TextureTransition> transitions;
    };

    struct UploadRecorder
    {
        std::vector<RecordedBarrierBatch> barrierBatches;
        std::vector<uint64_t> copyKeys;
        std::vector<uint32_t> copyMips;

        void recordBarrierBatch(std::span<const TextureTransition> batch)
        {
            RecordedBarrierBatch b;
            b.transitions.assign(batch.begin(), batch.end());
            barrierBatches.push_back(std::move(b));
        }

        void recordCopy(const PendingTextureUpload& up)
        {
            copyKeys.push_back(up.textureKey);
            copyMips.push_back(up.mipLevel);
        }
    };
}

TEST_CASE("TextureUploadBatch single texture with 12 mips emits 1 pre, 12 copies, 1 post")
{
    std::vector<PendingTextureUpload> uploads;
    uploads.reserve(12);
    for (uint32_t mip = 0; mip < 12; ++mip)
    {
        PendingTextureUpload up{};
        up.textureKey = 0x1001;
        up.srcOffset = mip * 1024;
        up.width = std::max(1u, 2048u >> mip);
        up.height = std::max(1u, 2048u >> mip);
        up.depth = 1;
        up.mipLevel = mip;
        up.arrayLayer = 0;
        up.initialState = TextureUploadState::Undefined;
        up.isStorage = false;
        up.mipLevelCount = 12;
        up.arrayLayerCount = 1;
        uploads.push_back(up);
    }

    TextureUploadBatchScratch scratch;
    UploadRecorder rec;
    const TextureUploadBatchResult res = RecordBatchedTextureUploads(
        uploads, scratch,
        [&](std::span<const TextureTransition> b) { rec.recordBarrierBatch(b); },
        [&](const PendingTextureUpload& up) { rec.recordCopy(up); }
    );

    CHECK(res.uniqueTextureCount == 1);
    CHECK(res.preTransitionCount == 1);
    CHECK(res.postTransitionCount == 1);
    CHECK(res.copyCount == 12);
    CHECK(res.barrierCallCount == 2);
    REQUIRE(rec.barrierBatches.size() == 2);
    REQUIRE(rec.barrierBatches[0].transitions.size() == 1);
    CHECK(rec.barrierBatches[0].transitions[0].textureKey == 0x1001);
    CHECK(rec.barrierBatches[0].transitions[0].oldState == TextureUploadState::Undefined);
    CHECK(rec.barrierBatches[0].transitions[0].newState == TextureUploadState::TransferDst);
    REQUIRE(rec.barrierBatches[1].transitions.size() == 1);
    CHECK(rec.barrierBatches[1].transitions[0].textureKey == 0x1001);
    CHECK(rec.barrierBatches[1].transitions[0].oldState == TextureUploadState::TransferDst);
    CHECK(rec.barrierBatches[1].transitions[0].newState == TextureUploadState::ShaderRead);
    CHECK(rec.copyKeys.size() == 12);
}

TEST_CASE("TextureUploadBatch 8 interleaved textures x 16 mips batches into 2 barrier calls")
{
    constexpr uint32_t kTextures = 8;
    constexpr uint32_t kMips = 16;

    std::vector<PendingTextureUpload> uploads;
    uploads.reserve(kTextures * kMips);
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        for (uint32_t tex = 0; tex < kTextures; ++tex)
        {
            PendingTextureUpload up{};
            up.textureKey = 0x2000 + tex;
            up.srcOffset = (mip * kTextures + tex) * 512;
            up.width = 64;
            up.height = 64;
            up.depth = 1;
            up.mipLevel = mip;
            up.arrayLayer = 0;
            up.initialState = (tex % 2 == 0) ? TextureUploadState::Undefined : TextureUploadState::Storage;
            up.isStorage = (tex % 2 == 1);
            up.mipLevelCount = kMips;
            up.arrayLayerCount = 1;
            uploads.push_back(up);
        }
    }

    TextureUploadBatchScratch scratch;
    UploadRecorder rec;
    const TextureUploadBatchResult res = RecordBatchedTextureUploads(
        uploads, scratch,
        [&](std::span<const TextureTransition> b) { rec.recordBarrierBatch(b); },
        [&](const PendingTextureUpload& up) { rec.recordCopy(up); }
    );

    CHECK(res.uniqueTextureCount == kTextures);
    CHECK(res.preTransitionCount == kTextures);
    CHECK(res.postTransitionCount == kTextures);
    CHECK(res.copyCount == kTextures * kMips);
    CHECK(res.barrierCallCount == 2);
    REQUIRE(rec.barrierBatches.size() == 2);
    CHECK(rec.barrierBatches[0].transitions.size() == kTextures);
    CHECK(rec.barrierBatches[1].transitions.size() == kTextures);
    CHECK(rec.copyKeys.size() == kTextures * kMips);

    for (size_t i = 0; i < rec.barrierBatches[1].transitions.size(); ++i)
    {
        const auto& t = rec.barrierBatches[1].transitions[i];
        const bool expectStorage = ((t.textureKey - 0x2000) % 2 == 1);
        CHECK(t.oldState == TextureUploadState::TransferDst);
        CHECK(t.newState == (expectStorage ? TextureUploadState::Storage : TextureUploadState::ShaderRead));
    }
}

TEST_CASE("TextureUploadBatch skips null textureKey entries")
{
    std::vector<PendingTextureUpload> uploads;
    PendingTextureUpload bad{};
    bad.textureKey = 0;
    uploads.push_back(bad);

    PendingTextureUpload good{};
    good.textureKey = 0x3001;
    good.width = 4;
    good.height = 4;
    good.depth = 1;
    good.initialState = TextureUploadState::ShaderRead;
    good.mipLevelCount = 1;
    good.arrayLayerCount = 1;
    uploads.push_back(good);

    uploads.push_back(bad);

    TextureUploadBatchScratch scratch;
    UploadRecorder rec;
    const TextureUploadBatchResult res = RecordBatchedTextureUploads(
        uploads, scratch,
        [&](std::span<const TextureTransition> b) { rec.recordBarrierBatch(b); },
        [&](const PendingTextureUpload& up) { rec.recordCopy(up); }
    );

    CHECK(res.uniqueTextureCount == 1);
    CHECK(res.preTransitionCount == 1);
    CHECK(res.postTransitionCount == 1);
    CHECK(res.copyCount == 1);
    CHECK(res.barrierCallCount == 2);
}

TEST_CASE("TextureUploadBatch burst benchmark (1024 uploads across 64 interleaved textures)")
{
    constexpr uint32_t kTextures = 64;
    constexpr uint32_t kMips = 16;
    constexpr uint32_t kTotal = kTextures * kMips;

    std::vector<PendingTextureUpload> uploads;
    uploads.reserve(kTotal);
    for (uint32_t mip = 0; mip < kMips; ++mip)
    {
        for (uint32_t tex = 0; tex < kTextures; ++tex)
        {
            PendingTextureUpload up{};
            up.textureKey = 0x4000 + tex;
            up.srcOffset = (mip * kTextures + tex) * 256;
            up.width = 32;
            up.height = 32;
            up.depth = 1;
            up.mipLevel = mip;
            up.arrayLayer = 0;
            up.initialState = (tex % 3 == 0) ? TextureUploadState::Undefined
                            : (tex % 3 == 1) ? TextureUploadState::ShaderRead
                                             : TextureUploadState::Storage;
            up.isStorage = (tex % 3 == 2);
            up.mipLevelCount = kMips;
            up.arrayLayerCount = 1;
            uploads.push_back(up);
        }
    }

    TextureUploadBatchScratch scratch;
    // Warm up scratch buffers
    (void)RecordBatchedTextureUploads(
        uploads, scratch,
        [](std::span<const TextureTransition>) {},
        [](const PendingTextureUpload&) {}
    );

    constexpr int kIterations = 200;
    TextureUploadBatchResult lastRes{};
    const auto t0 = std::chrono::steady_clock::now();
    for (int iter = 0; iter < kIterations; ++iter)
    {
        lastRes = RecordBatchedTextureUploads(
            uploads, scratch,
            [](std::span<const TextureTransition>) {},
            [](const PendingTextureUpload&) {}
        );
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double usPerIter = std::chrono::duration<double, std::micro>(t1 - t0).count() / kIterations;

    std::printf(
        "[TextureUploadBatch BURST] uploads=%u uniqueTex=%zu barrierCalls=%zu preTrans=%zu postTrans=%zu copies=%zu avg=%.2f us/iter\n",
        kTotal,
        lastRes.uniqueTextureCount,
        lastRes.barrierCallCount,
        lastRes.preTransitionCount,
        lastRes.postTransitionCount,
        lastRes.copyCount,
        usPerIter
    );

    CHECK(lastRes.uniqueTextureCount == kTextures);
    CHECK(lastRes.preTransitionCount == kTextures);
    CHECK(lastRes.postTransitionCount == kTextures);
    CHECK(lastRes.copyCount == kTotal);
    CHECK(lastRes.barrierCallCount == 2);
}
