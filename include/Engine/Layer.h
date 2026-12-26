#pragma once
#include <string>
#include "Core.h"
#include "Event.h"

namespace Zero
{
    struct FrameData;
    class UIBuilder;

    class ZERO_API Layer
    {
    public:
        explicit Layer(std::string name = "Layer")
            : m_DebugName(std::move(name))
        {
        }

        virtual ~Layer() = default;

        virtual void OnAttach() {}
        virtual void OnDetach() {}
        virtual void OnUpdate(float dt) {}
        virtual void OnEvent(Event& event) {}
        virtual void OnImGuiRender() {}
        virtual void OnUIBuild(UIBuilder& ui) {}
        virtual void OnRender(FrameData* frame) {}

        const std::string& GetName() const noexcept
        {
            return m_DebugName;
        }

    protected:
        std::string m_DebugName;
    };
}
