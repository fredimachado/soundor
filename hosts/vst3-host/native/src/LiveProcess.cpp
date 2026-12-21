#include "LiveProcess.h"

#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>

namespace soundor::vst3host
{
    LiveLayout LiveLayout::current(const Plugin& plugin)
    {
        return { .inputs = plugin.mainInputChannels(), .outputs = plugin.mainOutputChannels() };
    }

    bool LiveLayout::supported() const
    {
        return (inputs == 1 || inputs == 2) && (outputs == 1 || outputs == 2);
    }

    void LiveLayout::configure(Plugin& plugin, Setup setup, bool stereoInput) const
    {
        const auto configure = [&](int in, int out)
        {
            setup.inputs = { BusRequest { .arrangement = in == 1 ? Vst::SpeakerArr::kMono : Vst::SpeakerArr::kStereo,
                                          .active = true } };
            setup.outputs = { BusRequest { .arrangement = out == 1 ? Vst::SpeakerArr::kMono : Vst::SpeakerArr::kStereo,
                                           .active = true } };
            plugin.configure(setup);
        };
        // Probe only with audio stopped. A fixed mono effect still gets both
        // hardware channels via the downmix in process().
        if (stereoInput && inputs == 1)
        {
            for (int out : { outputs, outputs == 1 ? 2 : 1 })
            {
                try
                {
                    configure(2, out);
                    return;
                }
                catch (const Failure& error)
                {
                    if (error.code() != "unsupported-configuration" || ! plugin.active())
                        throw;
                }
            }
        }
        configure(inputs, outputs);
    }

    LiveProcess::Buses::Buses(const std::vector<Plugin::Bus>& layout, size_t capacity, bool directOutput)
        : buffers(layout.size()), pointers(layout.size()), samples(layout.size()), stride(capacity)
    {
        for (size_t i = 0; i < layout.size(); ++i)
        {
            const auto channels = static_cast<size_t>(layout[i].channels);
            pointers[i].resize(channels);
            if (! directOutput || i != 0)
                samples[i].resize(channels * stride);
        }
    }

    bool LiveProcess::Buses::bind(const std::vector<Plugin::Bus>& layout, size_t frames)
    {
        // A plugin restart may have renegotiated the buses since preparation.
        if (layout.empty() || layout.size() != buffers.size() || ! layout.front().active
            || layout.front().type != Vst::kMain || pointers.front().empty() || pointers.front().size() > 2
            || frames == 0 || frames > stride)
            return false;

        for (size_t i = 0; i < layout.size(); ++i)
        {
            auto& bus = buffers[i];
            if (static_cast<size_t>(layout[i].channels) != pointers[i].size())
                return false;
            bus.numChannels = layout[i].channels;
            bus.channelBuffers32 = pointers[i].data();
            bus.silenceFlags = 0;
            if (samples[i].empty())
                continue;
            for (size_t ch = 0; ch < pointers[i].size(); ++ch)
            {
                pointers[i][ch] = samples[i].data() + ch * stride;
                if (i != 0)
                    std::fill_n(pointers[i][ch], frames, 0.0F);
            }
        }
        return true;
    }

    LiveProcess::LiveProcess(Plugin& plugin)
        : plugin_(plugin),
          transport_(plugin.transport()),
          inputs_(plugin.audioInputs_, plugin.setup_.blockSize, false),
          outputs_(plugin.audioOutputs_, plugin.setup_.blockSize, true),
          maxParameters_(std::max(plugin.parameterCount_, 1)),
          changes_(maxParameters_ + 1)
    {
    }

    bool LiveProcess::collectEdits()
    {
        changes_.clearQueue();
        edits_.clear();
        {
            // If the editor is writing, leave its changes for the next block.
            const std::unique_lock lock(plugin_.pendingMutex_, std::try_to_lock);
            if (! lock.owns_lock())
                return true;
            edits_.swap(plugin_.pending_);
        }
        // Edits at the same sample overwrite one another. The extra preallocated
        // queue detects more distinct IDs than advertised before the SDK grows.
        for (const auto& edit : edits_)
        {
            int32 index = 0;
            auto* queue = changes_.addParameterData(edit.id, index);
            if (queue == nullptr || index >= maxParameters_
                || queue->addPoint(0, edit.value, index) != Steinberg::kResultOk)
                return false;
        }
        return true;
    }

    bool LiveProcess::process(std::span<const float* const> inputs, std::span<float* const> outputs, size_t frames)
    {
        if (inputs.empty() || inputs.size() > 2 || outputs.size() != 2 || ! inputs_.bind(plugin_.audioInputs_, frames)
            || ! outputs_.bind(plugin_.audioOutputs_, frames))
            return false;

        const auto& in = inputs_.pointers.front();
        if (in.size() == 1 && inputs.size() == 2)
        {
            for (size_t i = 0; i < frames; ++i)
                in[0][i] = 0.5F * inputs[0][i] + 0.5F * inputs[1][i];
        }
        else
        {
            // Separate copies even for dual mono. The processor can write in place.
            for (size_t ch = 0; ch < in.size(); ++ch)
                std::copy_n(inputs[inputs.size() == 1 ? 0 : ch], frames, in[ch]);
        }
        auto& out = outputs_.pointers.front();
        std::copy_n(outputs.begin(), out.size(), out.begin());
        if (! collectEdits())
            return false;

        // The standalone editor has no transport controls. Snapshot the
        // transport at preparation and advance its clock locally.
        auto context = plugin_.processContext(transport_);
        Vst::ProcessData data;
        data.processMode = plugin_.setup_.processMode;
        data.symbolicSampleSize = Vst::kSample32;
        data.numSamples = static_cast<int32>(frames);
        data.numInputs = static_cast<int32>(inputs_.buffers.size());
        data.numOutputs = static_cast<int32>(outputs_.buffers.size());
        data.inputs = inputs_.buffers.data();
        data.outputs = outputs_.buffers.data();
        data.inputParameterChanges = &changes_;
        data.processContext = &context;
        if (plugin_.processor_->process(data) != Steinberg::kResultOk)
            return false;
        if (out.size() == 1)
            std::copy_n(outputs[0], frames, outputs[1]);
        plugin_.continuousSamples_ += data.numSamples;
        if (transport_.playing)
            transport_.samplePosition += data.numSamples;
        return true;
    }
} // namespace soundor::vst3host
