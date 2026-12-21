#include "AsioCore.h"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <string>

namespace soundor::vst3host
{
    namespace
    {
        constexpr int minAsioInput = 1;
        constexpr int maxAsioInput = 1024;
        constexpr int minAsioFrames = 16;
        constexpr int maxAsioFrames = 16384;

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
