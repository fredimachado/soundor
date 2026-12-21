// Windows GUI entry point for a portable app. The VST3 and executable share
// a basename, so moving the application folder doesn't change what it loads.
#if defined(SOUNDOR_STANDALONE_DEBUG)
    #include "FilePlayer.h"
#else
    #include "AsioCore.h"
#endif
#include "Bundle.h"
#include "Paths.h"

#include <windows.h>

#include <algorithm>
#include <stdexcept>

namespace
{
    std::filesystem::path pluginPath()
    {
        std::wstring path(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0 || length >= path.size())
            throw std::runtime_error("Cannot locate this application.");
        path.resize(length);
        return std::filesystem::path(path).replace_extension(L".vst3");
    }

    void showError(const char* message)
    {
        const int n = MultiByteToWideChar(CP_UTF8, 0, message, -1, nullptr, 0);
        std::wstring text(static_cast<size_t>(std::max(n, 1)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, message, -1, text.data(), n);
        MessageBoxW(nullptr, text.c_str(), L"Standalone audio", MB_OK | MB_ICONERROR);
    }
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR lpCmdLine, int)
{
    using namespace soundor::vst3host;
    const std::wstring_view option(lpCmdLine);
    const bool check = option == L"--check";
    try
    {
#if defined(SOUNDOR_STANDALONE_DEBUG)
        if (! option.empty() && ! check)
            throw std::invalid_argument("Supported option: --check.");
#else
        if (! option.empty() && ! check && option != L"--no-toolbar")
            throw std::invalid_argument("Supported options are --check and --no-toolbar.");
#endif
        const auto path = pluginPath();
        const auto bundle = fromPath(path);
        const auto validation = checkBundle(bundle);
        if (! validation.code.empty())
            throw std::runtime_error(validation.message
                                     + "\nExtract the entire ZIP and keep the .vst3 folder beside the application.");
#if defined(SOUNDOR_STANDALONE_DEBUG)
        return runFilePlayer(bundle, check);
#else
        if (check)
            return checkStandalonePlugin(bundle);
        Restore request {};
        request.bundle = bundle;
        request.toolbar = SOUNDOR_STANDALONE_TOOLBAR != 0 && option != L"--no-toolbar";
        return runStandalone(request, SOUNDOR_STANDALONE_FRAMES);
#endif
    }
    catch (const std::exception& error)
    {
        if (! check)
            showError(error.what());
        return 1;
    }
}
