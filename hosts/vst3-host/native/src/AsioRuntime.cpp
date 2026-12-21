// Windows opt-in ASIO live-play backend using PortAudio + Steinberg ASIO SDK
// and the existing VST3 Plugin + Windows EditorWindow (no Node protocol or SDL).
#include "AsioCore.h"
#include "EditorWindow.h"
#include "EventLoop.h"
#include "Plugin.h"

// Order-sensitive Windows/COM and ASIO SDK headers: <windows.h>/<ole2.h>
// define `interface` before iasiodrv.h, and asiosys.h defines IEEE754_64FLOAT
// before asio.h.
// clang-format off
#ifndef NOMINMAX
    #define NOMINMAX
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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

        struct AsioCallbackState
        {
            AsioCallbackGate gate;
            AsioStats stats;
            Render renderState;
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

            if (scope.shuttingDown() || state->stats.fatalError.load(std::memory_order_relaxed))
            {
                if (frames > 0)
                {
                    for (float* ch : outputs)
                    {
                        if (ch != nullptr)
                            std::fill_n(ch, frames, 0.0F);
                    }
                }
                return paComplete;
            }

            state->stats.recordCallbackFrames(frames, state->requestedFrames);
            if ((statusFlags & paInputOverflow) != 0)
                state->stats.inputOverflows.fetch_add(1, std::memory_order_relaxed);
            if ((statusFlags & paOutputUnderflow) != 0)
                state->stats.outputUnderflows.fetch_add(1, std::memory_order_relaxed);

            const bool ok =
                render(state->renderState, inputs, state->inputChannelIndex, outputs, frames,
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
                       });

            if (! ok)
            {
                state->stats.hostErrors.fetch_add(1, std::memory_order_relaxed);
                state->stats.fatalError.store(true, std::memory_order_release);
                return paAbort;
            }
            return paContinue;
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

        int runAsioPlay(const Play& play)
        {
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            ensureCpuRendererIfUnset();
            const HRESULT oleResult = OleInitialize(nullptr);
            bool oleInitialized = SUCCEEDED(oleResult);
            bool paInitialized = false;
            bool streamStarted = false;

            auto loop = EventLoop::create(true);
            auto state = std::make_unique<AsioCallbackState>();
            auto queuedAlive = std::make_shared<std::atomic<bool>>(true);
            std::unique_ptr<Plugin> plugin;

            SelectedAsioDevice selected;
            double currentRate = 0.0;
            double reportedRate = 0.0;
            double reportedInputLatencySec = 0.0;
            double reportedOutputLatencySec = 0.0;
            long minBuf = 0;
            long maxBuf = 0;
            long prefBuf = 0;
            long gran = 0;
            bool hasBufInfo = false;
            uint32 pluginLatencySamples = 0;
            std::string pluginName;

            PaStream* stream = nullptr;
            EventLoop::Id watchdogTimerId = 0;
            std::function<void()> onEditorClosed;
            std::chrono::steady_clock::time_point startTime {};

            AsioSessionHooks hooks;
            hooks.gate = &state->gate;
            hooks.stats = &state->stats;
            hooks.firstCallbackTimeoutMs = 5000;

            hooks.initAudioBackend = [&](std::string& error)
            {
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
                try
                {
                    const auto allDevices = enumeratePortAudioDevices();
                    selected = selectAsioDevice(allDevices, play.driver, play.input);
                }
                catch (const std::exception& e)
                {
                    error = e.what();
                    return false;
                }

                hasBufInfo = PaAsio_GetAvailableBufferSizes(static_cast<PaDeviceIndex>(selected.index), &minBuf,
                                                            &maxBuf, &prefBuf, &gran)
                             == paNoError;

                return queryCurrentAsioSampleRate(selected.name, currentRate, error);
            };

            hooks.openStream = [&](std::string& error)
            {
                PaStreamParameters inParams {};
                inParams.device = static_cast<PaDeviceIndex>(selected.index);
                inParams.channelCount = selected.inputChannelCount;
                inParams.sampleFormat = paFloat32 | paNonInterleaved;
                inParams.suggestedLatency = static_cast<double>(play.frames) / currentRate;

                PaStreamParameters outParams {};
                outParams.device = static_cast<PaDeviceIndex>(selected.index);
                outParams.channelCount = selected.outputChannelCount;
                outParams.sampleFormat = paFloat32 | paNonInterleaved;
                outParams.suggestedLatency = static_cast<double>(play.frames) / currentRate;

                const PaError formatErr = Pa_IsFormatSupported(&inParams, &outParams, currentRate);
                if (formatErr != paFormatIsSupported)
                {
                    error = "ASIO driver \"" + selected.name + "\" rejected duplex float32 format at current rate "
                            + std::to_string(currentRate) + " Hz: " + paErrorText(formatErr);
                    return false;
                }

                state->requestedFrames = static_cast<size_t>(play.frames);
                state->renderState.capacity = static_cast<size_t>(play.frames);
                state->renderState.gain = 0.0F;
                state->inputChannelCount = static_cast<size_t>(selected.inputChannelCount);
                state->outputChannelCount = static_cast<size_t>(selected.outputChannelCount);
                state->inputChannelIndex = selected.inputChannelIndex;

                const PaError openErr =
                    Pa_OpenStream(&stream, &inParams, &outParams, currentRate, static_cast<unsigned long>(play.frames),
                                  paNoFlag, &paAsioCallback, state.get());
                if (openErr != paNoError || stream == nullptr)
                {
                    error = "failed to open ASIO duplex stream on \"" + selected.name + "\": " + paErrorText(openErr);
                    return false;
                }

                const PaStreamInfo* info = Pa_GetStreamInfo(stream);
                if (info == nullptr || ! std::isfinite(info->sampleRate) || info->sampleRate <= 0.0)
                {
                    error = "ASIO stream did not report a valid sample rate";
                    return false;
                }
                if (std::fabs(info->sampleRate - currentRate) > 1e-3)
                {
                    error = "ASIO stream reported sample rate " + std::to_string(info->sampleRate)
                            + " Hz, differing from driver current rate " + std::to_string(currentRate) + " Hz";
                    return false;
                }

                reportedRate = info->sampleRate;
                reportedInputLatencySec = info->inputLatency;
                reportedOutputLatencySec = info->outputLatency;
                return true;
            };

            hooks.loadPlugin = [&](std::string& error)
            {
                try
                {
                    PluginCallbacks callbacks;
                    callbacks.emit = [queuedAlive, &onEditorClosed](const std::string& event, const Json& /*params*/)
                    {
                        if (! queuedAlive->load(std::memory_order_acquire))
                            return;
                        if (event == "editorClosed" && onEditorClosed)
                            onEditorClosed();
                    };
                    callbacks.createWindow = [&loop](const std::string& title, int width, int height,
                                                     EditorWindow::Callbacks windowCallbacks, std::string& winError)
                    { return EditorWindow::create(*loop, title, width, height, std::move(windowCallbacks), winError); };

                    plugin = std::make_unique<Plugin>(*loop, true, std::move(callbacks));

                    Setup setup;
                    setup.sampleRate = reportedRate;
                    setup.blockSize = static_cast<int32>(state->renderState.capacity);
                    setup.processMode = Vst::kRealtime;
                    setup.inputs = { BusRequest { .arrangement = Vst::SpeakerArr::kMono, .active = true } };
                    setup.outputs = { BusRequest { .arrangement = Vst::SpeakerArr::kStereo, .active = true } };

                    plugin->load(play.bundle, "", "", setup);
                    if (plugin->mainInputChannels() != 1 || plugin->mainOutputChannels() != 2)
                    {
                        error = "plugin \"" + plugin->name() + "\" negotiated "
                                + std::to_string(plugin->mainInputChannels()) + " input(s) and "
                                + std::to_string(plugin->mainOutputChannels())
                                + " output(s); mono-to-stereo layout is required";
                        return false;
                    }

                    const auto inBuses = plugin->inputBusChannels();
                    const auto outBuses = plugin->outputBusChannels();
                    state->job.inputs.assign(inBuses.size(), {});
                    for (size_t bus = 0; bus < inBuses.size(); ++bus)
                        state->job.inputs[bus].assign(static_cast<size_t>(std::max<int32>(inBuses[bus], 0)), nullptr);
                    state->job.outputChannels.assign(outBuses.size(), 0);
                    if (! outBuses.empty())
                        state->job.outputChannels[0] = 2;
                    state->job.output.resize(state->renderState.capacity * 2 * sizeof(float));
                    state->job.outputChanges.reserve(64);
                    state->job.outputEvents.reserve(64);
                    state->job.warnings.reserve(16);
                    state->plugin = plugin.get();

                    pluginName = plugin->name();
                    pluginLatencySamples = plugin->latencySamples();
                    return true;
                }
                catch (const std::exception& e)
                {
                    error = e.what();
                    return false;
                }
            };

            hooks.openEditor = [&](std::function<void()> onClosed, std::string& error)
            {
                onEditorClosed = std::move(onClosed);
                try
                {
                    plugin->openEditor(std::nullopt);
                    return true;
                }
                catch (const std::exception& e)
                {
                    error = e.what();
                    return false;
                }
            };

            hooks.startStream = [&](std::string& error)
            {
                const PaError startErr = Pa_StartStream(stream);
                if (startErr != paNoError)
                {
                    error = "failed to start ASIO stream on \"" + selected.name + "\": " + paErrorText(startErr);
                    return false;
                }
                streamStarted = true;
                startTime = std::chrono::steady_clock::now();

                std::fprintf(stderr,
                             "ASIO live started: plugin=\"%s\" driver=\"%s\" input=%d (opened %d in / %d out)\n"
                             "  rate=%.1f Hz (driver current %.1f Hz), requestedFrames=%d",
                             pluginName.c_str(), selected.name.c_str(), play.input, selected.inputChannelCount,
                             selected.outputChannelCount, reportedRate, currentRate, play.frames);
                if (hasBufInfo)
                {
                    std::fprintf(stderr, ", driverBuffers=%ld..%ld (preferred=%ld, granularity=%ld)", minBuf, maxBuf,
                                 prefBuf, gran);
                }
                std::fprintf(stderr,
                             "\n  reportedLatency: in=%.2f ms (%.1f frames), out=%.2f ms (%.1f frames), "
                             "pluginLatency=%u samples (%.2f ms)\n",
                             reportedInputLatencySec * 1000.0, reportedInputLatencySec * reportedRate,
                             reportedOutputLatencySec * 1000.0, reportedOutputLatencySec * reportedRate,
                             static_cast<unsigned>(pluginLatencySamples),
                             reportedRate > 0.0 ? (1000.0 * static_cast<double>(pluginLatencySamples) / reportedRate)
                                                : 0.0);
                std::fflush(stderr);
                return true;
            };

            hooks.startTimer = [&](std::function<void()> onTick)
            { watchdogTimerId = loop->addTimer(100, std::move(onTick)); };
            hooks.cancelTimer = [&]
            {
                if (watchdogTimerId != 0)
                {
                    loop->removeTimer(watchdogTimerId);
                    watchdogTimerId = 0;
                }
            };
            hooks.elapsedMsSinceStart = [&]
            {
                return static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime)
                        .count());
            };
            hooks.runLoop = [&] { loop->run(); };
            hooks.quitLoop = [&] { loop->quit(); };

            hooks.invalidateQueuedWork = [&]
            {
                queuedAlive->store(false, std::memory_order_release);
                onEditorClosed = nullptr;
            };
            hooks.closeEditor = [&]
            {
                if (plugin && plugin->editorOpen())
                    plugin->closeEditor();
            };
            hooks.stopStream = [&]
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
            hooks.closeStream = [&]
            {
                if (stream == nullptr)
                    return true;
                const PaError err = Pa_CloseStream(stream);
                if (err != paNoError)
                {
                    std::fprintf(stderr, "soundor-vst3-host: Pa_CloseStream failed: %s\n", paErrorText(err).c_str());
                    return false;
                }
                stream = nullptr;
                return true;
            };

            // Snapshot stats before state is destroyed on clean shutdown.
            uint64_t callbacks = 0;
            uint64_t minFrames = 0;
            uint64_t maxFrames = 0;
            uint64_t lastFrames = 0;
            uint64_t mismatched = 0;
            uint64_t inputOverflows = 0;
            uint64_t outputUnderflows = 0;
            uint64_t hostSkips = 0;
            uint64_t hostErrors = 0;
            auto snapshotStats = [&]
            {
                callbacks = state->stats.callbacks.load(std::memory_order_relaxed);
                minFrames = callbacks > 0 ? state->stats.minFrames.load(std::memory_order_relaxed) : 0;
                maxFrames = state->stats.maxFrames.load(std::memory_order_relaxed);
                lastFrames = state->stats.lastFrames.load(std::memory_order_relaxed);
                mismatched = state->stats.mismatchedFrameCallbacks.load(std::memory_order_relaxed);
                inputOverflows = state->stats.inputOverflows.load(std::memory_order_relaxed);
                outputUnderflows = state->stats.outputUnderflows.load(std::memory_order_relaxed);
                hostSkips = state->stats.hostSkips.load(std::memory_order_relaxed);
                hostErrors = state->stats.hostErrors.load(std::memory_order_relaxed);
            };

            hooks.destroyCallbackState = [&]
            {
                if (state)
                {
                    snapshotStats();
                    state.reset();
                }
            };
            hooks.destroyPlugin = [&] { plugin.reset(); };
            hooks.terminateAudioBackend = [&]
            {
                if (paInitialized)
                {
                    Pa_Terminate();
                    paInitialized = false;
                }
            };
            hooks.uninitOle = [&]
            {
                if (oleInitialized)
                {
                    OleUninitialize();
                    oleInitialized = false;
                }
            };

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();

            if (result.preservedCallbackResources)
            {
                if (state)
                    snapshotStats();
                // Retain callback-owned resources for process lifetime when
                // stop/close failed so an in-flight or late driver callback
                // cannot touch freed memory.
                static auto* const preserved = new std::vector<void*>();
                if (state)
                    preserved->push_back(state.release());
                if (plugin)
                    preserved->push_back(plugin.release());
            }
            else if (state)
            {
                snapshotStats();
            }

            if (! result.error.empty())
                std::fprintf(stderr, "soundor-vst3-host: %s\n", result.error.c_str());

            if (reportedRate > 0.0)
            {
                std::fprintf(
                    stderr,
                    "ASIO live summary: callbacks=%llu requestedFrames=%d observedFrames=%llu..%llu "
                    "(last=%llu, mismatched=%llu)\n"
                    "  driverXruns: inputOverflows=%llu outputUnderflows=%llu\n"
                    "  hostEvents: contentionSkips=%llu callbackErrors=%llu preservedResources=%s\n",
                    static_cast<unsigned long long>(callbacks), play.frames, static_cast<unsigned long long>(minFrames),
                    static_cast<unsigned long long>(maxFrames), static_cast<unsigned long long>(lastFrames),
                    static_cast<unsigned long long>(mismatched), static_cast<unsigned long long>(inputOverflows),
                    static_cast<unsigned long long>(outputUnderflows), static_cast<unsigned long long>(hostSkips),
                    static_cast<unsigned long long>(hostErrors), result.preservedCallbackResources ? "true" : "false");
            }
            std::fflush(stderr);
            return result.exitCode;
        }
    } // namespace

    int runAsio(const Request& request)
    {
        if (std::holds_alternative<List>(request))
            return runAsioList();
        return runAsioPlay(std::get<Play>(request));
    }
} // namespace soundor::vst3host
