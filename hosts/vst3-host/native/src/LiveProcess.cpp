#include "LiveProcess.h"

#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <algorithm>

namespace soundor::vst3host
{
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

    bool LiveProcess::Buses::bind(const std::vector<Plugin::Bus>& layout, size_t channels, size_t frames)
    {
        // A plugin restart may have renegotiated the buses since preparation.
        if (layout.empty() || layout.size() != buffers.size() || ! layout.front().active
            || channels != pointers.front().size() || frames == 0 || frames > stride)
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
        if (! inputs_.bind(plugin_.audioInputs_, inputs.size(), frames)
            || ! outputs_.bind(plugin_.audioOutputs_, outputs.size(), frames))
            return false;
        for (size_t ch = 0; ch < inputs.size(); ++ch)
            std::copy_n(inputs[ch], frames, inputs_.pointers.front()[ch]);
        std::ranges::copy(outputs, outputs_.pointers.front().begin());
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
        plugin_.continuousSamples_ += data.numSamples;
        if (transport_.playing)
            transport_.samplePosition += data.numSamples;
        return true;
    }
} // namespace soundor::vst3host
