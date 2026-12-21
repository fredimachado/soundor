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
#else
    #include <fcntl.h>
    #include <unistd.h>

    #include <cerrno>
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
            parsed = Json::parseStrictNumbers(bytes);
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
        const auto pid = static_cast<long long>(getpid());
        int fd = -1;
        std::filesystem::path tempPath;
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t seq = tempCounter.fetch_add(1, std::memory_order_relaxed);
            tempPath = parent / (path.filename().string() + ".tmp." + std::to_string(pid) + "." + std::to_string(seq));
            fd = ::open(tempPath.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0)
                break;
            if (errno != EEXIST)
                throw std::runtime_error("could not create temporary settings file");
        }
        if (fd < 0)
            throw std::runtime_error("could not allocate a unique temporary settings file");

        struct PosixTempGuard
        {
            int fileFd = -1;
            std::filesystem::path filePath;
            bool committed = false;

            void close() noexcept
            {
                if (fileFd >= 0)
                {
                    ::close(fileFd);
                    fileFd = -1;
                }
            }

            ~PosixTempGuard() noexcept
            {
                close();
                if (! committed && ! filePath.empty())
                    ::unlink(filePath.c_str());
            }
        } guard { .fileFd = fd, .filePath = tempPath, .committed = false };

        size_t totalWritten = 0;
        while (totalWritten < payload.size())
        {
            const ssize_t n = ::write(guard.fileFd, payload.data() + totalWritten, payload.size() - totalWritten);
            if (n <= 0)
            {
                if (n < 0 && errno == EINTR)
                    continue;
                throw std::runtime_error("failed writing temporary settings file");
            }
            totalWritten += static_cast<size_t>(n);
        }
        if (::fsync(guard.fileFd) != 0)
            throw std::runtime_error("failed flushing temporary settings file");
        guard.close();

        std::error_code ec;
        std::filesystem::rename(guard.filePath, path, ec);
        if (ec)
            throw std::runtime_error("failed replacing settings file: " + ec.message());
        guard.committed = true;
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

    std::optional<double> totalLatencyMs(const StreamReport& report) noexcept
    {
        if (! report.inputMs.has_value() || ! report.outputMs.has_value())
            return std::nullopt;
        if (! std::isfinite(*report.inputMs) || ! std::isfinite(*report.outputMs) || *report.inputMs < 0.0
            || *report.outputMs < 0.0)
            return std::nullopt;
        return *report.inputMs + *report.outputMs;
    }

    std::vector<int> availableOutputPairStarts(const AsioDeviceDescriptor& device)
    {
        std::vector<int> starts;
        if (! device.isAsio || device.maxOutputChannels < 2)
            return starts;
        for (int first = 1; first <= device.maxOutputChannels - 1; first += 2)
            starts.push_back(first);
        return starts;
    }

    const AsioDeviceDescriptor* findUniqueAsioDevice(std::span<const AsioDeviceDescriptor> devices,
                                                     std::string_view driverName) noexcept
    {
        if (driverName.empty())
            return nullptr;
        const AsioDeviceDescriptor* match = nullptr;
        size_t count = 0;
        for (const auto& device : devices)
        {
            if (device.isAsio && device.name == driverName)
            {
                match = &device;
                ++count;
            }
        }
        return count == 1 ? match : nullptr;
    }

    bool isDraftValid(const AudioSettings& draft, std::span<const AsioDeviceDescriptor> devices) noexcept
    {
        if (draft.frames < minAsioFrames || draft.frames > maxAsioFrames)
            return false;
        if (draft.input < minAsioInput || draft.input > maxAsioInput)
            return false;
        if (draft.firstOutput < 1 || (draft.firstOutput % 2) != 1)
            return false;
        const AsioDeviceDescriptor* dev = findUniqueAsioDevice(devices, draft.driver);
        if (dev == nullptr || dev->index < 0)
            return false;
        return dev->maxInputChannels >= draft.input && dev->maxOutputChannels >= 2
               && draft.firstOutput <= dev->maxOutputChannels - 1;
    }

    DialogActions dialogActions(const AsioSessionController& controller, const AudioSettings& draft) noexcept
    {
        DialogActions actions {};
        if (controller.busy() || std::holds_alternative<Preserved>(controller.playback())
            || std::holds_alternative<Closed>(controller.playback()))
        {
            actions.canCancel = ! controller.busy();
            return actions;
        }
        actions.canCancel = true;
        if (std::holds_alternative<Starting>(controller.playback()))
            return actions;
        actions.canApply = isDraftValid(draft, controller.devices());
        actions.canRetry = std::holds_alternative<Idle>(controller.playback());
        if (const auto* playing = std::get_if<Playing>(&controller.playback()))
            actions.canOpenPanel = (playing->current.driver == draft.driver);
        return actions;
    }

    AsioSessionController::AsioSessionController(AsioSessionHooks hooks) : hooks_(std::move(hooks)) {}

    std::optional<StreamReport> AsioSessionController::report() const noexcept
    {
        if (! active_.has_value())
            return std::nullopt;
        if (std::holds_alternative<Playing>(playback_) || std::holds_alternative<Starting>(playback_))
            return active_->report;
        return std::nullopt;
    }

    void AsioSessionController::setIdleError(std::string error)
    {
        if (std::holds_alternative<Idle>(playback_))
        {
            playback_ = Idle { .error = std::move(error) };
            notifyStateChanged();
        }
    }

    void AsioSessionController::refreshDeviceList()
    {
        if (inTransition_ || inPanel_ || exitLatched_ || shutdownDone_ || ! std::holds_alternative<Idle>(playback_))
            return;
        if (! hooks_.refreshDevices)
            return;
        std::vector<AsioDeviceDescriptor> refreshed;
        std::string error;
        if (hooks_.refreshDevices(refreshed, error))
        {
            devices_ = std::move(refreshed);
        }
        else
        {
            devices_.clear();
            if (! error.empty())
                playback_ = Idle { .error = std::move(error) };
        }
        notifyStateChanged();
    }

    void AsioSessionController::notifyStateChanged()
    {
        if (hooks_.onStateChanged)
            hooks_.onStateChanged();
    }

    void AsioSessionController::enterIdle(std::string error)
    {
        savePending_ = false;
        fromInvalidation_ = false;
        playback_ = Idle { .error = std::move(error) };
        notifyStateChanged();
    }

    void AsioSessionController::enterPreserved(std::string error)
    {
        savePending_ = false;
        fromInvalidation_ = false;
        result_.preservedCallbackResources = true;
        if (result_.exitCode == 0)
            result_.exitCode = 1;
        if (result_.error.empty())
            result_.error = error;
        playback_ = Preserved { .error = std::move(error) };
        exitLatched_ = true;
        if (hooks_.cancelTimer)
            hooks_.cancelTimer();
        if (hooks_.onFatalShutdown)
            hooks_.onFatalShutdown();
        notifyStateChanged();
    }

    bool AsioSessionController::teardownActiveAttempt(bool isAbortPath)
    {
        if (! active_.has_value())
        {
            if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
            {
                enterPreserved("ASIO backend entered preserved state");
                return false;
            }
            return true;
        }

        if (active_->stats != nullptr)
            active_->stats->muted.store(true, std::memory_order_release);
        if (active_->gate != nullptr)
            active_->gate->beginShutdown();

        if (active_->startAttempted)
        {
            if (isAbortPath)
            {
                const std::optional<bool> stopped =
                    hooks_.isStreamStopped ? hooks_.isStreamStopped() : std::optional<bool>(false);
                if (! stopped.has_value())
                {
                    enterPreserved("ASIO stream stop state unknown after failed start; preserving resources");
                    return false;
                }
                if (! *stopped)
                {
                    const bool aborted = hooks_.abortAttempt ? hooks_.abortAttempt() : false;
                    if (! aborted)
                    {
                        enterPreserved("failed to abort ASIO stream after failed start; preserving resources");
                        return false;
                    }
                }
            }
            else
            {
                const bool stopped = hooks_.stopAttempt ? hooks_.stopAttempt() : true;
                if (! stopped)
                {
                    enterPreserved("failed to stop ASIO stream cleanly; preserving callback-owned resources");
                    return false;
                }
            }
        }

        bool closePreserved = false;
        const bool closed = hooks_.closeAttempt ? hooks_.closeAttempt(closePreserved) : true;
        if (! closed || closePreserved || (hooks_.isBackendPreserved && hooks_.isBackendPreserved()))
        {
            enterPreserved("failed to close ASIO stream cleanly; preserving callback-owned resources");
            return false;
        }

        if (active_->startAttempted && active_->gate != nullptr)
        {
            if (hooks_.beforeGateDrain)
                hooks_.beforeGateDrain();
            active_->gate->waitForCallbacksToFinish();
        }

        if (hooks_.destroyAttemptState)
            hooks_.destroyAttemptState();
        active_.reset();
        return true;
    }

    void AsioSessionController::handleCandidateFailure(const std::optional<AudioSettings>& rollback, std::string error)
    {
        if (exitLatched_ || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;

        if (rollback.has_value())
        {
            const std::string primaryError = std::move(error);
            startCandidate(*rollback, std::nullopt, false, false);
            if (auto* idle = std::get_if<Idle>(&playback_))
            {
                idle->error = primaryError + " (rollback also failed: " + idle->error + ')';
                notifyStateChanged();
            }
            else if (std::holds_alternative<Starting>(playback_))
            {
                lastPanelError_ = primaryError + " (reverted to previous settings)";
                notifyStateChanged();
            }
            return;
        }

        enterIdle(std::move(error));
    }

    void AsioSessionController::startCandidate(const AudioSettings& candidate, std::optional<AudioSettings> rollback,
                                               bool saveOnConfirm, bool fromInvalidation)
    {
        if (exitLatched_ || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;

        if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
        {
            enterPreserved("ASIO backend entered preserved state");
            return;
        }

        std::string error;
        if (hooks_.refreshDevices)
        {
            std::vector<AsioDeviceDescriptor> refreshed;
            if (! hooks_.refreshDevices(refreshed, error))
            {
                devices_.clear();
                if (exitLatched_)
                    return;
                handleCandidateFailure(rollback,
                                       error.empty() ? "failed to refresh ASIO device list" : std::move(error));
                return;
            }
            devices_ = std::move(refreshed);
            if (exitLatched_)
                return;
        }

        SelectedAsioDevice selected;
        std::array<int, 2> selectors { 0, 1 };
        try
        {
            if (candidate.frames < minAsioFrames || candidate.frames > maxAsioFrames)
                throw std::invalid_argument("frames must be between 16 and 16384");
            selected = selectAsioDevice(devices_, candidate.driver, candidate.input);
            const AsioDeviceDescriptor* descriptor = findUniqueAsioDevice(devices_, candidate.driver);
            if (descriptor == nullptr)
                throw std::runtime_error("ASIO driver \"" + candidate.driver + "\" was not found");
            selectors = outputSelectors(*descriptor, candidate.firstOutput);
        }
        catch (const std::exception& ex)
        {
            handleCandidateFailure(rollback, ex.what());
            return;
        }

        const unsigned long preOpenGen = hooks_.generation ? hooks_.generation() : 0UL;
        AsioAttempt attempt;
        attempt.id = nextAttemptId_++;
        attempt.startGeneration = preOpenGen;

        bool openPreserved = false;
        if (hooks_.openAttempt && ! hooks_.openAttempt(candidate, selected, selectors, attempt, openPreserved, error))
        {
            if (openPreserved || (hooks_.isBackendPreserved && hooks_.isBackendPreserved()))
            {
                enterPreserved(error.empty() ? "ASIO stream open disposal failed; preserving resources"
                                             : std::move(error));
                return;
            }
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, error.empty() ? "failed to open ASIO stream" : std::move(error));
            return;
        }

        active_ = attempt;
        if (exitLatched_)
        {
            (void)teardownActiveAttempt(false);
            return;
        }

        bool prepareOk = true;
        if (hooks_.preparePlugin)
        {
            try
            {
                prepareOk = hooks_.preparePlugin(active_->report, candidate, *active_, error);
            }
            catch (const std::exception& ex)
            {
                prepareOk = false;
                if (error.empty())
                    error = ex.what();
            }
            catch (...)
            {
                prepareOk = false;
                if (error.empty())
                    error = "VST3 plugin preparation threw an unknown exception";
            }
        }
        if (! prepareOk)
        {
            if (! teardownActiveAttempt(false))
                return;
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, error.empty() ? "failed to configure VST3 plugin" : std::move(error));
            return;
        }
        if (exitLatched_)
        {
            (void)teardownActiveAttempt(false);
            return;
        }

        if (hooks_.generation && hooks_.generation() != active_->startGeneration)
        {
            if (! teardownActiveAttempt(false))
                return;
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, "ASIO driver configuration changed before stream start");
            return;
        }

        active_->startAttempted = true;
        if (hooks_.startAttempt && ! hooks_.startAttempt(*active_, error))
        {
            if (! teardownActiveAttempt(true))
                return;
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, error.empty() ? "failed to start ASIO stream" : std::move(error));
            return;
        }
        if (exitLatched_)
        {
            (void)teardownActiveAttempt(false);
            return;
        }

        const uint64_t now = hooks_.nowMs ? hooks_.nowMs() : 0;
        active_->startedAtMs = now;
        active_->lastProgressAtMs = now;
        active_->lastProcessedBlocks = 0;
        savePending_ = saveOnConfirm;
        fromInvalidation_ = fromInvalidation;
        playback_ = Starting { .candidate = candidate, .rollback = std::move(rollback) };
        notifyStateChanged();
    }

    void AsioSessionController::apply(const AudioSettings& candidate)
    {
        if (inTransition_ || inPanel_ || exitLatched_ || shutdownDone_ || std::holds_alternative<Starting>(playback_)
            || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;

        struct TransitionGuard
        {
            bool& flag;
            ~TransitionGuard() noexcept { flag = false; }
        } guard { .flag = inTransition_ };
        inTransition_ = true;
        fromInvalidation_ = false;
        lastPanelError_.clear();
        lastSaveError_.clear();

        if (const auto* playing = std::get_if<Playing>(&playback_))
        {
            // Validate cached selection before disrupting active audio.
            try
            {
                if (candidate.frames < minAsioFrames || candidate.frames > maxAsioFrames)
                    throw std::invalid_argument("frames must be between 16 and 16384");
                (void)selectAsioDevice(devices_, candidate.driver, candidate.input);
                const AsioDeviceDescriptor* descriptor = findUniqueAsioDevice(devices_, candidate.driver);
                if (descriptor == nullptr)
                    throw std::runtime_error("ASIO driver \"" + candidate.driver + "\" was not found");
                (void)outputSelectors(*descriptor, candidate.firstOutput);
            }
            catch (const std::exception& ex)
            {
                lastPanelError_ = ex.what();
                notifyStateChanged();
                return;
            }

            const AudioSettings previous = playing->current;
            if (! teardownActiveAttempt(false))
                return;
            startCandidate(candidate, previous, hooks_.persistConfirmed, false);
            return;
        }

        startCandidate(candidate, std::nullopt, hooks_.persistConfirmed, false);
    }

    void AsioSessionController::panel(std::string_view driver)
    {
        if (inTransition_ || inPanel_ || exitLatched_ || shutdownDone_ || std::holds_alternative<Preserved>(playback_)
            || std::holds_alternative<Closed>(playback_))
            return;

        const auto* playing = std::get_if<Playing>(&playback_);
        if (playing == nullptr || ! active_.has_value() || playing->current.driver != driver)
        {
            lastPanelError_ = "ASIO Control Panel requires the selected driver to be actively playing";
            notifyStateChanged();
            return;
        }

        const AudioSettings current = playing->current;
        inPanel_ = true;
        fromInvalidation_ = false;
        panelInvalidated_ = false;
        panelFatal_ = false;
        lastPanelError_.clear();
        notifyStateChanged();

        std::string panelError;
        const bool panelOk = hooks_.openControlPanel ? hooks_.openControlPanel(panelError) : false;

        // Keep controller guarded (busy) seamlessly from openControlPanel
        // through every post-panel vendor query and any reopen so nested ticks
        // or actions can never tear down or replace active_ mid-reconciliation.
        struct TransitionGuard
        {
            bool& flag;
            ~TransitionGuard() noexcept { flag = false; }
        } guard { .flag = inTransition_ };
        inTransition_ = true;
        inPanel_ = false;

        if (! panelOk)
            lastPanelError_ = panelError.empty() ? "ASIO Control Panel failed" : std::move(panelError);

        auto abortIfExitedOrPreserved = [&]() -> bool
        {
            if (exitLatched_ || shutdownDone_)
            {
                notifyStateChanged();
                return true;
            }
            if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
            {
                enterPreserved("ASIO backend entered preserved state during control panel");
                return true;
            }
            return false;
        };

        auto checkAtomicSignals = [&](const AsioAttempt& attempt) -> bool
        {
            if (panelInvalidated_ || panelFatal_)
                return true;
            if (hooks_.generation && hooks_.generation() != attempt.startGeneration)
                return true;
            if (attempt.stats != nullptr && attempt.stats->fatalError.load(std::memory_order_acquire))
                return true;
            return false;
        };

        if (abortIfExitedOrPreserved() || ! active_.has_value())
        {
            if (! exitLatched_ && ! shutdownDone_ && ! std::holds_alternative<Preserved>(playback_))
                notifyStateChanged();
            return;
        }

        bool needsReopen = checkAtomicSignals(*active_);
        if (! needsReopen && hooks_.isStreamActive)
        {
            const auto streamActive = hooks_.isStreamActive();
            if (abortIfExitedOrPreserved() || ! active_.has_value())
                return;
            if (! streamActive.has_value() || ! *streamActive || checkAtomicSignals(*active_))
                needsReopen = true;
        }

        if (! active_.has_value())
            return;
        double queriedRate = active_->report.rate;
        bool hasQueriedRate = false;
        if (! needsReopen && hooks_.queryLiveRate)
        {
            double liveRate = 0.0;
            const bool rateOk = hooks_.queryLiveRate(liveRate);
            if (abortIfExitedOrPreserved() || ! active_.has_value())
                return;
            if (! rateOk || ! std::isfinite(liveRate) || liveRate <= 0.0
                || std::fabs(liveRate - active_->report.rate) > 1e-3 || checkAtomicSignals(*active_))
            {
                needsReopen = true;
            }
            else
            {
                queriedRate = liveRate;
                hasQueriedRate = true;
            }
        }

        if (needsReopen)
        {
            if (active_.has_value() && active_->stats != nullptr)
                active_->stats->muted.store(true, std::memory_order_release);
            if (! teardownActiveAttempt(false))
                return;
            if (exitLatched_ || shutdownDone_)
                return;
            startCandidate(current, std::nullopt, false, true);
            return;
        }

        if (! active_.has_value())
            return;
        if (hasQueriedRate)
            active_->report.rate = queriedRate;
        if (hooks_.refreshLiveReport)
        {
            hooks_.refreshLiveReport(active_->report);
            if (abortIfExitedOrPreserved() || ! active_.has_value())
                return;
            if (checkAtomicSignals(*active_))
            {
                if (active_->stats != nullptr)
                    active_->stats->muted.store(true, std::memory_order_release);
                if (! teardownActiveAttempt(false))
                    return;
                if (exitLatched_ || shutdownDone_)
                    return;
                startCandidate(current, std::nullopt, false, true);
                return;
            }
        }
        if (! active_.has_value())
            return;
        const uint64_t now = hooks_.nowMs ? hooks_.nowMs() : 0;
        active_->lastProgressAtMs = now;
        if (active_->stats != nullptr)
            active_->lastProcessedBlocks = active_->stats->processedBlocks.load(std::memory_order_acquire);
        notifyStateChanged();
    }

    void AsioSessionController::tick()
    {
        if (inTransition_ || exitLatched_ || shutdownDone_ || ! active_.has_value()
            || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_)
            || std::holds_alternative<Idle>(playback_))
            return;

        if (inPanel_)
        {
            // During a vendor modal control panel, latch lock-free atomic
            // signals only; defer driver queries (queryLiveRate /
            // isStreamActive) until openControlPanel returns.
            if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
                panelFatal_ = true;
            if (hooks_.generation && hooks_.generation() != active_->startGeneration)
                panelInvalidated_ = true;
            if (active_->stats != nullptr && active_->stats->fatalError.load(std::memory_order_acquire))
                panelFatal_ = true;
            return;
        }

        if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
        {
            enterPreserved("ASIO backend entered preserved state");
            return;
        }

        struct TransitionGuard
        {
            bool& flag;
            ~TransitionGuard() noexcept { flag = false; }
        } guard { .flag = inTransition_ };
        inTransition_ = true;

        const std::optional<bool> streamActive =
            hooks_.isStreamActive ? hooks_.isStreamActive() : std::optional<bool>(true);
        if (exitLatched_ || shutdownDone_ || ! active_.has_value())
            return;
        const uint64_t processed =
            active_->stats != nullptr ? active_->stats->processedBlocks.load(std::memory_order_acquire) : 0;
        const uint64_t now = hooks_.nowMs ? hooks_.nowMs() : 0;
        if (exitLatched_ || shutdownDone_ || ! active_.has_value())
            return;
        if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
        {
            enterPreserved("ASIO backend entered preserved state");
            return;
        }
        const bool invalidated = hooks_.generation && hooks_.generation() != active_->startGeneration;
        const bool fatal = active_->stats != nullptr && active_->stats->fatalError.load(std::memory_order_acquire);
        const bool inactiveOrError = ! streamActive.has_value() || ! *streamActive;

        if (const auto* starting = std::get_if<Starting>(&playback_))
        {
            const AudioSettings candidate = starting->candidate;
            const std::optional<AudioSettings> rollback = starting->rollback;

            if (invalidated)
            {
                if (active_->stats != nullptr)
                    active_->stats->muted.store(true, std::memory_order_release);
                if (! teardownActiveAttempt(false))
                    return;
                handleCandidateFailure(rollback, "ASIO driver configuration changed while starting");
                return;
            }

            if (fatal || inactiveOrError)
            {
                if (fatal)
                    result_.callbackFailed = true;
                if (! teardownActiveAttempt(false))
                    return;
                handleCandidateFailure(rollback, fatal ? "ASIO audio callback encountered a fatal error"
                                                       : "ASIO stream became inactive before audio started");
                return;
            }

            if (processed > 0)
            {
                if (exitLatched_)
                    return;
                const bool shouldSave = savePending_;
                savePending_ = false;
                active_->lastProcessedBlocks = processed;
                active_->lastProgressAtMs = now;
                playback_ = Playing { .current = candidate };
                if (shouldSave && hooks_.save)
                {
                    std::string saveError;
                    if (! hooks_.save(candidate, saveError))
                    {
                        lastSaveError_ = saveError.empty() ? "failed to save ASIO settings" : std::move(saveError);
                        if (hooks_.onSaveError)
                            hooks_.onSaveError();
                    }
                }
                notifyStateChanged();
                return;
            }

            if (now >= active_->startedAtMs && (now - active_->startedAtMs) >= hooks_.progressTimeoutMs)
            {
                result_.timedOutWaitingForCallback = true;
                if (! teardownActiveAttempt(false))
                    return;
                handleCandidateFailure(rollback, "no processed ASIO audio block arrived within "
                                                     + std::to_string(hooks_.progressTimeoutMs) + " ms");
                return;
            }
            return;
        }

        if (const auto* playing = std::get_if<Playing>(&playback_))
        {
            const AudioSettings current = playing->current;
            if (invalidated)
            {
                if (active_->stats != nullptr)
                    active_->stats->muted.store(true, std::memory_order_release);
                const bool alreadyReopened = fromInvalidation_;
                if (! teardownActiveAttempt(false))
                    return;
                if (exitLatched_)
                    return;
                if (! alreadyReopened)
                    startCandidate(current, std::nullopt, false, true);
                else
                    enterIdle("ASIO driver repeatedly invalidated playback; click Retry to reconnect");
                return;
            }

            if (fatal || inactiveOrError)
            {
                if (fatal)
                    result_.callbackFailed = true;
                if (! teardownActiveAttempt(false))
                    return;
                enterIdle(fatal ? "ASIO audio callback encountered a fatal error"
                                : "ASIO audio device stopped unexpectedly");
                return;
            }

            if (processed > active_->lastProcessedBlocks)
            {
                active_->lastProcessedBlocks = processed;
                active_->lastProgressAtMs = now;
                return;
            }

            if (now >= active_->lastProgressAtMs && (now - active_->lastProgressAtMs) >= hooks_.progressTimeoutMs)
            {
                result_.timedOutWaitingForCallback = true;
                if (! teardownActiveAttempt(false))
                    return;
                enterIdle("ASIO audio stalled (no processed block for " + std::to_string(hooks_.progressTimeoutMs)
                          + " ms)");
            }
        }
    }

    void AsioSessionController::failAndClose(std::string error)
    {
        if (std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;
        if (result_.exitCode == 0)
            result_.exitCode = 1;
        if (result_.error.empty() && ! error.empty())
            result_.error = std::move(error);
        requestClose();
    }

    void AsioSessionController::requestClose()
    {
        if (exitLatched_ || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;
        exitLatched_ = true;
        if (hooks_.onFatalShutdown)
            hooks_.onFatalShutdown();
    }

    void AsioSessionController::shutdown()
    {
        if (shutdownDone_)
            return;
        shutdownDone_ = true;
        exitLatched_ = true;

        if (std::holds_alternative<Preserved>(playback_))
            return;

        if (hooks_.cancelTimer)
            hooks_.cancelTimer();
        if (hooks_.onFatalShutdown)
            hooks_.onFatalShutdown();

        if (! teardownActiveAttempt(false))
            return;

        if (hooks_.closeEditor)
            hooks_.closeEditor();
        if (hooks_.destroyPlugin)
            hooks_.destroyPlugin();
        if (hooks_.terminateAudioBackend)
            hooks_.terminateAudioBackend();
        if (hooks_.uninitOle)
            hooks_.uninitOle();
        playback_ = Closed {};
    }

    SessionFinish finishAsioSession(AsioSessionController& controller, int fallbackExitCode)
    {
        controller.shutdown();
        const AsioSessionResult result = controller.result();
        const bool preserve =
            std::holds_alternative<Preserved>(controller.playback()) || result.preservedCallbackResources;
        int code = result.exitCode;
        if (code == 0)
            code = preserve ? 1 : fallbackExitCode;
        return SessionFinish {
            .exitCode = code,
            .preservePlayer = preserve,
            .error = result.error,
        };
    }

    void applySettingsDialogDismiss(bool ownerlessRecovery, bool dismissedByCancel, bool dialogFailed,
                                    AsioSessionController& controller)
    {
        if (! ownerlessRecovery)
            return;
        if (dialogFailed || dismissedByCancel || ! std::holds_alternative<Playing>(controller.playback()))
            controller.requestClose();
    }
} // namespace soundor::vst3host
