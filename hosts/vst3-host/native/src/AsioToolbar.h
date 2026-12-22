// Optional Windows ASIO controls above the plugin's native editor.
#pragma once

#include "AsioCore.h"
#include "AudioRender.h"
#include "EditorWindow.h"

namespace soundor::vst3host
{
    /** Invalid or missing preferences use the original editor size. */
    int readAsioEditorSize(const std::filesystem::path& path);

    std::unique_ptr<EditorWindow> createAsioEditor(EventLoop& loop, const std::string& title, int width, int height,
                                                   EditorWindow::Callbacks callbacks, std::string& error,
                                                   AudioMonitor* monitor, const AsioSessionController& controller,
                                                   std::filesystem::path zoomPath = {});
} // namespace soundor::vst3host
