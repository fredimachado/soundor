// Linux duplex transport. Open and allocate on the control thread. Only the
// worker touches the running PCMs. Destruction joins it before closing either.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace soundor::vst3host
{
    struct AlsaDevice
    {
        int index;
        std::string name;
        int inputs;
        int outputs;
        std::vector<int> rates; // First entry is the automatic choice.
        std::string label;
        std::string unavailable;

        int resolveRate(int requested) const;
    };

    std::vector<AlsaDevice> alsaDevices();

    class AlsaStream
    {
    public:
        using Process = std::function<bool(const float* const*, float**, size_t)>;
        AlsaStream(const AlsaDevice& device, int inputs, int outputs, int frames, int periods, int requestedRate = 0);
        ~AlsaStream();
        AlsaStream(const AlsaStream&) = delete;
        AlsaStream& operator=(const AlsaStream&) = delete;
        void start(Process process);
        void check() const;

        int rate = 0;
        int frames = 0;
        int inputs = 0;
        int outputs = 0;
        unsigned long captureBuffer = 0;
        unsigned long buffer = 0;
        std::atomic<bool> linked { false };
        std::atomic<bool> running { false };
        std::atomic<int> realtimePriority { 0 };
        std::atomic<unsigned long> primedFrames { 0 };
        std::atomic<unsigned> inputErrors { 0 }, outputErrors { 0 };
        std::atomic<float> load { 0 };
        std::atomic<float> peakReadMs { 0 }, peakRenderMs { 0 }, peakWriteMs { 0 };
        std::atomic<unsigned> overBudget { 0 };

    private:
        struct State;
        std::unique_ptr<State> state_;
    };
} // namespace soundor::vst3host
