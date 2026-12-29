#pragma once

#include <Engine/File/FileSystem.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace Zero
{
    inline constexpr uint32_t kPipelineCacheMagic = 0x43505A30u;
    inline constexpr uint32_t kPipelineCacheVersion = 1u;

    inline constexpr uint32_t kPipelineCacheBackendVulkan = 1u;
    inline constexpr uint32_t kPipelineCacheBackendD3D12 = 2u;
    inline constexpr uint32_t kPipelineCacheBackendMetal = 3u;

    struct PipelineCacheKey
    {
        uint32_t backendId = 0;
        uint32_t vendorId = 0;
        uint32_t deviceId = 0;
        uint32_t driverVersion = 0;
        uint8_t pipelineCacheUuid[16]{};

        [[nodiscard]] bool operator==(const PipelineCacheKey& other) const noexcept
        {
            return backendId == other.backendId &&
                   vendorId == other.vendorId &&
                   deviceId == other.deviceId &&
                   driverVersion == other.driverVersion &&
                   std::memcmp(pipelineCacheUuid, other.pipelineCacheUuid, sizeof(pipelineCacheUuid)) == 0;
        }
    };

#pragma pack(push, 1)
    struct PipelineCacheHeader
    {
        uint32_t magic = kPipelineCacheMagic;
        uint32_t version = kPipelineCacheVersion;
        PipelineCacheKey key{};
        uint64_t payloadSize = 0;
        uint64_t payloadFnv1a64 = 0;
    };
#pragma pack(pop)

    static_assert(sizeof(PipelineCacheHeader) == 56, "PipelineCacheHeader must remain tightly packed");

    [[nodiscard]] inline uint64_t ComputeFnv1a64(std::span<const uint8_t> data) noexcept
    {
        uint64_t hash = 14695981039346656037ULL;
        for (uint8_t byte : data)
        {
            hash ^= static_cast<uint64_t>(byte);
            hash *= 1099511628211ULL;
        }
        return hash;
    }

    [[nodiscard]] inline std::vector<uint8_t> BuildPipelineCacheEnvelope(
        const PipelineCacheKey& key,
        std::span<const uint8_t> payload)
    {
        PipelineCacheHeader header{};
        header.magic = kPipelineCacheMagic;
        header.version = kPipelineCacheVersion;
        header.key = key;
        header.payloadSize = static_cast<uint64_t>(payload.size());
        header.payloadFnv1a64 = ComputeFnv1a64(payload);

        std::vector<uint8_t> out(sizeof(PipelineCacheHeader) + payload.size());
        std::memcpy(out.data(), &header, sizeof(PipelineCacheHeader));
        if (!payload.empty())
            std::memcpy(out.data() + sizeof(PipelineCacheHeader), payload.data(), payload.size());
        return out;
    }

    [[nodiscard]] inline std::span<const uint8_t> ValidateAndExtractPipelineCachePayload(
        std::span<const uint8_t> bytes,
        const PipelineCacheKey& expectedKey) noexcept
    {
        if (bytes.size() < sizeof(PipelineCacheHeader))
            return {};

        PipelineCacheHeader header{};
        std::memcpy(&header, bytes.data(), sizeof(PipelineCacheHeader));

        if (header.magic != kPipelineCacheMagic)
            return {};
        if (header.version != kPipelineCacheVersion)
            return {};
        if (!(header.key == expectedKey))
            return {};

        const size_t remaining = bytes.size() - sizeof(PipelineCacheHeader);
        if (header.payloadSize != static_cast<uint64_t>(remaining))
            return {};

        const std::span<const uint8_t> payload = bytes.subspan(sizeof(PipelineCacheHeader), remaining);
        if (ComputeFnv1a64(payload) != header.payloadFnv1a64)
            return {};

        return payload;
    }

    [[nodiscard]] inline std::string FormatPipelineCacheFilename(const PipelineCacheKey& key)
    {
        char buf[96]{};
        std::snprintf(
            buf,
            sizeof(buf),
            "pipeline_cache_b%u_v%04x_d%04x_drv%08x_%02x%02x%02x%02x.bin",
            key.backendId,
            key.vendorId,
            key.deviceId,
            key.driverVersion,
            key.pipelineCacheUuid[0],
            key.pipelineCacheUuid[1],
            key.pipelineCacheUuid[2],
            key.pipelineCacheUuid[3]);
        return std::string(buf);
    }

    inline bool SavePipelineCacheFileAtomic(
        const std::filesystem::path& path,
        const PipelineCacheKey& key,
        std::span<const uint8_t> payload)
    {
        if (path.empty())
            return false;

        std::error_code ec;
        const auto parent = path.parent_path();
        if (!parent.empty())
        {
            std::filesystem::create_directories(parent, ec);
            if (ec)
                return false;
        }

        const std::vector<uint8_t> envelope = BuildPipelineCacheEnvelope(key, payload);
        const std::filesystem::path tmpPath = path.string() + ".tmp";

        auto openRes = FileSystem::Open(tmpPath, FileAccess::Write);
        if (!openRes)
            return false;

        FileHandle file = *openRes;
        const std::span<const std::byte> bytes = std::as_bytes(std::span<const uint8_t>(envelope));
        const auto writeRes = FileSystem::Write(file, bytes, 0);
        const bool writeOk = writeRes.has_value() && *writeRes == bytes.size();
        const bool syncOk = writeOk && FileSystem::Sync(file).has_value();
        FileSystem::Close(file);

        if (!writeOk || !syncOk)
        {
            FileSystem::Delete(tmpPath);
            return false;
        }

        if (!FileSystem::AtomicRename(tmpPath, path))
        {
            FileSystem::Delete(tmpPath);
            return false;
        }

        if (!parent.empty())
            (void)FileSystem::SyncDirectory(parent);

        return true;
    }

    [[nodiscard]] inline std::vector<uint8_t> LoadPipelineCacheFile(
        const std::filesystem::path& path,
        const PipelineCacheKey& expectedKey)
    {
        if (path.empty())
            return {};

        if (!FileSystem::Exists(path))
            return {};

        auto readRes = FileSystem::ReadEntireFile(path);
        if (!readRes || readRes->data.size() < sizeof(PipelineCacheHeader))
            return {};

        const std::span<const uint8_t> fileBytes(
            reinterpret_cast<const uint8_t*>(readRes->data.data()),
            readRes->data.size());
        const std::span<const uint8_t> payload = ValidateAndExtractPipelineCachePayload(fileBytes, expectedKey);
        if (payload.empty())
            return {};

        return std::vector<uint8_t>(payload.begin(), payload.end());
    }
}
