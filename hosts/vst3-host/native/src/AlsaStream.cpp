#include "AlsaStream.h"

#include <alsa/asoundlib.h>
#include <pthread.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <thread>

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

    std::vector<AlsaDevice> alsaDevices()
    {
        std::vector<AlsaDevice> devices;
        void** hints = nullptr;
        require(snd_device_name_hint(-1, "pcm", &hints), "List ALSA devices");
        const std::unique_ptr<void*, decltype(&snd_device_name_free_hint)> guard(hints, snd_device_name_free_hint);
        snd_pcm_hw_params_t *in, *out;
        snd_pcm_hw_params_alloca(&in);
        snd_pcm_hw_params_alloca(&out);
        for (auto** hint = hints; hint && *hint; ++hint)
        {
            const std::unique_ptr<char, decltype(&std::free)> name(snd_device_name_get_hint(*hint, "NAME"), std::free);
            if (! name || ! *name || std::strcmp(name.get(), "null") == 0)
                continue;
            const std::string id(name.get());
            if (std::any_of(devices.begin(), devices.end(), [&](const auto& device) { return device.name == id; }))
                continue;
            try
            {
                auto input = openPcm(id, SND_PCM_STREAM_CAPTURE);
                auto output = openPcm(id, SND_PCM_STREAM_PLAYBACK);
                constrain(input.get(), in);
                constrain(output.get(), out);
                const int inputs = maxChannels(in);
                const int outputs = maxChannels(out);
                if (inputs < 1 || outputs < 2)
                    continue;
                for (unsigned rate : { 48000U, 44100U, 96000U, 88200U, 192000U, 176400U, 32000U })
                    if (snd_pcm_hw_params_test_rate(input.get(), in, rate, 0) == 0
                        && snd_pcm_hw_params_test_rate(output.get(), out, rate, 0) == 0)
                    {
                        devices.push_back(
                            { static_cast<int>(devices.size()), id, inputs, outputs, static_cast<int>(rate) });
                        break;
                    }
            }
            catch (const std::runtime_error&)
            {
                // ALSA lists busy devices and one-way PCMs as well as duplex ones.
            }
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

        int prime() noexcept
        {
            int result = snd_pcm_prepare(input.handle.get());
            if (result < 0)
                return result;
            if (! owner.linked && (result = snd_pcm_prepare(output.handle.get())) < 0)
                return result;
            std::fill(output.data.begin(), output.data.end(), 0);
            const size_t frames = static_cast<size_t>(owner.frames);
            // Capture takes one period before the first block can be rendered.
            // Leave at least one more queued while the effect processes it.
            size_t remaining = std::max(2 * frames, owner.buffer - frames);
            while (remaining > 0)
            {
                const auto part = std::min(remaining, frames);
                if ((result = transfer(output, part)) < 0)
                    return result;
                remaining -= part;
            }
            if ((result = snd_pcm_start(input.handle.get())) < 0)
                return result;
            return owner.linked ? 0 : snd_pcm_start(output.handle.get());
        }

        void run() noexcept
        {
            using Clock = std::chrono::steady_clock;
            sched_param priority {};
            priority.sched_priority = 1;
            owner.realtime = pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority) == 0;
            const auto frames = static_cast<size_t>(owner.frames);
            int failures = 0;
            int result = prime();
            while (result >= 0 && ! stopping.load(std::memory_order_relaxed))
            {
                result = transfer(input, frames);
                const bool reading = result < 0;
                if (! reading)
                {
                    const auto start = Clock::now();
                    input.convert(frames, true);
                    if (! process(input.planes.data(), output.planes.data(), frames))
                    {
                        result = -EIO;
                        break;
                    }
                    output.convert(frames, false);
                    const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
                    const auto fraction = static_cast<float>(elapsed * owner.rate / owner.frames);
                    owner.load.store(0.9F * owner.load.load(std::memory_order_relaxed) + 0.1F * fraction,
                                     std::memory_order_relaxed);
                    result = transfer(output, frames);
                }
                if (result == -EPIPE || result == -ESTRPIPE)
                {
                    // A linked xrun can stop both PCMs. Count the failing call
                    // once and reset the pair without recreating the plug-in.
                    (reading ? owner.inputErrors : owner.outputErrors).fetch_add(1, std::memory_order_relaxed);
                    if (++failures > 8)
                        break;
                    drop();
                    result = prime();
                }
                else if (result == 0)
                    failures = 0;
            }
            drop();
            if (! stopping)
                error = result;
        }
    };

    AlsaStream::AlsaStream(const AlsaDevice& device, int minInputs, int minOutputs, int requested, int periods)
        : rate(device.rate), frames(requested), state_(std::make_unique<State>(*this, device.name))
    {
        state_->input.configure(*this, minInputs, periods, true);
        state_->output.configure(*this, minOutputs, periods, false);
        inputs = state_->input.channels;
        outputs = state_->output.channels;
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
        require(state_->error.load(), "ALSA stream stopped");
    }
} // namespace soundor::vst3host
