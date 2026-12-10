#pragma once
#include <vector>
#include <cstdint>
#include <Engine/Core.h>
#include <Engine/Math/Mat4.h>
#include <Engine/Math/Vec3.h>
#include <Engine/Scene/SceneTypes.h>
#include <Engine/Scene/Scene.h>
#include <Engine/Graphics/ResourceHandle.h>
#ifdef ZERO_ENABLE_IMGUI_TOOLS
#include <Engine/Graphics/ImGuiFrame.h>
#endif
#include <Engine/Graphics/RHITypes.h>
#include <Engine/UI/UIFrame.h>

namespace Zero
{

    struct SceneRange
    {
        uint32_t offset = 0;
        uint32_t count = 0;
        uint32_t cameraIndex = 0;
        RenderPath path = RenderPath::CPUDriven;
    };

    struct DirectionalLightData
    {
        Vec3  direction;
        float intensity = 1.f;
        Vec3  color;
        float _pad = 0.f;
    };

    struct PointLightData
    {
        Vec3  position;
        float radius = 10.f;
        Vec3  color;
        float intensity = 1.f;
    };

    struct FrameData
    {
        uint64_t frameIndex = 0;
        float    deltaTime = 0.f;

        Mat4     viewProj{};
        bool     wireframe = false;

        // One CameraDesc per active scene — RenderThread derives viewProj locally
        uint32_t   sceneCount = 0;
        SceneRange sceneRanges[MaxActiveScenes];
        CameraDesc cameras[MaxActiveScenes];   // CameraDesc from Scene.h

        std::vector<RHI::DrawPacket>      drawPackets; // 32-byte commands
        std::vector<RHI::GeometryBinding> geometryTable;
        std::vector<Mat4>                 transform;   // Uploaded to SSBO
        GPUDrivenBatch                    gpuDriven;   // compute culled, indirect draw
        std::vector<RHI::ComputeDispatch> preComputeDispatches;
        std::vector<RHI::ComputeDispatch> postComputeDispatches;

        std::vector<DirectionalLightData> dirLights;
        std::vector<PointLightData> pointLights;
        UIFrame ui;
#ifdef ZERO_ENABLE_IMGUI_TOOLS
        ImGuiFrame imguiFrame;
#endif

        void Reserve(uint32_t drawCount, uint32_t transformCount,
            uint32_t gpuBatchCount = 0)
        {
            drawPackets.reserve(drawCount);
            transform.reserve(transformCount);
            gpuDriven.Reserve(gpuBatchCount);
            preComputeDispatches.reserve(8);
            postComputeDispatches.reserve(4);
        }

        void Clear()
        {
            drawPackets.clear();
            geometryTable.clear();
            transform.clear();
            gpuDriven.Clear();
            preComputeDispatches.clear();
            postComputeDispatches.clear();
            dirLights.clear();
            pointLights.clear();
            sceneCount = 0;
            ui.Reset();
#ifdef ZERO_ENABLE_IMGUI_TOOLS
            imguiFrame.Reset();
#endif
        }

        FrameData() = default;
        FrameData(const FrameData&) = delete;
        FrameData& operator=(const FrameData&) = delete;
        FrameData(FrameData&&) = default;
        FrameData& operator=(FrameData&&) = default;
    };
}
