#include "pch.h"
#include "Engine/Graphics/ResourceHandle.h"
#include "Engine/Thread/Thread.h"
#include <Engine/Graphics/Assets.h>
#include "Graphics/core/ResourceRegistry.h"

namespace Zero 
{
    struct AssetSystem::Impl
    {
        // TODO: Define the internal data
        int placeholder;
        ResourceRegistry<AssetMetadata, AssetHandle, 65536> m_assetRegistry;
        Zero::Thread m_assetThread;
        std::atomic<bool> m_running;
    };

    AssetSystem::AssetSystem() : m_impl(std::make_unique<Impl>()) {}

    AssetSystem::~AssetSystem() {}

    void AssetSystem::Init() 
    {
        m_impl->m_running.store(true, std::memory_order_release);
        //m_impl->m_assetThread = Zero::Thread(&AssetSystem::AssetLoadLoop, this);
    }

    void AssetSystem::Shutdown() 
    {

    }

    AssetSystem& AssetSystem::Get() 
    {
        static AssetSystem instance; 
        return instance;
    }

    bool AssetSystem::IsLoaded(AssetHandle handle) const
    {
        return GetState(handle) == AssetState::Loaded;
    }

    AssetHandle AssetSystem::RequestLoad(const std::filesystem::path& path, AssetType type, AssetLoadingPriority priority)
    {
        // perform a lookup
        m_impl->m_assetRegistry.Allocate();
        AssetHandle handle = m_impl->m_assetRegistry.Allocate();
        return handle;
    }

    AssetState AssetSystem::GetState(AssetHandle handle) const
    {
        return AssetState{};
    }
}
