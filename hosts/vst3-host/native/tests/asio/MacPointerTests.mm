// Send real AppKit events without moving the desktop pointer. A complete
// down/up between frames must still use its own position, even without motion.
#include "MacHostPointer.h"

#import <Cocoa/Cocoa.h>
#include <imgui.h>

#include <cstdio>

bool testMacHostPointer()
{
    @autoreleasepool
    {
        [NSApplication sharedApplication];
        [NSApp finishLaunching];
        NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 600, 400)
                                                       styleMask:NSWindowStyleMaskTitled
                                                         backing:NSBackingStoreBuffered
                                                           defer:NO];
        [window setReleasedWhenClosed:NO];
        NSView* editor = [[NSView alloc] initWithFrame:NSMakeRect(0, 70, 380, 330)];
        [[window contentView] addSubview:editor];
        [window orderFront:nil];

        ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(600, 400);
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        int panel = 0;
        int dock = 0;
        int routed = 0;
        const auto frame = [&]
        {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(0, 0));
            ImGui::SetNextWindowSize(io.DisplaySize);
            ImGui::Begin("Host", nullptr, ImGuiWindowFlags_NoDecoration);
            ImGui::SetCursorScreenPos(ImVec2(420, 60));
            if (ImGui::Button("Apply", ImVec2(100, 40)))
                ++panel;
            ImGui::SetCursorScreenPos(ImVec2(120, 350));
            if (ImGui::Button("Mute", ImVec2(100, 40)))
                ++dock;
            ImGui::End();
            ImGui::Render();
        };
        const auto click = [&](CGFloat x, CGFloat y)
        {
            for (auto type : { NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp })
            {
                NSEvent* event = [NSEvent mouseEventWithType:type
                                                    location:NSMakePoint(x, y)
                                               modifierFlags:0
                                                   timestamp:NSProcessInfo.processInfo.systemUptime
                                                windowNumber:window.windowNumber
                                                     context:nil
                                                 eventNumber:1
                                                  clickCount:1
                                                    pressure:1.0];
                [NSApp sendEvent:event];
            }
            for (int i = 0; i < 4; ++i)
                frame();
        };
        frame();
        frame();
        {
            soundor::vst3host::MacHostPointer pointer(editor, io, [&] { ++routed; });
            click(470, 320);
            click(170, 30);
            click(150, 250); // editor, ignored
        }
        click(470, 320); // monitor removed
        const bool ok = panel == 1 && dock == 1 && routed == 4;
        if (! ok)
            std::fprintf(stderr, "AppKit clicks: panel=%d dock=%d routed=%d\n", panel, dock, routed);
        ImGui::DestroyContext();
        [window close];
        [editor release];
        [window release];
        return ok;
    }
}
