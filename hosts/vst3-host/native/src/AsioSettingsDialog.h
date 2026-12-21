// Windows-only native modal ASIO Audio Settings dialog and editor system-menu
// subclass (compiled only when SOUNDOR_VST3_HOST_ASIO=ON).
#pragma once

#include "AsioCore.h"

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <functional>

namespace soundor::vst3host
{
    inline constexpr UINT kSysMenuAudioSettingsId = 0x1000U;

    /** Opens the native modal Audio Settings dialog (one instance at a time).
        When owner is nullptr, runs in ownerless recovery mode before the first
        editor window exists and closes automatically once playback confirms. */
    void showSettings(HWND owner, AsioSessionController& controller, SettingsDialog& dialog);

    /** Refreshes the open Audio Settings dialog, if any, from controller state. */
    void refreshActiveSettingsDialog();

    /** Ends the open Audio Settings dialog immediately (used on fatal shutdown
        or editor close before unwinding). */
    void closeActiveSettingsDialog();

    /** Attaches "Audio Settings...\tAlt+Space" to the editor window's system
        menu via an ASIO-only window subclass and appends a title hint. */
    void attachAsioSettingsMenu(HWND editorHwnd, std::function<void()> onOpenSettings);

    /** Detaches the ASIO settings system-menu subclass if still attached. */
    void detachAsioSettingsMenu(HWND editorHwnd);
} // namespace soundor::vst3host
