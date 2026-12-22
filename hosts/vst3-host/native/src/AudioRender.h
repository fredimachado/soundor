// Shared callback processing and monitor controls for standalone audio.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <span>

namespace soundor::vst3host
{
    enum class ProcessStatus
    {
        ok,
        busy,
        failed,
    };

    inline constexpr int defaultMonitorPercent = 55;

    // One writer (the callback) and one reader (the toolbar). Controls live
    // across stream changes. They are independent of the shutdown mute.
    struct AudioMonitor
    {
        static_assert(std::atomic<float>::is_always_lock_free && std::atomic<int>::is_always_lock_free
                      && std::atomic<bool>::is_always_lock_free);
        std::atomic<int> volume { defaultMonitorPercent };
        std::atomic<bool> muted { false };
        std::atomic<float> inputPeak { 0 };
        std::atomic<float> outputPeak { 0 };

        static void publish(std::atomic<float>& peak, float sample) noexcept
        {
            // Only the UI can change the peak between load and store, and
            // only to consume it and reset it to zero.
            if (sample > peak.load(std::memory_order_relaxed))
                peak.store(sample, std::memory_order_relaxed);
        }
    };

    struct Render
    {
        size_t capacity = 0;
        float gain {};
        AudioMonitor* monitor = nullptr;
        bool stereoInput = false;
    };

    using InputChannels = std::span<const float* const>;

    inline constexpr float monitorTargetGain = defaultMonitorPercent / 100.0F;
    inline constexpr float monitorGainStep = 1.0F / 480.0F;

    /** Real-time-safe audio callback render helper. Clears every valid output
        first, validates pointers and frame count, runs `process` on the
        selected input channels, applies monitor gain and a finite clamp,
        and catches all exceptions. Returns false on fatal error (invalid
        buffers, oversized block, process failure, or exception). */
    template <class Process>
    bool render(Render& state, InputChannels inputs, size_t input, std::span<float*> outputs, size_t frames,
                Process&& process) noexcept
    {
        auto clearAllOutputs = [&]() noexcept
        {
            if (frames == 0)
                return;
            for (float* channel : outputs)
            {
                if (channel != nullptr)
                    std::fill_n(channel, frames, 0.0F);
            }
        };

        clearAllOutputs();

        if (frames == 0 || frames > state.capacity || input >= inputs.size() || inputs[input] == nullptr
            || (state.stereoInput && (input + 1 >= inputs.size() || inputs[input + 1] == nullptr)) || outputs.size() < 2
            || outputs[0] == nullptr || outputs[1] == nullptr)
        {
            state.gain = 0.0F;
            return false;
        }

        ProcessStatus status = ProcessStatus::failed;
        try
        {
            status = process(inputs.subspan(input, state.stereoInput ? 2 : 1), std::span<float>(outputs[0], frames),
                             std::span<float>(outputs[1], frames));
        }
        catch (...)
        {
            clearAllOutputs();
            state.gain = 0.0F;
            return false;
        }

        if (status == ProcessStatus::busy)
        {
            clearAllOutputs();
            state.gain = 0.0F;
            return true;
        }
        if (status != ProcessStatus::ok)
        {
            clearAllOutputs();
            state.gain = 0.0F;
            return false;
        }

        // Monitor mute must not suspend the processor or stall the watchdog.
        if (state.monitor && state.monitor->muted.load(std::memory_order_relaxed))
        {
            clearAllOutputs();
            state.gain = 0.0F;
            return true;
        }
        const float target = state.monitor
                                 ? static_cast<float>(state.monitor->volume.load(std::memory_order_relaxed)) / 100.0F
                                 : monitorTargetGain;
        for (size_t frame = 0; frame < frames; ++frame)
        {
            state.gain += std::clamp(target - state.gain, -monitorGainStep, monitorGainStep);
            for (size_t ch = 0; ch < 2; ++ch)
            {
                const float raw = outputs[ch][frame];
                outputs[ch][frame] = std::isfinite(raw) ? std::clamp(raw * state.gain, -1.0F, 1.0F) : 0.0F;
            }
        }
        return true;
    }

    /** Generation-guarded callback render wrapper. Checks the lock-free
        generation both before processing and before publishing audio so stale
        configurations never emit audio during modal vendor panels or
        mid-render invalidations, and never count toward processed blocks. */
    template <class Process, class CurrentGeneration>
    bool renderGuarded(Render& state, InputChannels inputs, size_t input, std::span<float*> outputs, size_t frames,
                       unsigned long expectedGeneration, CurrentGeneration&& currentGeneration, Process&& process,
                       bool& processedOk) noexcept
    {
        processedOk = false;
        auto clearAllOutputs = [&]() noexcept
        {
            if (frames == 0)
                return;
            for (float* channel : outputs)
            {
                if (channel != nullptr)
                    std::fill_n(channel, frames, 0.0F);
            }
        };

        if (currentGeneration() != expectedGeneration)
        {
            clearAllOutputs();
            state.gain = 0.0F;
            return true;
        }

        bool innerProcessed = false;
        const bool ok =
            render(state, inputs, input, outputs, frames,
                   [&](InputChannels selected, std::span<float> outLeft, std::span<float> outRight) -> ProcessStatus
                   {
                       const ProcessStatus status = process(selected, outLeft, outRight);
                       if (status == ProcessStatus::ok)
                           innerProcessed = true;
                       return status;
                   });
        if (! ok)
            return false;

        if (currentGeneration() != expectedGeneration)
        {
            clearAllOutputs();
            state.gain = 0.0F;
            return true;
        }

        if (innerProcessed && state.monitor)
        {
            float inputPeak = 0;
            float outputPeak = 0;
            for (size_t i = 0; i < frames; ++i)
            {
                for (const float* channel : inputs.subspan(input, state.stereoInput ? 2 : 1))
                    if (std::isfinite(channel[i]))
                        inputPeak = std::max(inputPeak, std::abs(channel[i]));
                outputPeak = std::max(outputPeak, std::max(std::abs(outputs[0][i]), std::abs(outputs[1][i])));
            }
            AudioMonitor::publish(state.monitor->inputPeak, inputPeak);
            AudioMonitor::publish(state.monitor->outputPeak, outputPeak);
        }
        processedOk = innerProcessed;
        return true;
    }

} // namespace soundor::vst3host
