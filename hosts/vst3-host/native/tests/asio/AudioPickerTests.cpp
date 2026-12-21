// Exercise the macOS inline list without a window, renderer or audio device.
#include "AudioPicker.h"

#include <cstdio>

#if defined(__APPLE__)
bool testMacHostPointer();
#endif

int main()
{
#if defined(__APPLE__)
    if (! testMacHostPointer())
    {
        std::fprintf(stderr, "AppKit host input routing failed\n");
        return 1;
    }
#endif
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(360, 480);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    soundor::vst3host::AudioPicker picker(true);
    int selected = 0;
    ImVec2 header, second;
    bool expanded = false;
    const auto frame = [&]
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("panel", nullptr, ImGuiWindowFlags_NoDecoration);
        ImGui::BeginChild("body");
        expanded = picker.begin("##in", selected == 0 ? "Mono 1" : "Mono 2");
        if (expanded)
        {
            if (picker.item("Mono 1", selected == 0))
                selected = 0;
            if (picker.item("Mono 2", selected == 1))
                selected = 1;
            second = ImGui::GetItemRectMin();
            picker.end();
        }
        else
            header = ImGui::GetItemRectMin();
        ImGui::EndChild();
        ImGui::End();
        ImGui::Render();
    };
    const auto click = [&](ImVec2 point)
    {
        io.AddMousePosEvent(point.x + 12, point.y + 7);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();
    };
    frame();
    frame();
    click(header);
    if (expanded)
        click(second);
    const bool ok = selected == 1 && ! expanded;
    ImGui::DestroyContext();
    if (! ok)
        std::fprintf(stderr, "Could not choose the second input and close the list\n");
    return ok ? 0 : 1;
}
