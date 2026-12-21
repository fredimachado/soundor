// A desktop entry point for the development host's editor and file transport.
// No Node session, ASIO driver, microphone or saved live settings are needed.
#include "FilePlayer.h"

#include "HostWindow.h"

#include <ole2.h>
#include <windows.h>

#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace soundor::vst3host
{
    namespace
    {
        struct Apartment
        {
            bool initialized = SUCCEEDED(OleInitialize(nullptr));
            ~Apartment()
            {
                if (initialized)
                    OleUninitialize();
            }
        };

        struct FilePlayer
        {
            EventLoop& loop;
            Settings settings { .panelOpen = true, .volume = 0.25 };
            Plugin plugin;
            LiveAudio audio;
            HostModel model;

            explicit FilePlayer(EventLoop& events, bool ui)
                : loop(events),
                  plugin(loop, ui,
                         PluginCallbacks { .emit =
                                               [this](const std::string& event, const Json&)
                                           {
                                               if (event == "editorClosed")
                                                   loop.quit();
                                           },
                                           .createWindow =
                                               [this](const std::string& title, int width, int height,
                                                      EditorWindow::Callbacks callbacks, std::string& error) {
                                                   return HostWindow::create(loop, model, title + " (Debug)", width,
                                                                             height, false, std::move(callbacks),
                                                                             error);
                                               },
                                           .standalone = true }),
                  audio(loop, plugin),
                  model { plugin, audio, settings, [](const std::string&, Json) {}, true }
            {
            }

            ~FilePlayer()
            {
                audio.stop();
                plugin.closeEditor();
            }
        };
    } // namespace

    int runFilePlayer(const std::string& bundle, bool check)
    {
        if (! check)
        {
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            wchar_t previous[2] {};
            if (GetEnvironmentVariableW(L"SOUNDOR_RENDERER", previous, 2) == 0
                && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
                _putenv_s("SOUNDOR_RENDERER", "cpu");
        }
        const Apartment apartment;
        auto loop = EventLoop::create(! check);
        FilePlayer player(*loop, ! check);
        player.plugin.load(bundle, "", "", Setup {});
        if (! player.plugin.active() || player.plugin.mainOutputChannels() < 1)
            throw std::runtime_error("The file player requires a plugin with audio output.");
        if (check)
            return 0;

        player.audio.formatChanged();
        player.audio.setInput(AudioInput::none);
        player.audio.setVolume(player.settings.volume);
        player.plugin.openEditor(std::nullopt);
        loop->run();
        return 0;
    }
} // namespace soundor::vst3host
