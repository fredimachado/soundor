#include "NativeAudio.h"

#include "imgui.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace soundor::vst3host
{
#if defined(__APPLE__)
    int microphonePermission(bool request);
#endif

    namespace
    {
#if defined(__APPLE__)
        constexpr auto api = paCoreAudio;
        constexpr auto backend = "CoreAudio";
        void requireAudio(PaError result)
        {
            if (result < 0)
                throw std::runtime_error(Pa_GetErrorText(result));
        }

#else
        constexpr auto backend = "ALSA (native)";
#endif

        std::string channels(int first, bool stereo)
        {
            if (! stereo)
                return "Mono " + std::to_string(first);
            return "Stereo " + std::to_string(first) + "-" + std::to_string(first + 1);
        }
    } // namespace

    NativeAudio::NativeAudio(Plugin& plugin, std::filesystem::path file)
        : plugin_(plugin), layout_(LiveLayout::current(plugin)), file_(std::move(file))
    {
        draft_.frames = SOUNDOR_STANDALONE_FRAMES;
        if (! plugin_.active() || ! layout_.supported())
            throw std::runtime_error("Expected an effect with mono or stereo main buses.");
    }

    NativeAudio::~NativeAudio()
    {
        stop();
#if defined(__APPLE__)
        if (initialized_)
            Pa_Terminate();
#endif
    }

    void NativeAudio::initialize()
    {
        try
        {
            refresh();
            if (file_.empty())
                return;
            const auto saved = readSettings(file_);
            if (const auto* settings = std::get_if<AudioSettings>(&saved))
            {
                draft_ = *settings;
                if (const auto* device = selected())
                {
                    if (device->unavailable.empty())
                        command_ = Command::start;
                }
                else
                    message_ = "Saved interface unavailable. Choose a device or refresh.";
            }
            else if (std::holds_alternative<Invalid>(saved))
                message_ = "Invalid saved routing. Choose the input and output again.";
        }
        catch (const std::exception& error)
        {
            message_ = error.what();
        }
    }

    void NativeAudio::refresh()
    {
        stop();
        devices_.clear();
#if defined(__APPLE__)
        if (initialized_)
        {
            initialized_ = false;
            requireAudio(Pa_Terminate());
        }
        requireAudio(Pa_Initialize());
        initialized_ = true;
        const int count = Pa_GetDeviceCount();
        requireAudio(count);
        for (int i = 0; i < count; ++i)
        {
            const auto* device = Pa_GetDeviceInfo(i);
            if (! device || device->maxInputChannels < 1 || device->maxOutputChannels < 2)
                continue;
            const auto* host = Pa_GetHostApiInfo(device->hostApi);
            if (! host || host->type != api)
                continue;
            devices_.push_back({ .index = i,
                                 .name = device->name,
                                 .inputs = std::min(device->maxInputChannels, maxAudioChannel),
                                 .outputs = std::min(device->maxOutputChannels, maxAudioChannel),
                                 .rate = device->defaultSampleRate,
                                 .label = device->name,
                                 .unavailable = {} });
        }
#else
        devices_ = alsaDevices();
#endif
        if (devices_.empty())
            message_ = "No interface with input and stereo output. Connect an interface and refresh.";
        else if (draft_.driver.empty())
        {
            const auto available = std::find_if(devices_.begin(), devices_.end(),
                                                [](const Device& device) { return device.unavailable.empty(); });
            draft_.driver = available == devices_.end() ? devices_.front().name : available->name;
        }
    }

    const NativeAudio::Device* NativeAudio::selected() const
    {
        const Device* found = nullptr;
        for (const auto& dev : devices_)
            if (dev.name == draft_.driver)
            {
                if (found)
                    return nullptr;
                found = &dev;
            }
        return found;
    }

    void NativeAudio::stop()
    {
#if defined(__APPLE__)
        if (stream_)
        {
            if (Pa_IsStreamActive(stream_) == 1)
                Pa_AbortStream(stream_);
            // The stream owns a pointer to this object until it closes.
            const auto error = Pa_CloseStream(stream_);
            if (error != paNoError)
            {
                std::fprintf(stderr, "Could not close audio safely: %s\n", Pa_GetErrorText(error));
                std::_Exit(1);
            }
            stream_ = nullptr;
        }
#else
        stream_.reset();
#endif
        silentTest_ = false;
        process_.reset();
        monitor_.inputPeak.store(0);
        monitor_.outputPeak.store(0);
        status_.clear();
    }

    void NativeAudio::start(bool silent)
    {
        const auto* device = selected();
        if (! device)
            throw std::runtime_error("Select a uniquely named interface.");
        if (! device->unavailable.empty())
            throw std::runtime_error(device->unavailable);
        const int lastInput = draft_.input + (draft_.stereoInput ? 1 : 0);
        if (lastInput > device->inputs || draft_.firstOutput >= device->outputs)
            throw std::runtime_error("Choose available input and output channels.");
        stop();
        active_ = draft_;
        silentTest_ = silent;
        Setup setup;
#if defined(__APPLE__)
        const double latency = static_cast<double>(active_.frames) / device->rate;
        PaStreamParameters in { device->index, std::max(lastInput, std::min(2, device->inputs)),
                                paFloat32 | paNonInterleaved, latency, nullptr };
        PaStreamParameters out { device->index, active_.firstOutput + 1, paFloat32 | paNonInterleaved, latency,
                                 nullptr };
        // Some USB interfaces only accept their full channel count.
        const auto open = [&]
        {
            PaStream* stream = nullptr;
            const auto result = Pa_OpenStream(&stream, &in, &out, device->rate,
                                              static_cast<unsigned long>(active_.frames), paNoFlag, callback, this);
            if (result == paNoError)
                stream_ = stream;
            return result;
        };
        auto result = open();
        if (result == paInvalidChannelCount && device->inputs <= 64 && device->outputs <= 64)
        {
            in.channelCount = device->inputs;
            out.channelCount = device->outputs;
            result = open();
        }
        requireAudio(result);
        const auto* info = Pa_GetStreamInfo(stream_);
        if (! info || info->sampleRate <= 0)
            throw std::runtime_error("The interface did not provide a sample rate.");
        setup.sampleRate = info->sampleRate;
        setup.blockSize = active_.frames;
        inputCount_ = static_cast<size_t>(in.channelCount);
        outputCount_ = static_cast<size_t>(out.channelCount);
        inputErrors_ = 0;
        outputErrors_ = 0;
#else
        stream_ = std::make_unique<AlsaStream>(*device, std::max(lastInput, std::min(2, device->inputs)),
                                               active_.firstOutput + 1, active_.frames, active_.alsaPeriods,
                                               active_.alsaRate);
        setup.sampleRate = stream_->rate;
        setup.blockSize = stream_->frames;
        inputCount_ = static_cast<size_t>(stream_->inputs);
        outputCount_ = static_cast<size_t>(stream_->outputs);
#endif
        if (! silentTest_)
        {
            layout_.configure(plugin_, setup, active_.stereoInput);
            process_ = std::make_unique<LiveProcess>(plugin_);
            render_ = { .capacity = static_cast<size_t>(setup.blockSize),
                        .monitor = &monitor_,
                        .stereoInput = active_.stereoInput };
        }
        blocks_ = 0;
        skipped_ = 0;
        lastBlocks_ = 0;
        saved_ = false;
        failed_ = false;
        progress_ = std::chrono::steady_clock::now();
        char status[240] {};
#if defined(__APPLE__)
        std::snprintf(status, sizeof status, "%.0f Hz / %d frames\nPlugin %d in / %d out\nReported I/O %.2f ms",
                      info->sampleRate, active_.frames, plugin_.mainInputChannels(), plugin_.mainOutputChannels(),
                      (info->inputLatency + info->outputLatency) * 1000);
        requireAudio(Pa_StartStream(stream_));
#else
        std::snprintf(status, sizeof status,
                      "%d Hz / %d frames per period\nBuffer: %lu in / %lu out\nPCM: %d in / %d out", stream_->rate,
                      stream_->frames, stream_->captureBuffer, stream_->buffer, stream_->inputs, stream_->outputs);
        if (silentTest_)
        {
            stream_->start(
                [this](const float* const*, float** out, size_t frames)
                {
                    for (size_t ch = 0; ch < outputCount_; ++ch)
                        std::fill_n(out[ch], frames, 0.0F);
                    blocks_.fetch_add(1, std::memory_order_relaxed);
                    return true;
                });
        }
        else
            stream_->start([this](const float* const* in, float** out, size_t frames)
                           { return processBlock(in, out, frames); });
#endif
        status_ = status;
    }

#if defined(__APPLE__)
    int NativeAudio::callback(const void* input, void* output, unsigned long frames, const PaStreamCallbackTimeInfo*,
                              PaStreamCallbackFlags flags, void* data) noexcept
    {
        auto& self = *static_cast<NativeAudio*>(data);
        if (flags & (paInputUnderflow | paInputOverflow))
            self.inputErrors_.fetch_add(1, std::memory_order_relaxed);
        if (flags & (paOutputUnderflow | paOutputOverflow))
            self.outputErrors_.fetch_add(1, std::memory_order_relaxed);
        auto* out = static_cast<float**>(output);
        const auto* in = static_cast<const float* const*>(input);
        return self.processBlock(in, out, frames) ? paContinue : paAbort;
    }
#endif

    bool NativeAudio::processBlock(const float* const* in, float** out, size_t frames) noexcept
    {
        const size_t first = static_cast<size_t>(active_.firstOutput - 1);
        if (out)
            for (size_t ch = 0; ch < outputCount_; ++ch)
                if ((ch < first || ch > first + 1) && out[ch])
                    std::fill_n(out[ch], frames, 0.0F);

        bool processed = false;
        const bool ok = renderGuarded(
            render_, { in, in ? inputCount_ : 0 }, static_cast<size_t>(active_.input - 1),
            { out ? out + first : nullptr, out ? 2U : 0U }, frames, 0UL, [] { return 0UL; },
            [&](InputChannels selected, std::span<float> left, std::span<float> right)
            {
                const std::unique_lock lock(plugin_.processing(), std::try_to_lock);
                if (! lock.owns_lock() || ! plugin_.active())
                    return ProcessStatus::busy;
                const std::array outputs { left.data(), right.data() };
                return process_->process(selected, outputs, frames) ? ProcessStatus::ok : ProcessStatus::failed;
            },
            processed);
        if (! ok)
        {
            failed_.store(true);
            return false;
        }
        if (processed)
            blocks_.fetch_add(1, std::memory_order_relaxed);
        else
            skipped_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    void NativeAudio::poll()
    {
        try
        {
            const auto action = std::exchange(command_, Command::none);
            if (action != Command::none)
            {
                message_.clear();
                if (action == Command::stop)
                    stop();
                else if (action == Command::refresh)
                    refresh();
                else
                {
#if defined(__APPLE__)
                    const int permission = microphonePermission(action == Command::start);
                    if (permission < 0)
                        throw std::runtime_error(
                            "Allow microphone access in System Settings > Privacy & Security, then retry.");
                    if (! permission)
                    {
                        command_ = Command::permission;
                        message_ = "Waiting for microphone access...";
                        return;
                    }
#endif
                    start(action == Command::test);
                }
            }
            if (! stream_)
                return;
            const unsigned blocks = blocks_.load();
            const auto now = std::chrono::steady_clock::now();
            if (failed_)
                throw std::runtime_error("The plug-in stopped processing audio.");
#if defined(__APPLE__)
            if (Pa_IsStreamActive(stream_) != 1)
                throw std::runtime_error("Stream stopped. Check the interface and try again.");
#else
            stream_->check();
            // A processed block alone does not mean playback has started.
            if (! stream_->running)
            {
                if (now - progress_ > std::chrono::seconds(3))
                    throw std::runtime_error("ALSA startup timed out. Check the interface and refresh.");
                return;
            }
#endif
            if (blocks != lastBlocks_)
            {
                lastBlocks_ = blocks;
                progress_ = now;
                if (silentTest_)
                    return;
                confirmed_ = true;
                if (! saved_)
                {
                    saved_ = true;
                    if (! file_.empty())
                        try
                        {
                            saveSettings(file_, active_);
                        }
                        catch (const std::exception& error)
                        {
                            message_ = "Could not save routing: " + std::string(error.what());
                        }
                }
            }
            else if (now - progress_ > std::chrono::seconds(3))
                throw std::runtime_error("No audio received. Stop other audio hosts or refresh the device list.");
        }
        catch (const std::exception& error)
        {
            stop();
            message_ = error.what();
        }
    }

    void NativeAudio::drawMonitor(float scale)
    {
        if (! SOUNDOR_STANDALONE_TOOLBAR)
            return;
        const bool muted = monitor_.muted.load();
        if (ImGui::Button(muted ? "Unmute" : "Mute", ImVec2(68 * scale, 32 * scale)))
            monitor_.muted.store(! muted);
        ImGui::SameLine();
        int volume = monitor_.volume.load();
        ImGui::SetNextItemWidth(110 * scale);
        if (ImGui::SliderInt("##monitor", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp))
            monitor_.volume.store(volume);
        ImGui::SetItemTooltip("Output volume");
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(silentTest_        ? "Testing I/O"
                               : stream_          ? "Live"
                               : message_.empty() ? "Stopped"
                                                  : "Check audio");
        ImGui::SameLine();
    }

    void NativeAudio::drawDevices()
    {
        ImGui::TextUnformatted(backend);
        ImGui::Spacing();
        ImGui::TextUnformatted("Audio interface");
        const auto* current = selected();
        const auto* preview = current                 ? current->label.c_str()
                              : draft_.driver.empty() ? "Select interface"
                                                      : draft_.driver.c_str();
        if (picker_.begin("##device", preview))
        {
            for (const auto& device : devices_)
            {
                ImGui::PushID(device.index);
                if (picker_.item(device.label.c_str(), device.name == draft_.driver) && device.name != draft_.driver)
                {
                    draft_.driver = device.name;
                    draft_.input = 1;
                    draft_.stereoInput = false;
                    draft_.firstOutput = 1;
#if defined(__linux__)
                    draft_.alsaRate = 0;
#endif
                }
                ImGui::PopID();
            }
            picker_.end();
        }
        const auto* device = selected();
        if (device && ! device->unavailable.empty())
            ImGui::TextWrapped("%s", device->unavailable.c_str());
        else if (device)
        {
            ImGui::TextUnformatted("Input");
            if (picker_.begin("##in", channels(draft_.input, draft_.stereoInput).c_str()))
            {
                for (const bool pair : { false, true })
                    for (int i = 1; i + (pair ? 1 : 0) <= device->inputs; i += pair ? 2 : 1)
                        if (picker_.item(channels(i, pair).c_str(), draft_.input == i && draft_.stereoInput == pair))
                        {
                            draft_.input = i;
                            draft_.stereoInput = pair;
                        }
                picker_.end();
            }
            ImGui::TextUnformatted("Output");
            if (picker_.begin("##out", channels(draft_.firstOutput, true).c_str()))
            {
                for (int i = 1; i < device->outputs; i += 2)
                    if (picker_.item(channels(i, true).c_str(), draft_.firstOutput == i))
                        draft_.firstOutput = i;
                picker_.end();
            }
#if defined(__linux__)
            ImGui::TextUnformatted("Sample rate");
            const auto automatic = "Auto (" + std::to_string(device->rates.front()) + " Hz)";
            const auto rateLabel = draft_.alsaRate == 0 ? automatic : std::to_string(draft_.alsaRate) + " Hz";
            if (picker_.begin("##sampleRate", rateLabel.c_str()))
            {
                if (picker_.item(automatic.c_str(), draft_.alsaRate == 0))
                    draft_.alsaRate = 0;
                for (int rate : device->rates)
                    if (picker_.item((std::to_string(rate) + " Hz").c_str(), draft_.alsaRate == rate))
                        draft_.alsaRate = rate;
                picker_.end();
            }
#endif
            ImGui::TextUnformatted("Buffer (frames)");
            if (picker_.begin("##buffer", std::to_string(draft_.frames).c_str()))
            {
                for (int frames : { 32, 64, 96, 128, 192, 256, 512, 1024 })
                    if (picker_.item(std::to_string(frames).c_str(), draft_.frames == frames))
                        draft_.frames = frames;
                picker_.end();
            }
#if defined(__linux__)
            ImGui::TextUnformatted("ALSA periods (requested)");
            int index = draft_.alsaPeriods - 2;
            constexpr const char* choices[] { "2 - Lowest latency", "3 - Balanced", "4 - More buffering" };
            if (ImGui::Combo("##periods", &index, choices, 3))
                draft_.alsaPeriods = index + 2;
#endif
        }
        ImGui::Spacing();
        ImGui::BeginDisabled(! device || ! device->unavailable.empty() || command_ == Command::permission);
        if (ImGui::Button(stream_ && ! silentTest_ ? "Apply" : "Start audio"))
            command_ = Command::start;
#if defined(__linux__)
        if (! silentTest_)
        {
            ImGui::SameLine();
            if (ImGui::Button("Test I/O"))
                testDevice();
            ImGui::SetItemTooltip(
                "Restart with these settings. Read input and send silence without running the effect.");
        }
#endif
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (stream_)
        {
            if (ImGui::Button("Stop"))
                command_ = Command::stop;
        }
        else if (ImGui::Button("Refresh"))
            command_ = Command::refresh;
        if (! message_.empty())
            ImGui::TextWrapped("%s", message_.c_str());
        if (stream_)
        {
            ImGui::Separator();
            ImGui::TextWrapped("%s", active_.driver.c_str());
            ImGui::TextUnformatted(status_.c_str());
#if defined(__APPLE__)
            ImGui::Text("Buffer errors: %u in / %u out", inputErrors_.load(), outputErrors_.load());
            ImGui::Text("Audio load: %.0f%%", Pa_GetStreamCpuLoad(stream_) * 100);
#else
            if (silentTest_)
                ImGui::TextUnformatted("Silent I/O test (no effect)");
            ImGui::TextUnformatted(stream_->linked ? "Linked duplex" : "Unlinked duplex");
            ImGui::Text("Buffer errors: %u in / %u out", stream_->inputErrors.load(), stream_->outputErrors.load());
            ImGui::Text("Audio load: %.0f%%", static_cast<double>(stream_->load.load()) * 100);
            if (const int priority = stream_->realtimePriority.load())
                ImGui::Text("Real-time scheduling (priority %d)", priority);
            else
                ImGui::TextUnformatted("Normal scheduling");
            ImGui::Text("Playback priming: %lu frames", stream_->primedFrames.load());
            ImGui::Text("Peak render: %.2f / %.2f ms", static_cast<double>(stream_->peakRenderMs.load()),
                        1000.0 * stream_->frames / stream_->rate);
            ImGui::Text("Over budget: %u blocks", stream_->overBudget.load());
            ImGui::Text("Peak I/O: %.2f in / %.2f out ms", static_cast<double>(stream_->peakReadMs.load()),
                        static_cast<double>(stream_->peakWriteMs.load()));
            ImGui::SetItemTooltip("Longest capture and playback transfers, including waits. Excludes startup blocks.");
            if (silentTest_)
                return;
#endif
            ImGui::Text("Skipped blocks: %u", skipped_.load());
            ImGui::TextUnformatted("Input");
            ImGui::ProgressBar(monitor_.inputPeak.exchange(0), ImVec2(-1, 8), "");
            ImGui::TextUnformatted("Output");
            ImGui::ProgressBar(monitor_.outputPeak.exchange(0), ImVec2(-1, 8), "");
        }
    }

    // Exercise the live processing path without opening a device or reading preferences.
    void NativeAudio::check()
    {
        constexpr size_t frames = 64;
        std::array<float, frames> silence {}, left {}, right {}, extra {};
        const std::array inputs { silence.data(), silence.data() };
        std::array outputs { extra.data(), extra.data(), left.data(), right.data() };
        inputCount_ = inputs.size();
        outputCount_ = outputs.size();
        active_.firstOutput = 3;
        for (bool stereo : { false, true, false })
        {
            active_.input = stereo ? 1 : 2;
            render_ = { .capacity = frames, .monitor = &monitor_, .stereoInput = stereo };
            Setup setup;
            setup.blockSize = frames;
            layout_.configure(plugin_, setup, stereo);
            process_ = std::make_unique<LiveProcess>(plugin_);
            extra.fill(1);
#if defined(__APPLE__)
            const auto flags = stereo ? paInputOverflow | paOutputUnderflow : paNoFlag;
            const bool ok = callback(inputs.data(), outputs.data(), frames, nullptr, flags, this) == paContinue;
#else
            const bool ok = processBlock(inputs.data(), outputs.data(), frames);
#endif
            if (! ok || extra[0] != 0)
                throw std::runtime_error("Offline routing check failed");
        }
#if defined(__APPLE__)
        if (inputErrors_ != 1 || outputErrors_ != 1)
            throw std::runtime_error("Incorrect callback error counts");
#endif
        if (blocks_ != 3 || skipped_ != 0)
            throw std::runtime_error("Plugin did not process the test blocks");
        std::printf("%s: checked mono and stereo input routing\n", backend);
    }
} // namespace soundor::vst3host
