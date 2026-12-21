// Windows opt-in ASIO live-play backend using PortAudio + Steinberg ASIO SDK
// and the existing VST3 Plugin + Windows EditorWindow (no Node protocol or SDL).
#include "AsioCore.h"
#include "AsioSettingsDialog.h"
#include "EditorWindow.h"
#include "EventLoop.h"
#include "Plugin.h"
#include "SessionStorage.h"

// Order-sensitive Windows/COM and ASIO SDK headers: <windows.h>/<ole2.h>
// define `interface` before iasiodrv.h, and asiosys.h defines IEEE754_64FLOAT
// before asio.h.
// clang-format off
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <ole2.h>
#include <portaudio.h>
#include <pa_asio.h>
#include "asiosys.h"
#include "asio.h"
#include "common/iasiodrv.h"
#include "host/pc/asiolist.h"
// clang-format on

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

extern "C"
{
    unsigned long SoundorAsioGeneration();
    bool SoundorAsioPreserved();
    bool SoundorAsioLatencyValid();
    unsigned long SoundorAsioDriverFrames();
}

namespace soundor::vst3host
{
    namespace
    {
        std::string paErrorText(PaError code)
        {
            const char* text = Pa_GetErrorText(code);
            std::string message = text != nullptr ? text : ("PortAudio error " + std::to_string(code));
            if (code == paUnanticipatedHostError)
            {
                if (const PaHostErrorInfo* hostInfo = Pa_GetLastHostErrorInfo();
                    hostInfo != nullptr && hostInfo->errorText != nullptr && hostInfo->errorText[0] != '\0')
                {
                    message += " (host: ";
                    message += hostInfo->errorText;
                    message += ')';
                }
            }
            return message;
        }

        std::vector<AsioDeviceDescriptor> enumeratePortAudioDevices()
        {
            std::vector<AsioDeviceDescriptor> result;
            const PaDeviceIndex count = Pa_GetDeviceCount();
            if (count <= 0)
                return result;
            result.reserve(static_cast<size_t>(count));
            for (PaDeviceIndex i = 0; i < count; ++i)
            {
                const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
                if (info == nullptr || info->name == nullptr)
                    continue;
                const PaHostApiInfo* api = Pa_GetHostApiInfo(info->hostApi);
                AsioDeviceDescriptor desc;
                desc.index = static_cast<int>(i);
                desc.name = info->name;
                desc.isAsio = (api != nullptr && api->type == paASIO);
                desc.maxInputChannels = info->maxInputChannels;
                desc.maxOutputChannels = info->maxOutputChannels;
                result.push_back(std::move(desc));
            }
            return result;
        }

        // Queries the driver's current sample rate directly via IASIO without
        // ever calling setSampleRate(), because PortAudio's defaultSampleRate
        // probes a hardcoded list starting at 44100 Hz instead of reading
        // ASIOGetSampleRate().
        bool queryCurrentAsioSampleRate(std::string_view driverName, double& outRate, std::string& error)
        {
            AsioDriverList drivers;
            const int32_t count = drivers.asioGetNumDev();
            int32_t matchId = -1;
            int32_t matchCount = 0;
            for (int32_t i = 0; i < count; ++i)
            {
                char nameBuf[MAXDRVNAMELEN] {};
                if (drivers.asioGetDriverName(i, nameBuf, MAXDRVNAMELEN) == S_OK && driverName == nameBuf)
                {
                    matchId = i;
                    ++matchCount;
                }
            }
            if (matchCount == 0)
            {
                error = "ASIO driver \"" + std::string(driverName) + "\" was not found in the Windows ASIO registry";
                return false;
            }
            if (matchCount > 1)
            {
                error = "ASIO driver \"" + std::string(driverName)
                        + "\" has duplicate entries in the Windows ASIO registry";
                return false;
            }

            LPVOID raw = nullptr;
            if (drivers.asioOpenDriver(matchId, &raw) != S_OK || raw == nullptr)
            {
                error = "could not instantiate ASIO driver \"" + std::string(driverName)
                        + "\" (check hardware connection and close other audio hosts)";
                return false;
            }
            auto* driver = static_cast<IASIO*>(raw);
            struct DriverGuard
            {
                AsioDriverList& list;
                int32_t id;
                ~DriverGuard() { list.asioCloseDriver(id); }
            } guard { .list = drivers, .id = matchId };

            if (driver->init(GetDesktopWindow()) != ASIOTrue)
            {
                char driverError[128] {};
                driver->getErrorMessage(driverError);
                error = "ASIO driver \"" + std::string(driverName) + "\" failed to initialize";
                if (driverError[0] != '\0')
                {
                    error += ": ";
                    error += driverError;
                }
                return false;
            }

            ASIOSampleRate rate = 0.0;
            const ASIOError rc = driver->getSampleRate(&rate);
            if (rc != ASE_OK || ! std::isfinite(rate) || rate <= 0.0)
            {
                error = "ASIO driver \"" + std::string(driverName)
                        + "\" did not report a valid current sample rate (ASIOGetSampleRate returned "
                        + std::to_string(rc) + ", rate=" + std::to_string(rate) + ")";
                return false;
            }
            outRate = rate;
            return true;
        }

        void ensureCpuRendererIfUnset()
        {
            wchar_t existing[2] {};
            if (GetEnvironmentVariableW(L"SOUNDOR_RENDERER", existing, 2) == 0
                && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
                _putenv_s("SOUNDOR_RENDERER", "cpu");
        }

        std::optional<double> sanitizeLatencyMs(double seconds, bool valid) noexcept
        {
            if (! valid || ! std::isfinite(seconds) || seconds < 0.0)
                return std::nullopt;
            return seconds * 1000.0;
        }

        struct AsioCallbackState
        {
            AsioCallbackGate gate;
            AsioStats stats;
            Render renderState;
            unsigned long expectedGeneration = 0;
            size_t requestedFrames = 0;
            size_t inputChannelCount = 0;
            size_t outputChannelCount = 2;
            size_t inputChannelIndex = 0;
            Plugin* plugin = nullptr;
            ProcessJob job;
        };

        int paAsioCallback(const void* inputBuffer, void* outputBuffer, unsigned long frameCount,
                           const PaStreamCallbackTimeInfo* /*timeInfo*/, PaStreamCallbackFlags statusFlags,
                           void* userData) noexcept
        {
            auto* state = static_cast<AsioCallbackState*>(userData);
            if (state == nullptr)
                return paAbort;

            const AsioCallbackGate::Scope scope(state->gate);
            const auto frames = static_cast<size_t>(frameCount);

            const auto* rawIns = static_cast<const float* const*>(inputBuffer);
            auto* rawOuts = static_cast<float* const*>(outputBuffer);
            const std::span<const float*> inputs(rawIns != nullptr ? const_cast<const float**>(rawIns) : nullptr,
                                                 rawIns != nullptr ? state->inputChannelCount : 0);
            const std::span<float*> outputs(rawOuts != nullptr ? const_cast<float**>(rawOuts) : nullptr,
                                            rawOuts != nullptr ? state->outputChannelCount : 0);

            auto clearOutputs = [&]() noexcept
            {
                if (frames == 0)
                    return;
                for (float* ch : outputs)
                {
                    if (ch != nullptr)
                        std::fill_n(ch, frames, 0.0F);
                }
            };

            if (scope.shuttingDown() || state->stats.fatalError.load(std::memory_order_relaxed))
            {
                clearOutputs();
                return paComplete;
            }

            if (state->stats.muted.load(std::memory_order_acquire))
            {
                clearOutputs();
                state->renderState.gain = 0.0F;
                return paContinue;
            }

            state->stats.recordCallbackFrames(frames, state->requestedFrames);
            if ((statusFlags & paInputOverflow) != 0)
                state->stats.inputOverflows.fetch_add(1, std::memory_order_relaxed);
            if ((statusFlags & paOutputUnderflow) != 0)
                state->stats.outputUnderflows.fetch_add(1, std::memory_order_relaxed);

            bool processedOk = false;
            const bool ok = renderGuarded(
                state->renderState, inputs, state->inputChannelIndex, outputs, frames, state->expectedGeneration,
                []() noexcept { return SoundorAsioGeneration(); },
                [state](std::span<const float> monoIn, std::span<float> outLeft,
                        std::span<float> outRight) -> ProcessStatus
                {
                    if (state->plugin == nullptr)
                        return ProcessStatus::failed;
                    const std::unique_lock processing(state->plugin->processing(), std::try_to_lock);
                    if (! processing.owns_lock())
                    {
                        state->stats.hostSkips.fetch_add(1, std::memory_order_relaxed);
                        return ProcessStatus::busy;
                    }
                    if (! state->plugin->loaded() || ! state->plugin->active())
                    {
                        state->stats.hostSkips.fetch_add(1, std::memory_order_relaxed);
                        return ProcessStatus::busy;
                    }

                    auto& job = state->job;
                    job.frames = static_cast<int64>(monoIn.size());
                    if (job.inputs.empty() || job.inputs[0].empty())
                        return ProcessStatus::failed;
                    job.inputs[0][0] = monoIn.data();
                    const size_t stereoBytes = monoIn.size() * 2 * sizeof(float);
                    if (job.output.size() < stereoBytes)
                        return ProcessStatus::failed;
                    std::memset(job.output.data(), 0, stereoBytes);
                    job.outputChanges.clear();
                    job.outputEvents.clear();
                    job.warnings.clear();
                    job.error.clear();

                    state->plugin->runProcess(job);
                    if (! job.error.empty())
                        return ProcessStatus::failed;
                    if (! extractPlanarStereo(std::span<const uint8_t>(job.output.data(), job.output.size()),
                                              monoIn.size(), outLeft, outRight))
                        return ProcessStatus::failed;
                    return ProcessStatus::ok;
                },
                processedOk);

            if (! ok)
            {
                state->stats.hostErrors.fetch_add(1, std::memory_order_relaxed);
                state->stats.fatalError.store(true, std::memory_order_release);
                return paAbort;
            }
            if (processedOk)
                state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            return paContinue;
        }

        // Heap-owned player retaining EventLoop, Plugin, callbacks, stream,
        // state, and PortAudio initialization so queued tasks and uncertain
        // teardowns never dangle against stack locals.
        struct AsioPlayer
        {
            std::string bundlePath;
            std::filesystem::path settingsPath;
            std::unique_ptr<EventLoop> loop;
            std::unique_ptr<Plugin> plugin;
            std::optional<PluginSession> session;
            std::unique_ptr<AsioCallbackState> state;
            std::unique_ptr<AsioSessionController> controller;
            std::atomic<bool> queuedAlive { true };

            PaStream* stream = nullptr;
            bool oleInitialized = false;
            bool paInitialized = false;
            bool streamStarted = false;
            PluginLifecycle pluginLifecycle {};
            EventLoop::Id watchdogTimerId = 0;
            HWND editorHwnd = nullptr;
            AudioSettings lastRequestedSettings {};
            bool recoveryPromptedForIdle = false;
            std::chrono::steady_clock::time_point epoch = std::chrono::steady_clock::now();

            void openSettingsFromEditor() const
            {
                if (! controller || controller->busy() || controller->exitRequested())
                    return;
                AudioSettings draft = lastRequestedSettings;
                if (const auto* playing = std::get_if<Playing>(&controller->playback()))
                    draft = playing->current;
                SettingsDialog dialog { .draft = draft, .live = controller->report() };
                showSettings(editorHwnd, *controller, dialog);
            }

            void logAttemptStats() const
            {
                if (! state)
                    return;
                const uint64_t callbacks = state->stats.callbacks.load(std::memory_order_relaxed);
                const uint64_t processed = state->stats.processedBlocks.load(std::memory_order_relaxed);
                const uint64_t minFrames = callbacks > 0 ? state->stats.minFrames.load(std::memory_order_relaxed) : 0;
                const uint64_t maxFrames = state->stats.maxFrames.load(std::memory_order_relaxed);
                const uint64_t lastFrames = state->stats.lastFrames.load(std::memory_order_relaxed);
                const uint64_t mismatched = state->stats.mismatchedFrameCallbacks.load(std::memory_order_relaxed);
                const uint64_t inOver = state->stats.inputOverflows.load(std::memory_order_relaxed);
                const uint64_t outUnder = state->stats.outputUnderflows.load(std::memory_order_relaxed);
                const uint64_t hostSkips = state->stats.hostSkips.load(std::memory_order_relaxed);
                const uint64_t hostErrors = state->stats.hostErrors.load(std::memory_order_relaxed);

                std::fprintf(stderr,
                             "ASIO live stopped: callbacks=%llu processed=%llu frames(min=%llu max=%llu last=%llu "
                             "mismatched=%llu) xruns(inOverflow=%llu outUnderflow=%llu) hostSkips=%llu "
                             "hostErrors=%llu\n",
                             static_cast<unsigned long long>(callbacks), static_cast<unsigned long long>(processed),
                             static_cast<unsigned long long>(minFrames), static_cast<unsigned long long>(maxFrames),
                             static_cast<unsigned long long>(lastFrames), static_cast<unsigned long long>(mismatched),
                             static_cast<unsigned long long>(inOver), static_cast<unsigned long long>(outUnder),
                             static_cast<unsigned long long>(hostSkips), static_cast<unsigned long long>(hostErrors));
                std::fflush(stderr);
            }

            bool init(bool persistConfirmed)
            {
                const HRESULT oleResult = OleInitialize(nullptr);
                oleInitialized = SUCCEEDED(oleResult);
                loop = EventLoop::create(true);

                AsioSessionHooks hooks;
                hooks.persistConfirmed = persistConfirmed;
                hooks.progressTimeoutMs = 5000;

                hooks.refreshDevices = [this](std::vector<AsioDeviceDescriptor>& devices, std::string& error)
                {
                    if (stream != nullptr)
                    {
                        error = "internal error: cannot refresh ASIO devices while stream is open";
                        return false;
                    }
                    if (paInitialized)
                    {
                        Pa_Terminate();
                        paInitialized = false;
                    }
                    const PaError initErr = Pa_Initialize();
                    if (initErr != paNoError)
                    {
                        error = "PortAudio initialization failed: " + paErrorText(initErr);
                        return false;
                    }
                    paInitialized = true;
                    if (Pa_HostApiTypeIdToHostApiIndex(paASIO) < 0)
                    {
                        error = "PortAudio ASIO host API is unavailable in this build";
                        return false;
                    }
                    devices = enumeratePortAudioDevices();
                    return true;
                };

                hooks.openAttempt = [this](const AudioSettings& settings, const SelectedAsioDevice& selected,
                                           std::array<int, 2> selectors, AsioAttempt& attempt, bool& preserved,
                                           std::string& error)
                {
                    lastRequestedSettings = settings;
                    double currentRate = 0.0;
                    if (! queryCurrentAsioSampleRate(selected.name, currentRate, error))
                        return false;

                    PaStreamParameters inParams {};
                    inParams.device = static_cast<PaDeviceIndex>(selected.index);
                    inParams.channelCount = selected.inputChannelCount;
                    inParams.sampleFormat = paFloat32 | paNonInterleaved;
                    inParams.suggestedLatency = static_cast<double>(settings.frames) / currentRate;

                    PaAsioStreamInfo outAsioInfo {};
                    outAsioInfo.size = sizeof(PaAsioStreamInfo);
                    outAsioInfo.hostApiType = paASIO;
                    outAsioInfo.version = 1;
                    outAsioInfo.flags = paAsioUseChannelSelectors;
                    outAsioInfo.channelSelectors = selectors.data();

                    PaStreamParameters outParams {};
                    outParams.device = static_cast<PaDeviceIndex>(selected.index);
                    outParams.channelCount = 2;
                    outParams.sampleFormat = paFloat32 | paNonInterleaved;
                    outParams.suggestedLatency = static_cast<double>(settings.frames) / currentRate;
                    outParams.hostApiSpecificStreamInfo = &outAsioInfo;

                    const PaError formatErr = Pa_IsFormatSupported(&inParams, &outParams, currentRate);
                    if (formatErr != paFormatIsSupported)
                    {
                        error = "ASIO driver \"" + selected.name + "\" rejected duplex float32 format at current rate "
                                + std::to_string(currentRate) + " Hz: " + paErrorText(formatErr);
                        return false;
                    }

                    state = std::make_unique<AsioCallbackState>();
                    state->expectedGeneration = attempt.startGeneration;
                    state->requestedFrames = static_cast<size_t>(settings.frames);
                    state->renderState.capacity = static_cast<size_t>(settings.frames);
                    state->renderState.gain = 0.0F;
                    state->inputChannelCount = static_cast<size_t>(selected.inputChannelCount);
                    state->outputChannelCount = 2;
                    state->inputChannelIndex = selected.inputChannelIndex;

                    const PaError openErr = Pa_OpenStream(&stream, &inParams, &outParams, currentRate,
                                                          static_cast<unsigned long>(settings.frames), paNoFlag,
                                                          &paAsioCallback, state.get());
                    if (openErr != paNoError || stream == nullptr)
                    {
                        error =
                            "failed to open ASIO duplex stream on \"" + selected.name + "\": " + paErrorText(openErr);
                        if (SoundorAsioPreserved())
                            preserved = true;
                        else
                            state.reset();
                        return false;
                    }

                    const PaStreamInfo* info = Pa_GetStreamInfo(stream);
                    if (info == nullptr || ! std::isfinite(info->sampleRate) || info->sampleRate <= 0.0
                        || std::fabs(info->sampleRate - currentRate) > 1e-3)
                    {
                        error =
                            info == nullptr
                                ? "ASIO stream did not report stream info"
                                : ("ASIO stream reported sample rate " + std::to_string(info->sampleRate)
                                   + " Hz, differing from driver current rate " + std::to_string(currentRate) + " Hz");
                        const PaError closeErr = Pa_CloseStream(stream);
                        if (closeErr != paNoError || SoundorAsioPreserved())
                        {
                            preserved = true;
                        }
                        else
                        {
                            stream = nullptr;
                            state.reset();
                        }
                        return false;
                    }

                    const unsigned long driverFrames = SoundorAsioDriverFrames();
                    const unsigned long effectiveDriverFrames =
                        driverFrames > 0 ? driverFrames : static_cast<unsigned long>(settings.frames);
                    state->renderState.capacity = std::max<size_t>(static_cast<size_t>(settings.frames),
                                                                   static_cast<size_t>(effectiveDriverFrames));

                    const bool latencyValid = SoundorAsioLatencyValid();
                    attempt.gate = &state->gate;
                    attempt.stats = &state->stats;
                    attempt.report = StreamReport {
                        .rate = info->sampleRate,
                        .driverFrames = effectiveDriverFrames,
                        .inputMs = sanitizeLatencyMs(info->inputLatency, latencyValid),
                        .outputMs = sanitizeLatencyMs(info->outputLatency, latencyValid),
                        .pluginSamples = 0,
                    };
                    return true;
                };

                hooks.preparePlugin = [this, persistConfirmed](const StreamReport& report,
                                                               const AudioSettings& settings, AsioAttempt& attempt,
                                                               std::string& error)
                {
                    try
                    {
                        const auto blockSize = static_cast<int32>(std::max<size_t>(
                            static_cast<size_t>(settings.frames), static_cast<size_t>(report.driverFrames)));
                        auto makeSetup = [](double sampleRate, int32 block) -> Setup
                        {
                            Setup setup;
                            setup.sampleRate = sampleRate;
                            setup.blockSize = block;
                            setup.processMode = Vst::kRealtime;
                            setup.inputs = { BusRequest { .arrangement = Vst::SpeakerArr::kMono, .active = true } };
                            setup.outputs = { BusRequest { .arrangement = Vst::SpeakerArr::kStereo, .active = true } };
                            return setup;
                        };

                        auto verifyActiveWithEditor = [this](std::string& verifyError) -> bool
                        {
                            if (! plugin || ! plugin->loaded() || ! plugin->active() || plugin->mainInputChannels() != 1
                                || plugin->mainOutputChannels() != 2)
                            {
                                verifyError = "plugin did not stay active in mono-to-stereo layout";
                                return false;
                            }
                            if (! plugin->editorOpen() || editorHwnd == nullptr)
                            {
                                verifyError = "plugin editor window is not open";
                                return false;
                            }
                            return true;
                        };

                        bool unrecoverable = false;
                        const bool ready = pluginLifecycle.prepare(
                            report.rate, blockSize,
                            [this, &makeSetup, persistConfirmed](double sampleRate, int32 block,
                                                                 std::string& loadError) -> bool
                            {
                                PluginCallbacks callbacks;
                                callbacks.emit = [this](const std::string& event, const Json& /*params*/)
                                {
                                    if (! queuedAlive.load(std::memory_order_acquire))
                                        return;
                                    if (event == "editorClosed" && controller)
                                        controller->requestClose();
                                };
                                callbacks.createWindow = [this](const std::string& title, int width, int height,
                                                                EditorWindow::Callbacks windowCallbacks,
                                                                std::string& winError)
                                {
                                    auto window = EditorWindow::create(*loop, title, width, height,
                                                                       std::move(windowCallbacks), winError);
                                    if (window)
                                        editorHwnd = static_cast<HWND>(window->parentHandle());
                                    return window;
                                };

                                plugin = std::make_unique<Plugin>(*loop, true, std::move(callbacks));
                                plugin->load(bundlePath, "", "", makeSetup(sampleRate, block));
                                if (persistConfirmed)
                                {
                                    const auto base = localSoundorDirectory();
                                    if (! base.empty())
                                    {
                                        session.emplace(base / "vst3-host" / "sessions", plugin->classId());
                                        const auto warning = session->restore(*plugin);
                                        if (! warning.empty())
                                            std::fprintf(stderr,
                                                         "soundor-vst3-host: starting with plugin defaults: %s\n",
                                                         warning.c_str());
                                    }
                                }
                                if (! plugin->active() || plugin->mainInputChannels() != 1
                                    || plugin->mainOutputChannels() != 2)
                                {
                                    loadError = "plugin \"" + plugin->name() + "\" negotiated "
                                                + std::to_string(plugin->mainInputChannels()) + " input(s) and "
                                                + std::to_string(plugin->mainOutputChannels())
                                                + " output(s); active mono-to-stereo layout is required";
                                    return false;
                                }
                                return true;
                            },
                            [this](std::string& editorError) -> bool
                            {
                                plugin->openEditor(std::nullopt);
                                if (! plugin->editorOpen() || editorHwnd == nullptr)
                                {
                                    editorError = "plugin editor failed to open";
                                    return false;
                                }
                                attachAsioSettingsMenu(editorHwnd, [this] { openSettingsFromEditor(); });
                                return true;
                            },
                            [this, &makeSetup](double sampleRate, int32 block, std::string&) -> bool
                            {
                                plugin->configure(makeSetup(sampleRate, block));
                                return true;
                            },
                            verifyActiveWithEditor, unrecoverable, error);

                        if (! ready)
                        {
                            if (unrecoverable && controller)
                                controller->failAndClose(error);
                            return false;
                        }

                        const auto inBuses = plugin->inputBusChannels();
                        const auto outBuses = plugin->outputBusChannels();
                        state->job.inputs.assign(inBuses.size(), {});
                        for (size_t bus = 0; bus < inBuses.size(); ++bus)
                        {
                            state->job.inputs[bus].assign(static_cast<size_t>(std::max<int32>(inBuses[bus], 0)),
                                                          nullptr);
                        }
                        state->job.outputChannels.assign(outBuses.size(), 0);
                        if (! outBuses.empty())
                            state->job.outputChannels[0] = 2;
                        state->job.output.resize(state->renderState.capacity * 2 * sizeof(float));
                        state->job.outputChanges.reserve(64);
                        state->job.outputEvents.reserve(64);
                        state->job.warnings.reserve(16);
                        state->renderState.gain = 0.0F;
                        state->plugin = plugin.get();

                        attempt.report.pluginSamples = plugin->latencySamples();
                        return true;
                    }
                    catch (const std::exception& ex)
                    {
                        error = ex.what();
                        return false;
                    }
                };

                hooks.startAttempt = [this](AsioAttempt& attempt, std::string& error)
                {
                    const PaError startErr = Pa_StartStream(stream);
                    if (startErr != paNoError)
                    {
                        error = "failed to start ASIO stream: " + paErrorText(startErr);
                        return false;
                    }
                    streamStarted = true;

                    const auto total = totalLatencyMs(attempt.report);
                    std::fprintf(stderr,
                                 "ASIO live started: plugin=\"%s\" rate=%.1f Hz requestedFrames=%zu "
                                 "driverFrames=%lu\n",
                                 plugin ? plugin->name().c_str() : "", attempt.report.rate, state->requestedFrames,
                                 attempt.report.driverFrames);
                    if (attempt.report.inputMs.has_value() && attempt.report.outputMs.has_value() && total.has_value())
                    {
                        std::fprintf(
                            stderr,
                            "  reportedLatency: in=%.2f ms, out=%.2f ms, total=%.2f ms, "
                            "pluginLatency=%u samples (%.2f ms)\n",
                            *attempt.report.inputMs, *attempt.report.outputMs, *total,
                            static_cast<unsigned>(attempt.report.pluginSamples),
                            attempt.report.rate > 0.0
                                ? (1000.0 * static_cast<double>(attempt.report.pluginSamples) / attempt.report.rate)
                                : 0.0);
                    }
                    else
                    {
                        std::fprintf(
                            stderr, "  reportedLatency: unavailable, pluginLatency=%u samples (%.2f ms)\n",
                            static_cast<unsigned>(attempt.report.pluginSamples),
                            attempt.report.rate > 0.0
                                ? (1000.0 * static_cast<double>(attempt.report.pluginSamples) / attempt.report.rate)
                                : 0.0);
                    }
                    std::fflush(stderr);
                    return true;
                };

                hooks.isStreamActive = [this]() -> std::optional<bool>
                {
                    if (stream == nullptr)
                        return false;
                    const PaError active = Pa_IsStreamActive(stream);
                    if (active < 0)
                        return std::nullopt;
                    return active == 1;
                };

                hooks.isStreamStopped = [this]() -> std::optional<bool>
                {
                    if (stream == nullptr)
                        return true;
                    const PaError stopped = Pa_IsStreamStopped(stream);
                    if (stopped < 0)
                        return std::nullopt;
                    return stopped == 1;
                };

                hooks.stopAttempt = [this]
                {
                    if (! streamStarted || stream == nullptr)
                        return true;
                    const PaError err = Pa_StopStream(stream);
                    if (err != paNoError)
                    {
                        std::fprintf(stderr, "soundor-vst3-host: Pa_StopStream failed: %s\n", paErrorText(err).c_str());
                        return false;
                    }
                    streamStarted = false;
                    return true;
                };

                hooks.abortAttempt = [this]
                {
                    if (stream == nullptr)
                        return true;
                    const PaError err = Pa_AbortStream(stream);
                    if (err != paNoError)
                    {
                        std::fprintf(stderr, "soundor-vst3-host: Pa_AbortStream failed: %s\n",
                                     paErrorText(err).c_str());
                        return false;
                    }
                    streamStarted = false;
                    return true;
                };

                hooks.closeAttempt = [this](bool& preserved)
                {
                    if (stream == nullptr)
                        return true;
                    const PaError err = Pa_CloseStream(stream);
                    preserved = SoundorAsioPreserved();
                    if (err != paNoError || preserved)
                    {
                        std::fprintf(stderr, "soundor-vst3-host: Pa_CloseStream failed: %s\n",
                                     paErrorText(err).c_str());
                        return false;
                    }
                    stream = nullptr;
                    streamStarted = false;
                    return true;
                };

                hooks.destroyAttemptState = [this]
                {
                    logAttemptStats();
                    state.reset();
                };

                hooks.generation = [] { return SoundorAsioGeneration(); };
                hooks.isBackendPreserved = [] { return SoundorAsioPreserved(); };

                hooks.queryLiveRate = [](double& liveRate)
                {
                    ASIOSampleRate rate = 0.0;
                    const ASIOError rc = ASIOGetSampleRate(&rate);
                    if (rc != ASE_OK || ! std::isfinite(rate) || rate <= 0.0)
                        return false;
                    liveRate = rate;
                    return true;
                };

                hooks.refreshLiveReport = [this](StreamReport& report)
                {
                    // Rate was already queried once via queryLiveRate before
                    // refreshing driver frames, latencies, and plugin latency.
                    const unsigned long df = SoundorAsioDriverFrames();
                    if (df > 0)
                        report.driverFrames = df;
                    const bool latencyValid = SoundorAsioLatencyValid();
                    if (stream != nullptr)
                    {
                        if (const PaStreamInfo* info = Pa_GetStreamInfo(stream); info != nullptr)
                        {
                            report.inputMs = sanitizeLatencyMs(info->inputLatency, latencyValid);
                            report.outputMs = sanitizeLatencyMs(info->outputLatency, latencyValid);
                        }
                    }
                    if (plugin)
                        report.pluginSamples = plugin->latencySamples();
                    return true;
                };

                hooks.openControlPanel = [](std::string& error)
                {
                    const ASIOError rc = ASIOControlPanel();
                    if (rc != ASE_OK && rc != ASE_SUCCESS)
                    {
                        error = "ASIOControlPanel failed (code " + std::to_string(rc) + ")";
                        return false;
                    }
                    return true;
                };

                hooks.save = [this](const AudioSettings& settings, std::string& error)
                {
                    if (settingsPath.empty())
                    {
                        error = "LOCALAPPDATA is not set; cannot determine settings path";
                        return false;
                    }
                    try
                    {
                        saveSettings(settingsPath, settings);
                        return true;
                    }
                    catch (const std::exception& ex)
                    {
                        error = ex.what();
                        return false;
                    }
                };

                hooks.nowMs = [this]
                {
                    return static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - epoch)
                            .count());
                };

                hooks.onStateChanged = [this]
                {
                    refreshActiveSettingsDialog();
                    if (! controller)
                        return;
                    if (std::holds_alternative<Playing>(controller->playback())
                        || std::holds_alternative<Starting>(controller->playback()))
                    {
                        recoveryPromptedForIdle = false;
                        return;
                    }
                    if (std::holds_alternative<Idle>(controller->playback()) && editorHwnd != nullptr
                        && ! recoveryPromptedForIdle && ! controller->exitRequested() && loop)
                    {
                        recoveryPromptedForIdle = true;
                        loop->post(
                            [this]
                            {
                                if (! queuedAlive.load(std::memory_order_acquire) || ! controller)
                                    return;
                                if (std::holds_alternative<Idle>(controller->playback()) && editorHwnd != nullptr
                                    && ! controller->exitRequested())
                                {
                                    openSettingsFromEditor();
                                }
                            });
                    }
                };

                hooks.onSaveError = [] { refreshActiveSettingsDialog(); };

                hooks.onFatalShutdown = [this]
                {
                    queuedAlive.store(false, std::memory_order_release);
                    closeActiveSettingsDialog();
                    if (loop)
                        loop->quit();
                };

                hooks.cancelTimer = [this]
                {
                    if (loop && watchdogTimerId != 0)
                    {
                        loop->removeTimer(watchdogTimerId);
                        watchdogTimerId = 0;
                    }
                };

                hooks.savePluginState = [this]
                {
                    if (! session || ! plugin || ! pluginLifecycle.setupValid)
                        return;
                    try
                    {
                        session->save(*plugin);
                    }
                    catch (const std::exception& ex)
                    {
                        std::fprintf(stderr, "soundor-vst3-host: could not save plugin session: %s\n", ex.what());
                    }
                    catch (...)
                    {
                        std::fprintf(stderr, "soundor-vst3-host: plugin threw while saving session\n");
                    }
                };

                hooks.closeEditor = [this]
                {
                    if (editorHwnd != nullptr)
                        detachAsioSettingsMenu(editorHwnd);
                    if (plugin && plugin->editorOpen())
                        plugin->closeEditor();
                    editorHwnd = nullptr;
                };

                hooks.destroyPlugin = [this] { plugin.reset(); };

                hooks.terminateAudioBackend = [this]
                {
                    if (paInitialized)
                    {
                        Pa_Terminate();
                        paInitialized = false;
                    }
                };

                hooks.uninitOle = [this]
                {
                    if (oleInitialized)
                    {
                        OleUninitialize();
                        oleInitialized = false;
                    }
                };

                controller = std::make_unique<AsioSessionController>(std::move(hooks));
                watchdogTimerId = loop->addTimer(100,
                                                 [this]
                                                 {
                                                     if (! queuedAlive.load(std::memory_order_acquire) || ! controller)
                                                         return;
                                                     controller->tick();
                                                 });
                return true;
            }
        };

        // Intentionally relinquish ownership on terminal Preserved exit:
        // a static container destructor would still destroy Plugin,
        // AsioCallbackState, and EventLoop during CRT exit while an unstopped
        // or undisposed ASIO callback could still be executing.
        void retainPreservedPlayer(std::unique_ptr<AsioPlayer> player) noexcept
        {
            static std::atomic<AsioPlayer*> preservedPlayer { nullptr };
            AsioPlayer* raw = player.release();
            AsioPlayer* expected = nullptr;
            (void)preservedPlayer.compare_exchange_strong(expected, raw, std::memory_order_release,
                                                          std::memory_order_relaxed);
        }

        int runAsioList()
        {
            const HRESULT ole = OleInitialize(nullptr);
            struct OleGuard
            {
                bool active;
                ~OleGuard()
                {
                    if (active)
                        OleUninitialize();
                }
            } oleGuard { SUCCEEDED(ole) };

            const PaError initErr = Pa_Initialize();
            if (initErr != paNoError)
            {
                std::fprintf(stderr, "soundor-vst3-host: PortAudio initialization failed: %s\n",
                             paErrorText(initErr).c_str());
                return 1;
            }
            struct PaGuard
            {
                ~PaGuard() { Pa_Terminate(); }
            } paGuard;

            const auto allDevices = enumeratePortAudioDevices();
            const auto asioDevices = listAsioDevices(allDevices);
            if (asioDevices.empty())
            {
                std::printf("No ASIO drivers found.\n");
                return 0;
            }

            for (const auto& device : asioDevices)
            {
                long minBuf = 0;
                long maxBuf = 0;
                long prefBuf = 0;
                long gran = 0;
                const PaError bufErr = PaAsio_GetAvailableBufferSizes(static_cast<PaDeviceIndex>(device.index), &minBuf,
                                                                      &maxBuf, &prefBuf, &gran);
                if (bufErr == paNoError)
                {
                    std::printf("%s\tinputs=%d\toutputs=%d\tbuffer=%ld..%ld (preferred=%ld, granularity=%ld)\n",
                                device.name.c_str(), device.maxInputChannels, device.maxOutputChannels, minBuf, maxBuf,
                                prefBuf, gran);
                }
                else
                {
                    std::printf("%s\tinputs=%d\toutputs=%d\n", device.name.c_str(), device.maxInputChannels,
                                device.maxOutputChannels);
                }
            }
            return 0;
        }

        int runAsioSession(const std::string& bundle, const AudioSettings& initial, bool persistConfirmed,
                           std::optional<std::string> initialInvalidError)
        {
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            ensureCpuRendererIfUnset();

            auto player = std::make_unique<AsioPlayer>();
            player->bundlePath = bundle;
            player->settingsPath = defaultAsioSettingsPath();
            player->lastRequestedSettings = initial;
            player->init(persistConfirmed);

            auto finish = [&](int fallbackExitCode) -> int
            {
                const SessionFinish done = finishAsioSession(*player->controller, fallbackExitCode);
                if (! done.error.empty())
                    std::fprintf(stderr, "soundor-vst3-host: %s\n", done.error.c_str());
                if (done.preservePlayer)
                {
                    retainPreservedPlayer(std::move(player));
                    return done.exitCode != 0 ? done.exitCode : 1;
                }
                return done.exitCode;
            };

            auto runOwnerlessRecovery = [&]() -> bool
            {
                SettingsDialog dialog { .draft = initial, .live = std::nullopt };
                showSettings(nullptr, *player->controller, dialog);
                return ! player->controller->exitRequested() && player->plugin != nullptr
                       && player->pluginLifecycle.stage == PluginAcquireStage::ready
                       && std::holds_alternative<Playing>(player->controller->playback());
            };

            if (initialInvalidError.has_value())
            {
                player->controller->refreshDeviceList();
                player->controller->setIdleError(*initialInvalidError);
                std::fprintf(stderr, "soundor-vst3-host: saved ASIO settings invalid: %s\n",
                             initialInvalidError->c_str());
                if (! runOwnerlessRecovery())
                    return finish(1);
            }
            else
            {
                player->controller->apply(initial);
                if (std::holds_alternative<Preserved>(player->controller->playback())
                    || player->controller->result().preservedCallbackResources || player->controller->exitRequested())
                {
                    return finish(1);
                }
                if (const auto* idle = std::get_if<Idle>(&player->controller->playback()))
                {
                    std::fprintf(stderr, "soundor-vst3-host: %s\n", idle->error.c_str());
                    if (! runOwnerlessRecovery())
                        return finish(1);
                }
            }

            if (! player->controller->exitRequested())
                player->loop->run();

            return finish(0);
        }
    } // namespace

    int runAsio(const Request& request)
    {
        if (std::holds_alternative<List>(request))
            return runAsioList();
        if (const auto* play = std::get_if<Play>(&request))
        {
            const AudioSettings initial {
                .driver = play->driver,
                .input = play->input,
                .firstOutput = 1,
                .frames = play->frames,
            };
            return runAsioSession(play->bundle, initial, false, std::nullopt);
        }
        const auto& restore = std::get<Restore>(request);
        const std::filesystem::path path = defaultAsioSettingsPath();
        const Saved saved = path.empty() ? Saved { Missing {} } : readSettings(path);
        const AudioSettings initial = resolve(restore, saved);
        std::optional<std::string> invalidError;
        if (const auto* inv = std::get_if<Invalid>(&saved))
            invalidError = inv->error;
        return runAsioSession(restore.bundle, initial, true, std::move(invalidError));
    }
} // namespace soundor::vst3host
