#pragma once
#include <Engine/Core.h>
#include <cstdint>
#include <filesystem>
#include "Engine/Application.h"
#include "ResourceHandle.h"

namespace Zero
{
    enum class AssetType : uint8_t
    {
        Mesh = 0,
        Material,
        Shader,
        Audio,
        None
    };

    enum class AssetLoadingPriority : uint8_t
    {
        Background = 0,
        Normal,
        High
    };

    enum class AssetState : uint8_t
    {
        Invalid = 0,
        Loading,
        Loaded,
        Failed,
        Unloading
    };

    struct AssetMetadata
    {
        AssetType type;
        size_t size;
        std::filesystem::path sourcePath;
        std::filesystem::file_time_type lastWriteTime;
    };

    class Application;

    // Asset system interfaces
    class ZERO_API AssetSystem
    {
    public:
        static AssetSystem& Get();

        [[nodiscard]]
        AssetHandle RequestLoad(const std::filesystem::path& path, AssetType type = AssetType::None, AssetLoadingPriority priority = AssetLoadingPriority::Normal);

        [[nodiscard]]
        bool IsLoaded(AssetHandle handle) const;

        [[nodiscard]]
        AssetState GetState(AssetHandle handle) const;

        [[nodiscard]]
        AssetMetadata& GetMetadata(AssetHandle handle) const;

        void Unload(AssetHandle handle);
        
    private:
        friend class Application;
        void Init();
        void Shutdown();

        AssetSystem();
        ~AssetSystem();
        AssetSystem(const AssetSystem&) = delete;
        AssetSystem& operator=(const AssetSystem&) = delete;
        
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
