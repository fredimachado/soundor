#include "AlsaStream.h"

#include <SDL3/SDL_system.h>
#include <SDL3/SDL_thread.h>
#include <alsa/asoundlib.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <utility>

namespace soundor::vst3host
{
    namespace
    {
        void require(int result, const char* operation)
        {
            if (result < 0)
                throw std::runtime_error(std::string(operation) + ": " + snd_strerror(result));
        }

        using Handle = std::unique_ptr<snd_pcm_t, decltype(&snd_pcm_close)>;
        Handle openPcm(const std::string& name, snd_pcm_stream_t direction)
        {
            snd_pcm_t* pcm = nullptr;
            require(snd_pcm_open(&pcm, name.c_str(), direction, SND_PCM_NONBLOCK), "Open ALSA device");
            return Handle(pcm, snd_pcm_close);
        }

        // The same PCM must accept both directions at one rate. In particular,
        // don't advertise the effectively unlimited channels of a software plug.
        int maxChannels(snd_pcm_hw_params_t* params)
        {
            unsigned channels = 0;
            require(snd_pcm_hw_params_get_channels_max(params, &channels), "Query channels");
            return channels > 1024 ? 2 : static_cast<int>(channels);
        }

        constexpr std::array formats { SND_PCM_FORMAT_FLOAT_LE, SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE,
                                       SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S16_LE };

        void constrain(snd_pcm_t* pcm, snd_pcm_hw_params_t* params)
        {
            require(snd_pcm_hw_params_any(pcm, params), "Query ALSA device");
            require(snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED), "Interleaved PCM");
        }

        // Keep native integer hardware on hw: without an intermediate mixer.
        // The live processor always sees planar floats, including on packed USB PCM.
        struct Pcm
        {
            Handle handle;
            snd_pcm_format_t format = SND_PCM_FORMAT_UNKNOWN;
            int channels = 0;
            int bits = 0;
            size_t bytes = 0;
            std::vector<unsigned char> data;
            std::vector<float> samples;
            std::vector<float*> planes;

            Pcm(const std::string& name, snd_pcm_stream_t direction) : handle(openPcm(name, direction)) {}

            void configure(AlsaStream& stream, int requested, int periods, bool capture)
            {
                auto* pcm = handle.get();
                snd_pcm_hw_params_t* hw;
                snd_pcm_hw_params_alloca(&hw);
                constrain(pcm, hw);
                require(snd_pcm_hw_params_set_rate(pcm, hw, static_cast<unsigned>(stream.rate), 0), "Set sample rate");
                unsigned count = static_cast<unsigned>(requested);
                require(snd_pcm_hw_params_set_channels_near(pcm, hw, &count), "Set channel count");
                if (count < static_cast<unsigned>(requested) || count > 1024)
                    throw std::runtime_error("The device cannot open the selected channels.");
                channels = static_cast<int>(count);
                for (auto candidate : formats)
                    if (snd_pcm_hw_params_test_format(pcm, hw, candidate) == 0)
                    {
                        format = candidate;
                        break;
                    }
                if (format == SND_PCM_FORMAT_UNKNOWN)
                    throw std::runtime_error("Unsupported PCM format. Try the plughw device.");
                require(snd_pcm_hw_params_set_format(pcm, hw, format), "Set PCM format");
                auto period = static_cast<snd_pcm_uframes_t>(stream.frames);
                if (capture)
                    require(snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr), "Set capture period");
                else
                    require(snd_pcm_hw_params_set_period_size(pcm, hw, period, 0), "Match playback period");
                auto buffer = period * static_cast<unsigned>(periods);
                require(snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer), "Set ALSA buffer");
                require(snd_pcm_hw_params(pcm, hw), "Configure ALSA device");
                require(snd_pcm_get_params(pcm, &buffer, &period), "Read ALSA timing");
                if (period < 16 || period > 16384 || buffer < 2 * period || buffer > 64 * period)
                    throw std::runtime_error("Unsupported ALSA period or buffer size.");
                if (! capture && period != static_cast<unsigned>(stream.frames))
                    throw std::runtime_error("Input and output period sizes differ.");
                stream.frames = static_cast<int>(period);
                if (capture)
                    stream.captureBuffer = buffer;
                else
                    stream.buffer = buffer;

                // Both streams are started explicitly after playback is primed.
                snd_pcm_sw_params_t* sw;
                snd_pcm_sw_params_alloca(&sw);
                require(snd_pcm_sw_params_current(pcm, sw), "Read ALSA software parameters");
                snd_pcm_uframes_t boundary = 0;
                require(snd_pcm_sw_params_get_boundary(sw, &boundary), "Read ALSA boundary");
                require(snd_pcm_sw_params_set_start_threshold(pcm, sw, boundary), "Set manual start");
                require(snd_pcm_sw_params_set_stop_threshold(pcm, sw, buffer), "Set xrun threshold");
                require(snd_pcm_sw_params_set_avail_min(pcm, sw, period), "Set ALSA wakeup");
                require(snd_pcm_sw_params(pcm, sw), "Apply ALSA software parameters");

                bits = snd_pcm_format_width(format);
                bytes = static_cast<size_t>(snd_pcm_format_physical_width(format)) / 8;
                data.resize(period * count * bytes);
                samples.resize(period * count);
                for (unsigned i = 0; i < count; ++i)
                    planes.push_back(samples.data() + i * period);
            }

            void convert(size_t frames, bool capture) noexcept
            {
                const float scale = static_cast<float>(1U << (bits - 1));
                auto* raw = data.data();
                for (size_t frame = 0; frame < frames; ++frame)
                    for (float* plane : planes)
                    {
                        float& sample = plane[frame];
                        if (format == SND_PCM_FORMAT_FLOAT_LE)
                        {
                            if (capture)
                                std::memcpy(&sample, raw, sizeof sample);
                            else
                                std::memcpy(raw, &sample, sizeof sample);
                        }
                        else if (capture)
                        {
                            // Sign-extend from the significant bits, including
                            // low-aligned 24-bit samples in a 32-bit container.
                            uint32_t word = 0;
                            std::memcpy(&word, raw, bytes);
                            const auto signedWord = static_cast<int32_t>(word << (32 - bits));
                            sample = static_cast<float>(signedWord) / 2147483648.0F;
                        }
                        else
                        {
                            const double value = std::isfinite(sample) ? sample : 0.0;
                            const auto word =
                                static_cast<int32_t>(std::clamp(value * scale, -double(scale), double(scale) - 1));
                            std::memcpy(raw, &word, bytes);
                        }
                        raw += bytes;
                    }
            }
        };
    } // namespace

    int AlsaDevice::resolveRate(int requested) const
    {
        if (rates.empty())
            throw std::runtime_error("No supported duplex sample rate.");
        if (requested == 0)
            return rates.front();
        if (std::find(rates.begin(), rates.end(), requested) == rates.end())
            throw std::runtime_error("Selected sample rate is unavailable. Choose Auto or another rate.");
        return requested;
    }

    std::vector<AlsaDevice> alsaDevices()
    {
        std::vector<AlsaDevice> devices;
        const auto add = [&](const std::string& id, const std::string& title, bool hardware)
        {
            if (std::any_of(devices.begin(), devices.end(), [&](const auto& device) { return device.name == id; }))
                return;
            AlsaDevice device { static_cast<int>(devices.size()),
                                id,
                                0,
                                0,
                                {},
                                title.empty() || title == id ? id : title + " (" + id + ")",
                                {} };
            try
            {
                auto input = openPcm(id, SND_PCM_STREAM_CAPTURE);
                auto output = openPcm(id, SND_PCM_STREAM_PLAYBACK);
                snd_pcm_hw_params_t *in, *out;
                snd_pcm_hw_params_alloca(&in);
                snd_pcm_hw_params_alloca(&out);
                constrain(input.get(), in);
                constrain(output.get(), out);
                device.inputs = maxChannels(in);
                device.outputs = maxChannels(out);
                if (device.inputs < 1 || device.outputs < 2)
                    return;
                for (unsigned rate : { 44100U, 48000U, 96000U, 88200U, 192000U, 176400U, 32000U })
                    if (snd_pcm_hw_params_test_rate(input.get(), in, rate, 0) == 0
                        && snd_pcm_hw_params_test_rate(output.get(), out, rate, 0) == 0)
                        device.rates.push_back(static_cast<int>(rate));
                if (device.rates.empty())
                    throw std::runtime_error("No supported duplex sample rate.");
            }
            catch (const std::runtime_error& error)
            {
                if (! hardware)
                    return;
                device.unavailable = std::string(error.what()) + ". Close other audio apps and refresh.";
                device.label += " [unavailable]";
            }
            devices.push_back(std::move(device));
        };

        // Hardware is not guaranteed to have a name hint. Enumerate controls
        // independently so that an exclusive open elsewhere cannot hide a card.
        snd_ctl_card_info_t* info;
        snd_ctl_card_info_alloca(&info);
        snd_pcm_info_t* pcm;
        snd_pcm_info_alloca(&pcm);
        int card = -1;
        while (snd_card_next(&card) >= 0 && card >= 0)
        {
            snd_ctl_t* raw = nullptr;
            const std::string ctl = "hw:" + std::to_string(card);
            if (snd_ctl_open(&raw, ctl.c_str(), SND_CTL_NONBLOCK) < 0)
                continue;
            const std::unique_ptr<snd_ctl_t, decltype(&snd_ctl_close)> handle(raw, snd_ctl_close);
            if (snd_ctl_card_info(raw, info) < 0)
                continue;
            int number = -1;
            while (snd_ctl_pcm_next_device(raw, &number) >= 0 && number >= 0)
            {
                snd_pcm_info_set_device(pcm, static_cast<unsigned>(number));
                snd_pcm_info_set_subdevice(pcm, 0);
                snd_pcm_info_set_stream(pcm, SND_PCM_STREAM_CAPTURE);
                if (snd_ctl_pcm_info(raw, pcm) < 0)
                    continue;
                snd_pcm_info_set_stream(pcm, SND_PCM_STREAM_PLAYBACK);
                if (snd_ctl_pcm_info(raw, pcm) < 0)
                    continue;
                const std::string id =
                    std::string("hw:CARD=") + snd_ctl_card_info_get_id(info) + ",DEV=" + std::to_string(number);
                add(id, snd_ctl_card_info_get_name(info), true);
            }
        }

        // Keep configured and software PCMs available after the physical cards.
        void** hints = nullptr;
        if (snd_device_name_hint(-1, "pcm", &hints) < 0)
            return devices;
        const std::unique_ptr<void*, decltype(&snd_device_name_free_hint)> guard(hints, snd_device_name_free_hint);
        for (auto** hint = hints; hint && *hint; ++hint)
        {
            using Text = std::unique_ptr<char, decltype(&std::free)>;
            const Text name(snd_device_name_get_hint(*hint, "NAME"), std::free);
            if (! name || ! *name || std::strcmp(name.get(), "null") == 0)
                continue;
            const Text description(snd_device_name_get_hint(*hint, "DESC"), std::free);
            std::string title = description ? description.get() : "";
            title = title.substr(0, title.find('\n'));
            add(name.get(), title, false);
        }
        return devices;
    }

    struct AlsaStream::State
    {
        AlsaStream& owner;
        Pcm input, output;
        Process process;
        std::atomic<bool> stopping { false };
        std::atomic<int> error { 0 };
        std::thread thread;

        State(AlsaStream& stream, const std::string& id)
            : owner(stream), input(id, SND_PCM_STREAM_CAPTURE), output(id, SND_PCM_STREAM_PLAYBACK)
        {
        }

        // Non-blocking PCM handles plus a bounded wait keep shutdown joinable
        // even if a disconnected interface never wakes us again.
        int transfer(Pcm& side, size_t frames) noexcept
        {
            auto* pcm = side.handle.get();
            // USB packets need not line up with a DSP period. Consuming a
            // short prefix now can make poll wait for another full period
            // (avail_min) when only the tail was missing.
            while (! stopping.load(std::memory_order_relaxed))
            {
                const auto available = snd_pcm_avail_update(pcm);
                if (available == -EINTR)
                    continue;
                if (available < 0 && available != -EAGAIN)
                    return static_cast<int>(available);
                if (available >= static_cast<snd_pcm_sframes_t>(frames))
                    break;
                const int ready = snd_pcm_wait(pcm, 25);
                if (ready < 0 && ready != -EINTR)
                    return ready;
            }
            size_t done = 0;
            while (done < frames && ! stopping.load(std::memory_order_relaxed))
            {
                auto* samples = side.data.data() + done * side.bytes * static_cast<size_t>(side.channels);
                const auto result = &side == &input ? snd_pcm_readi(pcm, samples, frames - done)
                                                    : snd_pcm_writei(pcm, samples, frames - done);
                if (result > 0)
                    done += static_cast<size_t>(result);
                else if (result == 0 || result == -EAGAIN)
                {
                    const int ready = snd_pcm_wait(pcm, 25);
                    if (ready < 0 && ready != -EINTR)
                        return ready;
                }
                else if (result != -EINTR)
                    return static_cast<int>(result);
            }
            return done == frames ? 0 : -ECANCELED;
        }

        void drop() noexcept
        {
            snd_pcm_drop(input.handle.get());
            if (! owner.linked)
                snd_pcm_drop(output.handle.get());
        }

        // Only the worker writes this. A terminal error publishes it to check().
        const char* operation = "prepare capture";
        bool capturing = false;

        int prime(bool full) noexcept
        {
            capturing = true;
            operation = "prepare capture";
            int result = snd_pcm_prepare(input.handle.get());
            if (result < 0)
                return result;
            capturing = false;
            operation = "prepare playback";
            if (! owner.linked && (result = snd_pcm_prepare(output.handle.get())) < 0)
                return result;
            std::fill(output.data.begin(), output.data.end(), 0);
            const size_t frames = static_cast<size_t>(owner.frames);
            // A linked pair starts together. For independent PCMs reserve the
            // last period for the first rendered input before starting output.
            size_t remaining = full ? owner.buffer : std::max(2 * frames, owner.buffer - frames);
            owner.primedFrames = remaining;
            if (! owner.linked)
                remaining -= frames;
            operation = "prime playback";
            while (remaining > 0)
            {
                const auto part = std::min(remaining, frames);
                if ((result = transfer(output, part)) < 0)
                    return result;
                remaining -= part;
            }
            capturing = true;
            operation = owner.linked ? "start linked duplex" : "start capture";
            return snd_pcm_start(input.handle.get());
        }

        // Only this worker writes the high-water marks. No locks or logging
        // in the audio path. Wall time includes preemption during each phase.
        static void peak(std::atomic<float>& maximum, std::chrono::steady_clock::duration span) noexcept
        {
            const auto ms = std::chrono::duration<float, std::milli>(span).count();
            if (ms > maximum.load(std::memory_order_relaxed))
                maximum.store(ms, std::memory_order_relaxed);
        }

        int block(bool first) noexcept
        {
            using Clock = std::chrono::steady_clock;
            const auto frames = static_cast<size_t>(owner.frames);
            operation = "read capture";
            capturing = true;
            const auto read = Clock::now();
            int result = transfer(input, frames);
            const auto start = Clock::now();
            if (! first)
                peak(owner.peakReadMs, start - read);
            if (result < 0)
                return result;
            operation = "process plug-in";
            input.convert(frames, true);
            if (! process(input.planes.data(), output.planes.data(), frames))
                return -EIO;
            output.convert(frames, false);
            const auto rendered = Clock::now();
            peak(owner.peakRenderMs, rendered - start);
            const auto elapsed = std::chrono::duration<double>(rendered - start).count();
            if (elapsed * owner.rate > owner.frames)
                owner.overBudget.fetch_add(1, std::memory_order_relaxed);
            const auto fraction = static_cast<float>(elapsed * owner.rate / owner.frames);
            owner.load.store(0.9F * owner.load.load(std::memory_order_relaxed) + 0.1F * fraction,
                             std::memory_order_relaxed);
            capturing = false;
            operation = "write playback";
            result = transfer(output, frames);
            if (! first)
                peak(owner.peakWriteMs, Clock::now() - rendered);
            if (result < 0 || ! first || owner.linked)
                return result;
            operation = "start playback";
            return snd_pcm_start(output.handle.get());
        }

        void run() noexcept
        {
            sched_param priority {};
            priority.sched_priority = 1;
            // Keep all broker calls before the first PCM start. Desktop users
            // often have RealtimeKit but no direct real-time scheduling grant.
            if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority) != 0)
                // SDL learns the broker's ceiling on first use. Request the
                // same ceiling on Apply instead of a fraction of the cached value.
                SDL_SetLinuxThreadPriorityAndPolicy(gettid(), SDL_THREAD_PRIORITY_TIME_CRITICAL, SCHED_RR);
            const int policy = sched_getscheduler(0) & ~SCHED_RESET_ON_FORK;
            if ((policy == SCHED_FIFO || policy == SCHED_RR) && sched_getparam(0, &priority) == 0)
                owner.realtimePriority = priority.sched_priority;
            bool extraPlayback = false;
            unsigned failures = 0;
            int result = 0;
            while (! stopping.load(std::memory_order_relaxed))
            {
                // A USB stream can overrun even during prepare/start. Keep
                // those errors inside the same bounded recovery as normal I/O.
                result = prime(extraPlayback || failures >= 2);
                unsigned good = 0;
                while (result >= 0 && ! stopping.load(std::memory_order_relaxed))
                {
                    result = block(good == 0);
                    if (result >= 0 && good < 8)
                    {
                        ++good;
                        if (good == 8)
                        {
                            failures = 0;
                            owner.running = true;
                        }
                    }
                }
                drop();
                if (stopping || (result != -EPIPE && result != -ESTRPIPE))
                    break;
                (capturing ? owner.inputErrors : owner.outputErrors).fetch_add(1, std::memory_order_relaxed);
                // A single late wakeup during an otherwise healthy stream
                // used to reset to the same short queue on every restart.
                // Use the remaining playback period until the next Apply.
                if (result == -EPIPE && ! capturing && owner.running)
                    extraPlayback = true;
                if (++failures > 8)
                    break;
                if (good < 8 && owner.linked && snd_pcm_unlink(input.handle.get()) == 0)
                    owner.linked = false;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            if (! stopping)
                error.store(result, std::memory_order_release);
        }
    };

    AlsaStream::AlsaStream(const AlsaDevice& device, int minInputs, int minOutputs, int requested, int periods,
                           int requestedRate)
        : rate(device.resolveRate(requestedRate)),
          frames(requested),
          state_(std::make_unique<State>(*this, device.name))
    {
        state_->input.configure(*this, minInputs, periods, true);
        state_->output.configure(*this, minOutputs, periods, false);
        inputs = state_->input.channels;
        outputs = state_->output.channels;
        // hw_params prepares the PCMs and can already arm USB endpoints.
        // Keep them stopped while the effect is being configured. The worker
        // prepares them again immediately before priming playback.
        state_->drop();
        linked = snd_pcm_link(state_->input.handle.get(), state_->output.handle.get()) == 0;
    }

    AlsaStream::~AlsaStream()
    {
        state_->stopping = true;
        if (state_->thread.joinable())
            state_->thread.join();
        if (linked)
            snd_pcm_unlink(state_->input.handle.get());
    }

    void AlsaStream::start(Process process)
    {
        if (state_->thread.joinable() || ! process)
            throw std::logic_error("Invalid ALSA stream start");
        state_->process = std::move(process);
        state_->thread = std::thread(&State::run, state_.get());
    }

    void AlsaStream::check() const
    {
        const int error = state_->error.load(std::memory_order_acquire);
        if (error < 0)
            throw std::runtime_error(std::string("ALSA: ") + state_->operation + ": " + snd_strerror(error) + " ("
                                     + std::to_string(frames) + " frames, " + std::to_string(inputErrors.load())
                                     + " in / " + std::to_string(outputErrors.load()) + " out errors)");
    }
} // namespace soundor::vst3host
