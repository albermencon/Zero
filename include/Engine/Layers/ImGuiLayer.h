#pragma once
#ifdef ZERO_ENABLE_IMGUI_TOOLS
#include "Engine/Layer.h"

namespace Zero
{
    struct FrameData;

    class ZERO_API ImGuiLayer : public Layer
    {
    public:
        ImGuiLayer();
        ~ImGuiLayer();

        virtual void OnAttach() override;
        virtual void OnDetach() override;
        virtual void OnEvent(Event& event) override;
        
        void Begin();
        void End(FrameData* currentFrame);

        [[nodiscard]] bool WantsCaptureMouse() const noexcept;
        [[nodiscard]] bool WantsCaptureKeyboard() const noexcept;
    };
}
#endif
