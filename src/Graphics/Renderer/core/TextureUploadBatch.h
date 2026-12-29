#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace Zero
{
    enum class TextureUploadState : uint8_t
    {
        Undefined = 0,
        ShaderRead,
        Storage,
        TransferDst,
        Other
    };

    struct PendingTextureUpload
    {
        uint64_t textureKey = 0;
        uint64_t srcOffset = 0;
        uint32_t dstX = 0;
        uint32_t dstY = 0;
        uint32_t dstZ = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 1;
        uint32_t mipLevel = 0;
        uint32_t arrayLayer = 0;
        TextureUploadState initialState = TextureUploadState::Undefined;
        bool isStorage = false;
        uint32_t mipLevelCount = 1;
        uint32_t arrayLayerCount = 1;
    };

    struct TextureTransition
    {
        uint64_t textureKey = 0;
        TextureUploadState oldState = TextureUploadState::Undefined;
        TextureUploadState newState = TextureUploadState::TransferDst;
        uint32_t mipLevelCount = 1;
        uint32_t arrayLayerCount = 1;
    };

    struct TextureUploadBatchScratch
    {
        std::vector<TextureTransition> preTransitions;
        std::vector<TextureTransition> postTransitions;
        std::vector<uint32_t> hashTable;
        std::vector<uint32_t> usedSlots;

        void clear() noexcept
        {
            preTransitions.clear();
            postTransitions.clear();
            for (uint32_t slot : usedSlots)
                hashTable[slot] = 0;
            usedSlots.clear();
        }

        void ensureTableCapacity(size_t expectedUnique)
        {
            const size_t minCap = (expectedUnique < 16) ? 32 : (expectedUnique * 2);
            if (hashTable.size() >= minCap)
                return;

            size_t newCap = hashTable.empty() ? 64 : hashTable.size();
            while (newCap < minCap)
                newCap *= 2;

            hashTable.assign(newCap, 0);
            usedSlots.clear();
            for (uint32_t i = 0; i < static_cast<uint32_t>(postTransitions.size()); ++i)
            {
                const uint32_t mask = static_cast<uint32_t>(newCap - 1);
                uint32_t slot = hashKey(postTransitions[i].textureKey) & mask;
                while (hashTable[slot] != 0)
                    slot = (slot + 1) & mask;
                hashTable[slot] = i + 1;
                usedSlots.push_back(slot);
            }
        }

        static uint32_t hashKey(uint64_t key) noexcept
        {
            const uint64_t h = (key ^ (key >> 3)) * 0x9E3779B97F4A7C15ULL;
            return static_cast<uint32_t>(h >> 32);
        }
    };

    struct TextureUploadBatchResult
    {
        size_t uniqueTextureCount = 0;
        size_t preTransitionCount = 0;
        size_t postTransitionCount = 0;
        size_t copyCount = 0;
        size_t barrierCallCount = 0;
    };

    template<typename EmitBarrierBatchFn, typename EmitCopyFn>
    TextureUploadBatchResult RecordBatchedTextureUploads(
        std::span<const PendingTextureUpload> pendingUploads,
        TextureUploadBatchScratch& scratch,
        EmitBarrierBatchFn&& emitBarrierBatch,
        EmitCopyFn&& emitCopy)
    {
        TextureUploadBatchResult result{};
        if (pendingUploads.empty())
            return result;

        scratch.clear();
        if (scratch.hashTable.empty())
            scratch.ensureTableCapacity(pendingUploads.size());

        for (const auto& up : pendingUploads)
        {
            if (up.textureKey == 0)
                continue;

            if ((scratch.postTransitions.size() + 1) * 2 > scratch.hashTable.size())
                scratch.ensureTableCapacity(scratch.hashTable.size());

            const uint32_t mask = static_cast<uint32_t>(scratch.hashTable.size() - 1);
            uint32_t slot = TextureUploadBatchScratch::hashKey(up.textureKey) & mask;
            bool found = false;
            while (const uint32_t entry = scratch.hashTable[slot])
            {
                if (scratch.postTransitions[entry - 1].textureKey == up.textureKey)
                {
                    found = true;
                    break;
                }
                slot = (slot + 1) & mask;
            }

            if (found)
                continue;

            const uint32_t groupIndex = static_cast<uint32_t>(scratch.postTransitions.size());
            scratch.hashTable[slot] = groupIndex + 1;
            scratch.usedSlots.push_back(slot);

            if (up.initialState != TextureUploadState::Other)
            {
                TextureTransition pre{};
                pre.textureKey = up.textureKey;
                pre.oldState = up.initialState;
                pre.newState = TextureUploadState::TransferDst;
                pre.mipLevelCount = up.mipLevelCount;
                pre.arrayLayerCount = up.arrayLayerCount;
                scratch.preTransitions.push_back(pre);
            }

            TextureTransition post{};
            post.textureKey = up.textureKey;
            post.oldState = TextureUploadState::TransferDst;
            post.newState = up.isStorage ? TextureUploadState::Storage : TextureUploadState::ShaderRead;
            post.mipLevelCount = up.mipLevelCount;
            post.arrayLayerCount = up.arrayLayerCount;
            scratch.postTransitions.push_back(post);
        }

        if (!scratch.preTransitions.empty())
        {
            emitBarrierBatch(std::span<const TextureTransition>(scratch.preTransitions));
            ++result.barrierCallCount;
            result.preTransitionCount = scratch.preTransitions.size();
        }

        for (const auto& up : pendingUploads)
        {
            if (up.textureKey == 0)
                continue;

            emitCopy(up);
            ++result.copyCount;
        }

        if (!scratch.postTransitions.empty())
        {
            emitBarrierBatch(std::span<const TextureTransition>(scratch.postTransitions));
            ++result.barrierCallCount;
            result.postTransitionCount = scratch.postTransitions.size();
        }

        result.uniqueTextureCount = scratch.postTransitions.size();
        return result;
    }
}
