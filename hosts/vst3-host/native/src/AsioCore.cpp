#include "AsioCore.h"

#include "Json.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#endif

namespace soundor::vst3host
{
    namespace
    {
        constexpr int minAsioInput = 1;
        constexpr int maxAsioInput = 1024;
        constexpr int minAsioFrames = 16;
        constexpr int maxAsioFrames = 16384;
        constexpr size_t maxSettingsBytes = 16384;

        bool isValidUtf8WithoutNul(std::string_view text) noexcept
        {
            size_t i = 0;
            while (i < text.size())
            {
                const auto b0 = static_cast<unsigned char>(text[i]);
                if (b0 == 0)
                    return false;
                if (b0 < 0x80U)
                {
                    ++i;
                    continue;
                }
                size_t extra = 0;
                uint32_t cp = 0;
                uint32_t minCp = 0;
                if ((b0 & 0xE0U) == 0xC0U)
                {
                    extra = 1;
                    cp = b0 & 0x1FU;
                    minCp = 0x80U;
                }
                else if ((b0 & 0xF0U) == 0xE0U)
                {
                    extra = 2;
                    cp = b0 & 0x0FU;
                    minCp = 0x800U;
                }
                else if ((b0 & 0xF8U) == 0xF0U)
                {
                    extra = 3;
                    cp = b0 & 0x07U;
                    minCp = 0x10000U;
                }
                else
                {
                    return false;
                }
                if (i + extra >= text.size())
                    return false;
                for (size_t j = 1; j <= extra; ++j)
                {
                    const auto cont = static_cast<unsigned char>(text[i + j]);
                    if ((cont & 0xC0U) != 0x80U)
                        return false;
                    cp = (cp << 6U) | (cont & 0x3FU);
                }
                if (cp < minCp || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU))
                    return false;
                i += extra + 1;
            }
            return true;
        }

        bool extractStrictInt(const Json& value, int minValue, int maxValue, int& out) noexcept
        {
            if (! value.isNumber())
                return false;
            const double num = value.asNumber();
            if (! std::isfinite(num) || std::trunc(num) != num)
                return false;
            if (num < static_cast<double>(minValue) || num > static_cast<double>(maxValue))
                return false;
            out = static_cast<int>(num);
            return true;
        }

        void validateSettingsForSave(const AudioSettings& settings)
        {
            if (settings.driver.empty() || ! isValidUtf8WithoutNul(settings.driver))
                throw std::invalid_argument("ASIO driver name must be non-empty valid UTF-8 without NUL");
            if (settings.input < minAsioInput || settings.input > maxAsioInput)
                throw std::invalid_argument("input channel is out of range");
            if (settings.firstOutput < 1 || settings.firstOutput > maxAsioInput - 1 || (settings.firstOutput % 2) != 1)
                throw std::invalid_argument("firstOutput must be an odd positive stereo pair start");
            if (settings.frames < minAsioFrames || settings.frames > maxAsioFrames)
                throw std::invalid_argument("frames is out of range");
        }

        int parseStrictPositiveInt(std::string_view text, const char* name, int minValue, int maxValue)
        {
            if (text.empty())
                throw std::invalid_argument(std::string(name) + " must be an integer");
            for (const char ch : text)
            {
                if (ch < '0' || ch > '9')
                    throw std::invalid_argument(std::string(name) + " must be a positive integer: \""
                                                + std::string(text) + "\"");
            }
            int value = 0;
            const char* const begin = text.data();
            const char* const end = begin + text.size();
            const auto [ptr, ec] = std::from_chars(begin, end, value, 10);
            if (ec != std::errc() || ptr != end)
                throw std::invalid_argument(std::string(name) + " is out of range: \"" + std::string(text) + "\"");
            if (value < minValue || value > maxValue)
                throw std::invalid_argument(std::string(name) + " must be between " + std::to_string(minValue) + " and "
                                            + std::to_string(maxValue) + ": " + std::to_string(value));
            return value;
        }
    } // namespace

    Request parseAsio(std::span<const std::string_view> args)
    {
        if (args.empty())
            throw std::invalid_argument("missing ASIO command (--asio-list or --asio)");

        if (args[0] == "--asio-list")
        {
            if (args.size() != 1)
                throw std::invalid_argument("--asio-list does not accept extra arguments");
            return List {};
        }

        if (args[0] == "--asio")
        {
            if (args.size() != 5)
                throw std::invalid_argument("usage: --asio <bundle> <driver> <input> <frames>");
            if (args[1].empty())
                throw std::invalid_argument("bundle path must not be empty");
            if (args[2].empty())
                throw std::invalid_argument("ASIO driver name must not be empty");

            Play play;
            play.bundle = std::string(args[1]);
            play.driver = std::string(args[2]);
            play.input = parseStrictPositiveInt(args[3], "input", minAsioInput, maxAsioInput);
            play.frames = parseStrictPositiveInt(args[4], "frames", minAsioFrames, maxAsioFrames);
            return play;
        }

        if (args[0] == "--asio-settings")
        {
            if (args.size() < 2 || args[1].empty())
                throw std::invalid_argument(
                    "usage: --asio-settings <bundle> [--driver <name>] [--input <n>] [--frames <n>]");

            Restore restore;
            restore.bundle = std::string(args[1]);
            for (size_t i = 2; i < args.size(); i += 2)
            {
                const std::string_view flag = args[i];
                if (i + 1 >= args.size())
                    throw std::invalid_argument("missing value for " + std::string(flag));
                const std::string_view value = args[i + 1];

                if (flag == "--driver")
                {
                    if (restore.driver.has_value())
                        throw std::invalid_argument("duplicate flag --driver");
                    if (value.empty() || ! isValidUtf8WithoutNul(value))
                        throw std::invalid_argument("ASIO driver name must be non-empty valid UTF-8");
                    restore.driver = std::string(value);
                }
                else if (flag == "--input")
                {
                    if (restore.input.has_value())
                        throw std::invalid_argument("duplicate flag --input");
                    restore.input = parseStrictPositiveInt(value, "input", minAsioInput, maxAsioInput);
                }
                else if (flag == "--frames")
                {
                    if (restore.frames.has_value())
                        throw std::invalid_argument("duplicate flag --frames");
                    restore.frames = parseStrictPositiveInt(value, "frames", minAsioFrames, maxAsioFrames);
                }
                else
                {
                    throw std::invalid_argument("unknown --asio-settings flag: " + std::string(flag));
                }
            }
            return restore;
        }

        throw std::invalid_argument("unknown ASIO flag: " + std::string(args[0]));
    }

    std::vector<AsioDeviceDescriptor> listAsioDevices(std::span<const AsioDeviceDescriptor> devices)
    {
        std::vector<AsioDeviceDescriptor> result;
        for (const auto& device : devices)
        {
            if (device.isAsio)
                result.push_back(device);
        }
        return result;
    }

    SelectedAsioDevice selectAsioDevice(std::span<const AsioDeviceDescriptor> devices, std::string_view driverName,
                                        int oneBasedInput)
    {
        if (driverName.empty())
            throw std::invalid_argument("ASIO driver name must not be empty");
        if (oneBasedInput < minAsioInput || oneBasedInput > maxAsioInput)
            throw std::invalid_argument("input channel must be between " + std::to_string(minAsioInput) + " and "
                                        + std::to_string(maxAsioInput));

        const AsioDeviceDescriptor* match = nullptr;
        size_t matchCount = 0;
        bool foundNonAsio = false;
        for (const auto& device : devices)
        {
            if (device.name != driverName)
                continue;
            if (! device.isAsio)
            {
                foundNonAsio = true;
                continue;
            }
            match = &device;
            ++matchCount;
        }

        if (matchCount == 0)
        {
            if (foundNonAsio)
                throw std::runtime_error("device \"" + std::string(driverName)
                                         + "\" is not an ASIO driver; refusing non-ASIO backend");
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" was not found");
        }
        if (matchCount > 1)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" is ambiguous ("
                                     + std::to_string(matchCount) + " matching ASIO devices)");

        if (match->index < 0)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" has an invalid device index");
        if (match->maxInputChannels < oneBasedInput)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" has only "
                                     + std::to_string(match->maxInputChannels) + " input channel(s); requested input "
                                     + std::to_string(oneBasedInput));
        if (match->maxOutputChannels < 2)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" has only "
                                     + std::to_string(match->maxOutputChannels)
                                     + " output channel(s); stereo outputs 1-2 are required");

        SelectedAsioDevice selected;
        selected.index = match->index;
        selected.name = match->name;
        selected.inputChannelCount = std::max(oneBasedInput, std::min(match->maxInputChannels, 2));
        selected.outputChannelCount = 2;
        selected.inputChannelIndex = static_cast<size_t>(oneBasedInput - 1);
        return selected;
    }

    std::array<int, 2> outputSelectors(const AsioDeviceDescriptor& device, int firstOutput)
    {
        if (firstOutput < 1 || firstOutput == std::numeric_limits<int>::max() || (firstOutput % 2) != 1)
            throw std::invalid_argument("firstOutput must be an odd positive integer: " + std::to_string(firstOutput));
        if (! device.isAsio)
            throw std::runtime_error("device \"" + device.name + "\" is not an ASIO driver");
        if (device.maxOutputChannels < 2 || firstOutput > device.maxOutputChannels - 1)
            throw std::runtime_error("ASIO driver \"" + device.name + "\" has only "
                                     + std::to_string(device.maxOutputChannels) + " output channel(s); outputs "
                                     + std::to_string(firstOutput) + "-" + std::to_string(firstOutput + 1)
                                     + " are unavailable");
        return { firstOutput - 1, firstOutput };
    }

    Saved readSettings(const std::filesystem::path& path)
    {
        if (path.empty())
            return Invalid { .error = "settings path is empty" };

        std::error_code ec;
        const auto fileStatus = std::filesystem::status(path, ec);
        if (ec == std::errc::no_such_file_or_directory || fileStatus.type() == std::filesystem::file_type::not_found)
            return Missing {};
        if (ec)
            return Invalid { .error = "could not inspect settings file: " + ec.message() };
        if (fileStatus.type() != std::filesystem::file_type::regular)
            return Invalid { .error = "settings path is not a regular file" };

        std::ifstream input(path, std::ios::binary);
        if (! input)
            return Invalid { .error = "could not open settings file for reading" };

        std::string bytes(maxSettingsBytes + 1, '\0');
        input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (input.bad())
            return Invalid { .error = "failed while reading settings file" };
        const auto count = static_cast<size_t>(input.gcount());
        if (count > maxSettingsBytes)
            return Invalid { .error = "settings file exceeds 16 KiB limit" };
        bytes.resize(count);

        if (! isValidUtf8WithoutNul(bytes))
            return Invalid { .error = "settings file is not valid UTF-8" };

        Json parsed;
        try
        {
            parsed = Json::parse(bytes);
        }
        catch (const std::exception& error)
        {
            return Invalid { .error = std::string("malformed settings JSON: ") + error.what() };
        }

        if (! parsed.isObject())
            return Invalid { .error = "settings root must be a JSON object" };

        const auto& obj = parsed.asObject();
        if (obj.size() != 5)
            return Invalid {
                .error = "settings object must contain exactly version, driver, input, firstOutput, and frames"
            };

        const Json* versionVal = parsed.find("version");
        const Json* driverVal = parsed.find("driver");
        const Json* inputVal = parsed.find("input");
        const Json* firstOutputVal = parsed.find("firstOutput");
        const Json* framesVal = parsed.find("frames");
        if (versionVal == nullptr || driverVal == nullptr || inputVal == nullptr || firstOutputVal == nullptr
            || framesVal == nullptr)
        {
            return Invalid { .error = "settings object is missing required fields or has unexpected keys" };
        }

        int version = 0;
        if (! extractStrictInt(*versionVal, 1, 1, version))
            return Invalid { .error = "settings version must be integer 1" };

        if (! driverVal->isString() || driverVal->asString().empty() || ! isValidUtf8WithoutNul(driverVal->asString()))
            return Invalid { .error = "settings driver must be a non-empty valid UTF-8 string without NUL" };

        AudioSettings settings;
        settings.driver = driverVal->asString();
        if (! extractStrictInt(*inputVal, minAsioInput, maxAsioInput, settings.input))
            return Invalid { .error = "settings input must be an integer between 1 and 1024" };
        if (! extractStrictInt(*firstOutputVal, 1, maxAsioInput - 1, settings.firstOutput)
            || (settings.firstOutput % 2) != 1)
            return Invalid { .error = "settings firstOutput must be an odd positive integer" };
        if (! extractStrictInt(*framesVal, minAsioFrames, maxAsioFrames, settings.frames))
            return Invalid { .error = "settings frames must be an integer between 16 and 16384" };

        return settings;
    }

    void saveSettings(const std::filesystem::path& path, const AudioSettings& settings)
    {
        if (path.empty() || ! path.has_filename())
            throw std::invalid_argument("settings path must name a file");
        validateSettingsForSave(settings);

        Json json = Json::object();
        json.set("version", 1);
        json.set("driver", settings.driver);
        json.set("input", settings.input);
        json.set("firstOutput", settings.firstOutput);
        json.set("frames", settings.frames);
        const std::string payload = json.dump() + '\n';
        if (payload.size() > maxSettingsBytes)
            throw std::runtime_error("serialized settings exceed 16 KiB limit");

        const auto parent = path.parent_path();
        if (! parent.empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(parent, ec);
            if (ec)
                throw std::runtime_error("could not create settings directory: " + ec.message());
        }

        static std::atomic<uint64_t> tempCounter { 0 };
#if defined(_WIN32)
        const DWORD pid = GetCurrentProcessId();
        HANDLE handle = INVALID_HANDLE_VALUE;
        std::filesystem::path tempPath;
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t seq = tempCounter.fetch_add(1, std::memory_order_relaxed);
            tempPath =
                parent / (path.filename().wstring() + L".tmp." + std::to_wstring(pid) + L"." + std::to_wstring(seq));
            handle =
                CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle != INVALID_HANDLE_VALUE)
                break;
            if (GetLastError() != ERROR_FILE_EXISTS)
                throw std::runtime_error("could not create temporary settings file (Win32 error "
                                         + std::to_string(GetLastError()) + ')');
        }
        if (handle == INVALID_HANDLE_VALUE)
            throw std::runtime_error("could not allocate a unique temporary settings file");

        struct TempFileGuard
        {
            HANDLE fileHandle = INVALID_HANDLE_VALUE;
            std::filesystem::path filePath;
            bool committed = false;

            void close() noexcept
            {
                if (fileHandle != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(fileHandle);
                    fileHandle = INVALID_HANDLE_VALUE;
                }
            }

            ~TempFileGuard() noexcept
            {
                close();
                if (! committed && ! filePath.empty())
                    DeleteFileW(filePath.c_str());
            }
        } guard { .fileHandle = handle, .filePath = tempPath, .committed = false };

        size_t totalWritten = 0;
        while (totalWritten < payload.size())
        {
            DWORD chunkWritten = 0;
            const auto remaining = static_cast<DWORD>(payload.size() - totalWritten);
            if (WriteFile(guard.fileHandle, payload.data() + totalWritten, remaining, &chunkWritten, nullptr) == 0
                || chunkWritten == 0)
            {
                throw std::runtime_error("failed writing temporary settings file (Win32 error "
                                         + std::to_string(GetLastError()) + ')');
            }
            totalWritten += chunkWritten;
        }
        if (FlushFileBuffers(guard.fileHandle) == 0)
            throw std::runtime_error("failed flushing temporary settings file (Win32 error "
                                     + std::to_string(GetLastError()) + ')');
        guard.close();

        if (MoveFileExW(guard.filePath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0)
            throw std::runtime_error("failed replacing settings file (Win32 error " + std::to_string(GetLastError())
                                     + ')');
        guard.committed = true;
#else
        const uint64_t seq = tempCounter.fetch_add(1, std::memory_order_relaxed);
        const auto tempPath = parent / (path.filename().string() + ".tmp." + std::to_string(seq));
        {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
            if (! out)
            {
                std::error_code ignore;
                std::filesystem::remove(tempPath, ignore);
                throw std::runtime_error("failed writing temporary settings file");
            }
        }
        std::error_code ec;
        std::filesystem::rename(tempPath, path, ec);
        if (ec)
        {
            std::error_code ignore;
            std::filesystem::remove(tempPath, ignore);
            throw std::runtime_error("failed replacing settings file: " + ec.message());
        }
#endif
    }

    AudioSettings resolve(const Restore& request, const Saved& saved)
    {
        AudioSettings result { .driver = "AXE IO ASIO", .input = 2, .firstOutput = 1, .frames = 128 };
        if (const auto* stored = std::get_if<AudioSettings>(&saved))
            result = *stored;
        if (request.driver.has_value())
            result.driver = *request.driver;
        if (request.input.has_value())
            result.input = *request.input;
        if (request.frames.has_value())
            result.frames = *request.frames;
        return result;
    }

    std::filesystem::path defaultAsioSettingsPath()
    {
#if defined(_WIN32)
        wchar_t* localAppData = nullptr;
        size_t len = 0;
        if (_wdupenv_s(&localAppData, &len, L"LOCALAPPDATA") != 0 || localAppData == nullptr
            || localAppData[0] == L'\0')
        {
            std::free(localAppData);
            return {};
        }
        const std::filesystem::path base(localAppData);
        std::free(localAppData);
        return base / L"Soundor" / L"Centish" / L"asio-v1.json";
#else
        return {};
#endif
    }

    bool extractPlanarStereo(std::span<const uint8_t> outputBytes, size_t frames, std::span<float> outLeft,
                             std::span<float> outRight) noexcept
    {
        if (outLeft.size() < frames || outRight.size() < frames)
            return false;
        const size_t channelBytes = frames * sizeof(float);
        if (frames > 0 && channelBytes / sizeof(float) != frames)
            return false;
        if (outputBytes.size() < channelBytes * 2)
            return false;
        if (frames == 0)
            return true;
        std::memcpy(outLeft.data(), outputBytes.data(), channelBytes);
        std::memcpy(outRight.data(), outputBytes.data() + channelBytes, channelBytes);
        return true;
    }

    AsioSessionController::AsioSessionController(AsioSessionHooks hooks) : hooks_(std::move(hooks)) {}

    AsioSessionResult AsioSessionController::run()
    {
        std::string error;
        auto fail = [&](const char* fallback) -> AsioSessionResult
        {
            result_.exitCode = 1;
            result_.error = error.empty() ? fallback : error;
            shutdown();
            return result_;
        };

        if (hooks_.initAudioBackend)
        {
            audioBackendEntered_ = true;
            if (! hooks_.initAudioBackend(error))
                return fail("failed to initialize ASIO audio backend");
        }

        if (hooks_.openStream)
        {
            streamOpenEntered_ = true;
            if (! hooks_.openStream(error))
                return fail("failed to open ASIO stream");
        }

        if (hooks_.loadPlugin)
        {
            pluginLoadEntered_ = true;
            if (! hooks_.loadPlugin(error))
                return fail("failed to load VST3 plugin");
        }

        if (hooks_.openEditor)
        {
            editorOpenEntered_ = true;
            auto onClosed = [this, alive = alive_]
            {
                if (alive->load(std::memory_order_acquire))
                    requestClose();
            };
            if (! hooks_.openEditor(std::move(onClosed), error))
                return fail("failed to open plugin editor");
        }

        if (! exitLatched_)
        {
            if (hooks_.startStream)
            {
                streamStartEntered_ = true;
                if (! hooks_.startStream(error))
                    return fail("failed to start ASIO stream");
            }

            if (hooks_.startTimer)
            {
                timerStarted_ = true;
                hooks_.startTimer(
                    [this, alive = alive_]
                    {
                        if (alive->load(std::memory_order_acquire))
                            onWatchdogTick();
                    });
            }

            if (! exitLatched_ && hooks_.runLoop)
                hooks_.runLoop();
        }

        shutdown();
        return result_;
    }

    void AsioSessionController::requestClose()
    {
        if (exitLatched_)
            return;
        exitLatched_ = true;
        if (hooks_.quitLoop)
            hooks_.quitLoop();
    }

    void AsioSessionController::onWatchdogTick()
    {
        if (exitLatched_)
            return;
        if (hooks_.stats != nullptr && hooks_.stats->fatalError.load(std::memory_order_acquire))
        {
            result_.callbackFailed = true;
            result_.exitCode = 1;
            if (result_.error.empty())
                result_.error = "ASIO audio callback encountered a fatal error";
            requestClose();
            return;
        }
        if (hooks_.stats != nullptr && hooks_.stats->callbacks.load(std::memory_order_relaxed) == 0
            && hooks_.elapsedMsSinceStart && hooks_.elapsedMsSinceStart() >= hooks_.firstCallbackTimeoutMs)
        {
            result_.timedOutWaitingForCallback = true;
            result_.exitCode = 1;
            if (result_.error.empty())
                result_.error =
                    "no ASIO audio callback arrived within " + std::to_string(hooks_.firstCallbackTimeoutMs) + " ms";
            requestClose();
        }
    }

    void AsioSessionController::shutdown()
    {
        if (shutdownDone_)
            return;
        shutdownDone_ = true;
        alive_->store(false, std::memory_order_release);

        if (timerStarted_ && hooks_.cancelTimer)
            hooks_.cancelTimer();
        if (hooks_.invalidateQueuedWork)
            hooks_.invalidateQueuedWork();
        if (hooks_.gate != nullptr)
            hooks_.gate->beginShutdown();

        bool streamClean = true;
        if (streamStartEntered_ && hooks_.stopStream && ! hooks_.stopStream())
            streamClean = false;
        if (streamOpenEntered_ && streamClean && hooks_.closeStream && ! hooks_.closeStream())
            streamClean = false;

        if (! streamClean)
        {
            result_.preservedCallbackResources = true;
            if (result_.exitCode == 0)
                result_.exitCode = 1;
            if (result_.error.empty())
                result_.error = "failed to stop or close ASIO stream; preserving callback-owned resources";
            return;
        }

        if (streamStartEntered_ && hooks_.gate != nullptr)
            hooks_.gate->waitForCallbacksToFinish();
        if (editorOpenEntered_ && hooks_.closeEditor)
            hooks_.closeEditor();
        if (streamOpenEntered_ && hooks_.destroyCallbackState)
            hooks_.destroyCallbackState();
        if (pluginLoadEntered_ && hooks_.destroyPlugin)
            hooks_.destroyPlugin();
        if (audioBackendEntered_ && hooks_.terminateAudioBackend)
            hooks_.terminateAudioBackend();
        if (hooks_.uninitOle)
            hooks_.uninitOle();
    }
} // namespace soundor::vst3host
