// Prepared audio-only VST3 processing for a single live stream.
#pragma once

#include "Plugin.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"

#include <span>

namespace soundor::vst3host
{
    /** Prepare after stream negotiation on the control thread. For each block,
        the caller holds Plugin::processing() and supplies valid audio channels
        with cleared outputs. This path has no MIDI or meter consumers. */
    class LiveProcess
    {
    public:
        explicit LiveProcess(Plugin& plugin);
        bool process(std::span<const float* const> inputs, std::span<float* const> outputs, size_t frames);

    private:
        // Keep private input copies (a processor can write in place), silent
        // auxiliary inputs and discard buffers for any auxiliary outputs.
        struct Buses
        {
            Buses(const std::vector<Plugin::Bus>& layout, size_t capacity, bool directOutput);
            bool bind(const std::vector<Plugin::Bus>& layout, size_t channels, size_t frames);

            std::vector<Vst::AudioBusBuffers> buffers;
            std::vector<std::vector<float*>> pointers;
            std::vector<std::vector<float>> samples;
            size_t stride;
        };

        bool collectEdits();

        Plugin& plugin_;
        Transport transport_;
        Buses inputs_;
        Buses outputs_;
        int32 maxParameters_;
        Vst::ParameterChanges changes_;
        std::vector<ParameterChange> edits_;
    };
} // namespace soundor::vst3host
