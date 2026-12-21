// Optional Windows ASIO controls above the plugin's native editor.
#pragma once

#include "AsioCore.h"
#include "EditorWindow.h"

namespace soundor::vst3host
{
    std::unique_ptr<EditorWindow> createAsioEditor(EventLoop& loop, const std::string& title, int width, int height,
                                                   EditorWindow::Callbacks callbacks, std::string& error,
                                                   AsioMonitor* monitor, const AsioSessionController& controller);
} // namespace soundor::vst3host
