# Graphics Subsystem Architecture

## Overview

The graphics subsystem is designed to separate frontend resource request declarations, thread-safe culling/orchestration, and backend device-level rendering.

```mermaid
graph TD
    subgraph Frontend [Client / Game Thread]
        CL[Game Layers / CoreLayer] -->|Mutates Scene| SM[SceneManager]
        SM -->|Populates SoA| FD[FrameData]
        FD -->|Request / Submit| R[Renderer]
    end

    subgraph Sync [Thread Synchronization]
        R -->|Push Frame| FQ[FrameQueue]
    end

    subgraph Backend [Renderer Thread]
        RT[RenderLoop] -->|Pop Frame| FQ
        RT -->|Controls Lifecycle| GD[GraphicsDevice / VulkanDevice]
        GD -->|Vulkan Commands| GPU[GPU / Presentation]
    end
```

---

## 1. Threading & Frame Lifecycle

To prevent rendering commands from blocking simulation tick rates, the engine employs a dual-threaded pipeline:

* **Game Thread:** Coordinates gameplay tick, mutates `Scene` entities, and drives visibility determinations.
* **Render Thread:** Executes device-specific API commands, handles pipeline state bindings, and submits work to the GPU.

### Frame Submission Pipeline
1. **Request Frame:** At the start of the render cycle, the Game Thread calls `Renderer::Get().RequestFrame()`, acquiring an index to one of the multi-buffered frame slots.
2. **Snapshot Scene:** The scene state is flattened into a cache-friendly structure-of-arrays representation (`RenderableSOA` inside [FrameData.h](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/core/FrameData.h)).
3. **Submit Frame:** The Game Thread enqueues the compiled frame using `Renderer::Get().SubmitFrame(frame)`.
4. **Consume and Render:** The Render Thread pops the `FrameData` from the `FrameQueue`. It coordinates with the backend implementation (`GraphicsDevice`) using a lifecycle interface:
   ```cpp
   m_backend->BeginFrame();
   m_backend->EndFrame();
   m_backend->SwapBuffers();
   ```

---

## 2. Public API Abstraction

Client-facing code interacts with graphics resources exclusively via [RenderInterface.h](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/include/Engine/Graphics/RenderInterface.h).

* **Deferred Resource Creation:** Allocation requests return a thread-safe wrapper handle ([ResourceHandle.h](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/include/Engine/Graphics/ResourceHandle.h)) immediately. The handles track resource readiness atomically:
  * `ResourceState::Pending` — Allocation enqueued.
  * `ResourceState::Ready` — Materialized on the GPU by the Render Thread; safe to reference in commands.
  * `ResourceState::Invalid` — Resource not created or scheduled for deletion.
* **Data Uploads:** Enqueued updates are buffered into `FrameData` to prevent raw GPU synchronization locks on hot paths.
* **Current Status:** **Unimplemented.** [RenderInterface.h](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/include/Engine/Graphics/RenderInterface.h) exposes declarations for buffer, mesh, texture, and pipeline creations, but no source implementations exist.

---

## 3. Render Hardware Interface (RHI) & Backend Devices

The hardware rendering layer wraps backend-specific contexts under the [GraphicsDevice](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/core/GraphicsDevice.h) base class.

* **Internal RHI Handles:** [RHITypes.h](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/core/RHITypes.h) defines 32-bit compact identifiers (`20-bit index`, `12-bit generation`) to index resource pools within the backend device.
* **Draw Packets:** Visible structures compile into 64-byte `DrawPacket` units sorted via `DrawSortKey` to minimize binding overhead.
* **Backends:**
  * **OpenGL:** [OpenGLDevice.cpp](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/backend/OpenGL/OpenGLDevice.cpp) serves as a minimal swap-buffer shell.
  * **Vulkan:** [VulkanContext.cpp](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/backend/Vulkan/VulkanContext.cpp) implements a Vulkan 1.3+ backend using `vulkan_raii.hpp`. It relies on dynamic rendering (`VK_KHR_dynamic_rendering`), bypassing legacy Vulkan RenderPass and Framebuffer constructs.

---

## 4. Shader Compilers

The codebase contains [SlangManager.cpp](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/ShaderCompiler/SlangManager.cpp) to translate Slang shader code to dxil, spirv, glsl, or metal binaries.

* **Status:** The compiler is **unintegrated**. The current Vulkan backend loads precompiled SPIR-V files directly from the disk.

---

## 5. Architectural Mismatches (Active Issues)

Currently, the Vulkan backend bypasses dynamic `FrameData` processing. In `Renderer::RenderLoop`, the engine calls the backend lifecycle hooks which executes a hardcoded draw sequence:

1. **Static Pipeline Binding:** [VulkanPipeline.cpp](file:///c:/Users/Alberto.Mendez/Desktop/engine/Zero/src/Graphics/backend/Vulkan/VulkanPipeline.cpp) configures a static pipeline reading `Shaders/shader.vert.spv` and `Shaders/shader.frag.spv`.
2. **Pipeline Layout Mismatch:** The graphics pipeline defines zero push constant ranges and zero descriptor layouts:
   ```cpp
   pipelineLayoutInfo.setLayoutCount = 0;
   pipelineLayoutInfo.pushConstantRangeCount = 0;
   ```
   However, [shader.vert](file:///c:/Users/Alberto.Mendez/Desktop/engine/DreamGame/Shaders/shader.vert) declares vertex inputs and a push constant block:
   ```glsl
   layout(location = 0) in uvec2 quadData;
   layout(push_constant) uniform Constants { mat4 viewProj; } push;
   ```
3. **Execution Failure:** `VulkanDevice::recordCommandBuffer` issues `commandBuffer.draw(3, 1, 0, 0)` with no vertex buffers bound, resulting in device execution failure (Exit Code 1) due to input and resource declaration mismatches.
