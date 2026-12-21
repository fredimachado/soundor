#pragma once

#include "imgui.h"

#include <string>

namespace soundor::vst3host
{
    // Keep macOS choices inside the settings panel. The VST3 occupies a
    // separate NSView, and a floating ImGui menu can lose clicks there.
    class AudioPicker
    {
    public:
        explicit AudioPicker(bool inlineList) : inlineList_(inlineList) {}

        bool begin(const char* id, const char* preview)
        {
            if (! inlineList_)
                return ImGui::BeginCombo(id, preview);

            const auto field = ImGui::GetID(id);
            ImGui::SetNextItemOpen(expanded_ == field);
            if (! ImGui::CollapsingHeader((std::string(preview) + "###header" + id).c_str()))
            {
                if (expanded_ == field)
                    expanded_ = 0;
                return false;
            }
            expanded_ = field;
            return ImGui::BeginListBox(id, ImVec2(-1, ImGui::GetTextLineHeightWithSpacing() * 5.5F));
        }

        bool item(const char* label, bool selected)
        {
            const bool clicked = ImGui::Selectable(label, selected);
            if (clicked)
                expanded_ = 0;
            if (selected)
                ImGui::SetItemDefaultFocus();
            return clicked;
        }

        void end() const
        {
            if (inlineList_)
                ImGui::EndListBox();
            else
                ImGui::EndCombo();
        }

    private:
        const bool inlineList_;
        ImGuiID expanded_ = 0;
    };
} // namespace soundor::vst3host
