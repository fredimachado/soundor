#include "HostWindow.h"
#include "NativeAudio.h"
#include "Paths.h"
#include "SessionStorage.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

namespace soundor::vst3host
{
    namespace
    {
        namespace fs = std::filesystem;
        fs::path pluginPath(const char* executable)
        {
#if defined(__APPLE__)
            const auto directory = fs::canonical(executable).parent_path().parent_path() / "PlugIns";
#else
            const auto directory = fs::canonical("/proc/self/exe").parent_path() / "plugins";
#endif
            fs::path bundle;
            for (const auto& entry : fs::directory_iterator(directory))
            {
                if (entry.path().extension() != ".vst3" || ! entry.is_directory())
                    continue;
                if (! bundle.empty())
                    throw std::runtime_error("Expected only one VST3 in the standalone package");
                bundle = entry.path();
            }
            if (bundle.empty())
                throw std::runtime_error("No VST3 in the standalone package");
            return bundle;
        }

        fs::path preferences()
        {
#if ! defined(__APPLE__)
            if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && fs::path(config).is_absolute())
                return fs::path(config) / "soundor" / "standalone";
#endif
            const char* home = std::getenv("HOME");
            if (! home || ! *home)
                return {};
#if defined(__APPLE__)
            return fs::path(home) / "Library" / "Application Support" / "Soundor" / "standalone";
#else
            return fs::path(home) / ".config" / "soundor" / "standalone";
#endif
        }

        int run(const std::string& bundle, bool check, bool editorTest)
        {
            auto loop = EventLoop::create(! check);
            Settings settings;
            settings.panelOpen = true;
            HostModel* model = nullptr;
            PluginCallbacks callbacks;
            callbacks.standalone = true;
            callbacks.emit = [&](const std::string& event, const Json&)
            {
                if (event == "editorClosed")
                    loop->quit();
            };
            callbacks.createWindow =
                [&](const std::string& title, int width, int height, EditorWindow::Callbacks events, std::string& error)
            { return HostWindow::create(*loop, *model, title, width, height, false, std::move(events), error); };
            Plugin plugin(*loop, ! check, std::move(callbacks));
            plugin.load(bundle, "", "", Setup {});
            if (check)
            {
                NativeAudio audio(plugin, {});
                audio.check();
                return 0;
            }

            const auto base = editorTest ? fs::path {} : preferences();
            std::optional<PluginSession> session;
            fs::path file;
            if (! base.empty())
            {
                session.emplace(base / "sessions", plugin.classId());
                const auto warning = session->restore(plugin);
                if (! warning.empty())
                    std::fprintf(stderr, "%s\n", warning.c_str());
                file = base / (plugin.classId() + ".json");
            }
            LiveAudio idle(*loop, plugin);
            NativeAudio audio(plugin, file);
            HostModel host { plugin, idle, settings, [](const std::string&, Json) {}, false, &audio };
            model = &host;
            plugin.openEditor(std::nullopt);
            if (! editorTest)
                audio.initialize();
            const auto timer = loop->addTimer(editorTest ? 800 : 100,
                                              [&]
                                              {
                                                  if (editorTest)
                                                      loop->quit();
                                                  else
                                                      audio.poll();
                                              });
            loop->run();
            loop->removeTimer(timer);
            audio.stop();
            plugin.closeEditor();
            if (session && audio.confirmed())
                session->save(plugin);
            return 0;
        }
    } // namespace
} // namespace soundor::vst3host

int main(int argc, char** argv)
try
{
    using namespace soundor::vst3host;
    const std::string_view mode = argc == 2 ? argv[1] : "";
    if (argc > 2 || (! mode.empty() && mode != "--check" && mode != "--check-editor"))
        throw std::invalid_argument("Expected --check or --check-editor");
    return run(fromPath(pluginPath(argv[0])), mode == "--check", mode == "--check-editor");
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "Soundor standalone: %s\n", error.what());
    return 1;
}
