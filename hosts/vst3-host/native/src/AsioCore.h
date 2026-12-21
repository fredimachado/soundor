// Pure, backend-independent ASIO CLI parsing, device selection, callback
// rendering, and lifecycle coordination. Built and tested even when
// SOUNDOR_VST3_HOST_ASIO is OFF.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace soundor::vst3host
{
    struct AudioSettings
    {
        std::string driver;
        int input = 2;
        int firstOutput = 1;
        int frames = 128;
    };

    struct Play
    {
        std::string bundle;
        std::string driver;
        int input = 0;
        int frames = 0;
    };

    struct List
    {
    };

    struct Restore
    {
        std::string bundle;
        std::optional<std::string> driver;
        std::optional<int> input;
        std::optional<int> frames;
    };

    using Request = std::variant<List, Play, Restore>;

    struct Missing
    {
    };

    struct Invalid
    {
        std::string error;
    };

    using Saved = std::variant<Missing, Invalid, AudioSettings>;

    Request parseAsio(std::span<const std::string_view> args);
    int runAsio(const Request& request);

    Saved readSettings(const std::filesystem::path& path);
    void saveSettings(const std::filesystem::path& path, const AudioSettings& settings);
    AudioSettings resolve(const Restore& request, const Saved& saved);
    std::filesystem::path defaultAsioSettingsPath();

    struct AsioDeviceDescriptor
    {
        int index = -1;
        std::string name;
        bool isAsio = false;
        int maxInputChannels = 0;
        int maxOutputChannels = 0;
    };

    struct SelectedAsioDevice
    {
        int index = -1;
        std::string name;
        int inputChannelCount = 0;
        int outputChannelCount = 2;
        size_t inputChannelIndex = 0;
    };

    std::array<int, 2> outputSelectors(const AsioDeviceDescriptor& device, int firstOutput);

    SelectedAsioDevice selectAsioDevice(std::span<const AsioDeviceDescriptor> devices, std::string_view driverName,
                                        int oneBasedInput);

    std::vector<AsioDeviceDescriptor> listAsioDevices(std::span<const AsioDeviceDescriptor> devices);

    enum class ProcessStatus
    {
        ok,
        busy,
        failed,
    };

    struct Render
    {
        size_t capacity = 0;
        float gain {};
    };

    inline constexpr float asioMonitorTargetGain = 0.55F;
    inline constexpr float asioMonitorGainStep = 1.0F / 480.0F;

    /** Copies planar stereo float32 channels indexed by actual frame count
        (matching Plugin::runProcess layout). */
    bool extractPlanarStereo(std::span<const uint8_t> outputBytes, size_t frames, std::span<float> outLeft,
                             std::span<float> outRight) noexcept;

    /** Real-time-safe audio callback render helper. Clears every valid output
        first, validates pointers and frame count, runs `process` on the
        selected mono input, applies the 0 -> 0.55 gain ramp and finite clamp,
        and catches all exceptions. Returns false on fatal error (invalid
        buffers, oversized block, process failure, or exception). */
    template <class Process>
    bool render(Render& state, std::span<const float*> inputs, size_t input, std::span<float*> outputs, size_t frames,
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
            || outputs.size() < 2 || outputs[0] == nullptr || outputs[1] == nullptr)
        {
            state.gain = 0.0F;
            return false;
        }

        ProcessStatus status = ProcessStatus::failed;
        try
        {
            status = process(std::span<const float>(inputs[input], frames), std::span<float>(outputs[0], frames),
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

        for (size_t frame = 0; frame < frames; ++frame)
        {
            state.gain += std::clamp(asioMonitorTargetGain - state.gain, -asioMonitorGainStep, asioMonitorGainStep);
            for (size_t ch = 0; ch < 2; ++ch)
            {
                const float raw = outputs[ch][frame];
                outputs[ch][frame] = std::isfinite(raw) ? std::clamp(raw * state.gain, -1.0F, 1.0F) : 0.0F;
            }
        }
        return true;
    }

    /** Lock-free active-callback tracker whose release decrement is the
        callback's final access to the gate, so the UI thread may safely destroy
        the gate and callback-owned state as soon as activeCount reaches 0. */
    class AsioCallbackGate
    {
    public:
        class Scope
        {
        public:
            explicit Scope(AsioCallbackGate& gate) noexcept : gate_(gate)
            {
                gate_.active_.fetch_add(1, std::memory_order_seq_cst);
            }

            ~Scope() noexcept
            {
                // Final access to gate_: once the UI thread acquires 0 it may
                // destroy the gate immediately without racing on any member.
                gate_.active_.fetch_sub(1, std::memory_order_release);
            }

            Scope(const Scope&) = delete;
            Scope& operator=(const Scope&) = delete;

            [[nodiscard]] bool shuttingDown() const noexcept
            {
                return gate_.shuttingDown_.load(std::memory_order_seq_cst);
            }

        private:
            AsioCallbackGate& gate_;
        };

        void beginShutdown() noexcept { shuttingDown_.store(true, std::memory_order_seq_cst); }
        [[nodiscard]] bool shuttingDown() const noexcept { return shuttingDown_.load(std::memory_order_seq_cst); }
        [[nodiscard]] int activeCount() const noexcept { return active_.load(std::memory_order_acquire); }

        void waitForCallbacksToFinish() noexcept
        {
            while (active_.load(std::memory_order_acquire) > 0)
                std::this_thread::yield();
        }

    private:
        std::atomic<bool> shuttingDown_ { false };
        std::atomic<int> active_ { 0 };
    };

    struct AsioStats
    {
        std::atomic<uint64_t> callbacks { 0 };
        std::atomic<uint64_t> minFrames { std::numeric_limits<uint64_t>::max() };
        std::atomic<uint64_t> maxFrames { 0 };
        std::atomic<uint64_t> lastFrames { 0 };
        std::atomic<uint64_t> mismatchedFrameCallbacks { 0 };
        std::atomic<uint64_t> inputOverflows { 0 };
        std::atomic<uint64_t> outputUnderflows { 0 };
        std::atomic<uint64_t> hostSkips { 0 };
        std::atomic<uint64_t> hostErrors { 0 };
        std::atomic<bool> fatalError { false };

        void recordCallbackFrames(size_t actual, size_t requested) noexcept
        {
            callbacks.fetch_add(1, std::memory_order_relaxed);
            lastFrames.store(actual, std::memory_order_relaxed);
            if (actual != requested)
                mismatchedFrameCallbacks.fetch_add(1, std::memory_order_relaxed);
            uint64_t prevMin = minFrames.load(std::memory_order_relaxed);
            while (actual < prevMin && ! minFrames.compare_exchange_weak(prevMin, actual, std::memory_order_relaxed))
            {
            }
            uint64_t prevMax = maxFrames.load(std::memory_order_relaxed);
            while (actual > prevMax && ! maxFrames.compare_exchange_weak(prevMax, actual, std::memory_order_relaxed))
            {
            }
        }
    };

    struct AsioSessionResult
    {
        int exitCode = 0;
        bool timedOutWaitingForCallback = false;
        bool callbackFailed = false;
        bool preservedCallbackResources = false;
        std::string error;
    };

    struct AsioSessionHooks
    {
        AsioCallbackGate* gate = nullptr;
        AsioStats* stats = nullptr;

        std::function<bool(std::string& error)> initAudioBackend;
        std::function<bool(std::string& error)> openStream;
        std::function<bool(std::string& error)> loadPlugin;
        std::function<bool(std::function<void()> onEditorClosed, std::string& error)> openEditor;
        std::function<bool(std::string& error)> startStream;

        std::function<void(std::function<void()> onTick)> startTimer;
        std::function<void()> cancelTimer;
        std::function<uint64_t()> elapsedMsSinceStart;
        uint64_t firstCallbackTimeoutMs = 5000;

        std::function<void()> runLoop;
        std::function<void()> quitLoop;

        std::function<void()> invalidateQueuedWork;
        std::function<void()> closeEditor;
        std::function<bool()> stopStream;
        std::function<bool()> closeStream;
        std::function<void()> destroyCallbackState;
        std::function<void()> destroyPlugin;
        std::function<void()> terminateAudioBackend;
        std::function<void()> uninitOle;
    };

    /** UI-owned ASIO session coordinator. Handles startup failures, editor
        closure before EventLoop::run(), 5-second first-callback detection,
        idempotent repeated shutdown, and callback-resource preservation on
        stream stop/close failure. */
    class AsioSessionController
    {
    public:
        explicit AsioSessionController(AsioSessionHooks hooks);

        AsioSessionResult run();
        void requestClose();
        void shutdown();
        [[nodiscard]] const AsioSessionResult& result() const noexcept { return result_; }

    private:
        void onWatchdogTick();

        AsioSessionHooks hooks_;
        std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
        bool audioBackendEntered_ = false;
        bool streamOpenEntered_ = false;
        bool pluginLoadEntered_ = false;
        bool editorOpenEntered_ = false;
        bool streamStartEntered_ = false;
        bool timerStarted_ = false;
        bool exitLatched_ = false;
        bool shutdownDone_ = false;
        AsioSessionResult result_;
    };
} // namespace soundor::vst3host
