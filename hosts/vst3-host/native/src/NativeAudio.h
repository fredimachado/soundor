// Shared low-latency duplex player for CoreAudio and ALSA.
#pragma once

#include "AsioCore.h"
#include "AudioPicker.h"
#include "HostInterface.h"
#include "LiveProcess.h"

#include <portaudio.h>

#include <chrono>

namespace soundor::vst3host
{
    class NativeAudio final : public LiveControls
    {
    public:
        NativeAudio(Plugin& plugin, std::filesystem::path file);
        ~NativeAudio() override;
        NativeAudio(const NativeAudio&) = delete;
        NativeAudio& operator=(const NativeAudio&) = delete;

        void initialize();
        void poll();
        void stop();
        void drawMonitor(float scale) override;
        void drawDevices() override;
        bool confirmed() const { return confirmed_; }
        unsigned processedBlocks() const { return blocks_.load(); }
        void check();

    private:
        struct Device
        {
            PaDeviceIndex index;
            std::string name;
            int inputs;
            int outputs;
            double rate;
        };
        enum class Command
        {
            none,
            start,
            permission,
            stop,
            refresh
        };
        void refresh();
        const Device* selected() const;
        void start();
        static int callback(const void*, void*, unsigned long, const PaStreamCallbackTimeInfo*, PaStreamCallbackFlags,
                            void*) noexcept;

        Plugin& plugin_;
        const LiveLayout layout_;
        std::filesystem::path file_;
        std::vector<Device> devices_;
#if defined(__APPLE__)
        AudioPicker picker_ { true };
#else
        AudioPicker picker_ { false };
#endif
        AudioSettings draft_;
        AudioSettings active_;
        Command command_ = Command::none;
        std::string message_;
        std::string status_;
        bool initialized_ = false;
        bool confirmed_ = false;
        bool saved_ = false;
        PaStream* stream_ = nullptr;

        // Prepared before StartStream and held until CloseStream returns.
        std::unique_ptr<LiveProcess> process_;
        AsioMonitor monitor_;
        Render render_;
        size_t inputCount_ = 0;
        size_t outputCount_ = 0;
        std::atomic<unsigned> blocks_ { 0 };
        std::atomic<unsigned> inputErrors_ { 0 };
        std::atomic<unsigned> outputErrors_ { 0 };
        std::atomic<unsigned> skipped_ { 0 };
        std::atomic<bool> failed_ { false };
        unsigned lastBlocks_ = 0;
        std::chrono::steady_clock::time_point progress_;
    };
} // namespace soundor::vst3host
