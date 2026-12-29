#include "doctest.h"
#include "Engine/File/FileSystem.h"
#include "Graphics/Renderer/core/PipelineCacheStorage.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace
{
    std::vector<uint8_t> MakePatternPayload(size_t sizeBytes)
    {
        std::vector<uint8_t> payload(sizeBytes);
        for (size_t i = 0; i < sizeBytes; ++i)
            payload[i] = static_cast<uint8_t>((i * 131u + 17u) & 0xFFu);
        return payload;
    }

    Zero::PipelineCacheKey MakeSampleKey()
    {
        Zero::PipelineCacheKey key{};
        key.backendId = Zero::kPipelineCacheBackendVulkan;
        key.vendorId = 0x10DEu;
        key.deviceId = 0x2684u;
        key.driverVersion = 0x89A40000u;
        for (size_t i = 0; i < sizeof(key.pipelineCacheUuid); ++i)
            key.pipelineCacheUuid[i] = static_cast<uint8_t>(0x10u + i);
        return key;
    }

    std::filesystem::path MakeTempCachePath(const char* name)
    {
        return std::filesystem::temp_directory_path() / "zero_pipeline_cache_tests" / name;
    }
}

TEST_CASE("PipelineCacheStorage round-trip save and load returns exact payload")
{
    const auto key = MakeSampleKey();
    const auto payload = MakePatternPayload(4096);
    const auto path = MakeTempCachePath(Zero::FormatPipelineCacheFilename(key).c_str());

    std::error_code ec;
    std::filesystem::remove_all(path.parent_path(), ec);

    REQUIRE(Zero::SavePipelineCacheFileAtomic(path, key, payload));
    CHECK(Zero::FileSystem::Exists(path));
    CHECK_FALSE(Zero::FileSystem::Exists(path.string() + ".tmp"));

    const auto loaded = Zero::LoadPipelineCacheFile(path, key);
    CHECK(loaded == payload);

    std::filesystem::remove_all(path.parent_path(), ec);
}

TEST_CASE("PipelineCacheStorage rejects mismatched key fields")
{
    const auto key = MakeSampleKey();
    const auto payload = MakePatternPayload(1024);
    const auto envelope = Zero::BuildPipelineCacheEnvelope(key, payload);
    REQUIRE(envelope.size() > payload.size());

    CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, key).size() == payload.size());

    {
        auto bad = key;
        bad.vendorId ^= 1u;
        CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, bad).empty());
    }
    {
        auto bad = key;
        bad.deviceId ^= 1u;
        CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, bad).empty());
    }
    {
        auto bad = key;
        bad.driverVersion += 1u;
        CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, bad).empty());
    }
    {
        auto bad = key;
        bad.backendId = Zero::kPipelineCacheBackendD3D12;
        CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, bad).empty());
    }
    {
        auto bad = key;
        bad.pipelineCacheUuid[7] ^= 0xFFu;
        CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, bad).empty());
    }
}

TEST_CASE("PipelineCacheStorage rejects corrupted payload and truncated envelope")
{
    const auto key = MakeSampleKey();
    const auto payload = MakePatternPayload(2048);
    auto envelope = Zero::BuildPipelineCacheEnvelope(key, payload);

    auto truncated = std::vector<uint8_t>(envelope.begin(), envelope.end() - 1);
    CHECK(Zero::ValidateAndExtractPipelineCachePayload(truncated, key).empty());

    auto headerOnly = std::vector<uint8_t>(envelope.begin(), envelope.begin() + 8);
    CHECK(Zero::ValidateAndExtractPipelineCachePayload(headerOnly, key).empty());

    envelope.back() ^= 0x01u;
    CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, key).empty());
}

TEST_CASE("PipelineCacheStorage missing file returns empty without error")
{
    const auto key = MakeSampleKey();
    const auto missingPath = MakeTempCachePath("does_not_exist_cache.bin");
    Zero::FileSystem::Delete(missingPath);

    const auto loaded = Zero::LoadPipelineCacheFile(missingPath, key);
    CHECK(loaded.empty());
}

TEST_CASE("PipelineCacheStorage benchmark 256KB validate and extract 200 iterations")
{
    using Clock = std::chrono::steady_clock;
    using Microseconds = std::chrono::duration<double, std::micro>;

    constexpr size_t kBlobBytes = 256 * 1024;
    constexpr size_t kIterations = 200;
    const auto key = MakeSampleKey();
    const auto payload = MakePatternPayload(kBlobBytes);
    const auto envelope = Zero::BuildPipelineCacheEnvelope(key, payload);
    volatile uint64_t sink = 0;

    const auto start = Clock::now();
    for (size_t i = 0; i < kIterations; ++i)
    {
        const auto extracted = Zero::ValidateAndExtractPipelineCachePayload(envelope, key);
        sink = sink + extracted.size() + extracted[0] + extracted[extracted.size() - 1];
    }
    const double totalUs = Microseconds(Clock::now() - start).count();

    std::printf(
        "[PipelineCacheBench] validate+extract 256KB x %zu: %.2f us total (%.2f us/iter)\n",
        kIterations,
        totalUs,
        totalUs / static_cast<double>(kIterations));

    CHECK(Zero::ValidateAndExtractPipelineCachePayload(envelope, key).size() == kBlobBytes);
    (void)sink;
}
