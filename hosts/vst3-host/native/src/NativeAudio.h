// Shared low-latency duplex player for CoreAudio and ALSA.
#pragma once

#include "AudioPicker.h"
#include "AudioRender.h"
#include "AudioSettings.h"
#include "HostInterface.h"
#include "LiveProcess.h"

#if defined(__APPLE__)
    #include <portaudio.h>
#else
    #include "AlsaStream.h"
#endif

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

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
#if defined(__linux__)
        void testDevice() { command_ = Command::test; }
#endif

    private:
#if defined(__APPLE__)
        struct Device
        {
            PaDeviceIndex index;
            std::string name;
            int inputs;
            int outputs;
            double rate;
            std::string label;
            std::string unavailable;
        };
#else
        using Device = AlsaDevice;
#endif
        enum class Command
        {
            none,
            start,
            test,
            permission,
            stop,
            refresh
        };
        void refresh();
        const Device* selected() const;
        void start(bool silent);
        bool processBlock(const float* const* in, float** out, size_t frames) noexcept;
#if defined(__APPLE__)
        static int callback(const void*, void*, unsigned long, const PaStreamCallbackTimeInfo*, PaStreamCallbackFlags,
                            void*) noexcept;
#endif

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
        bool confirmed_ = false;
        bool saved_ = false;
        bool silentTest_ = false;
#if defined(__APPLE__)
        bool initialized_ = false;
        PaStream* stream_ = nullptr;
        std::atomic<unsigned> inputErrors_ { 0 };
        std::atomic<unsigned> outputErrors_ { 0 };
#else
        std::unique_ptr<AlsaStream> stream_;
#endif

        // All callback storage lives until the stream has stopped.
        std::unique_ptr<LiveProcess> process_;
        AudioMonitor monitor_;
        Render render_;
        size_t inputCount_ = 0;
        size_t outputCount_ = 0;
        std::atomic<unsigned> blocks_ { 0 };
        std::atomic<unsigned> skipped_ { 0 };
        std::atomic<bool> failed_ { false };
        unsigned lastBlocks_ = 0;
        std::chrono::steady_clock::time_point progress_;
    };
} // namespace soundor::vst3host
