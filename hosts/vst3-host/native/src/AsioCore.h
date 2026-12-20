// Pure, backend-independent ASIO CLI parsing, device selection, callback
// rendering, and lifecycle coordination. Built and tested even when
// SOUNDOR_VST3_HOST_ASIO is OFF.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace soundor::vst3host
{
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

    using Request = std::variant<List, Play>;

    Request parseAsio(std::span<const std::string_view> args);
    int runAsio(const Request& request);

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

    /** Lock-free hot-path active-callback tracker with C++20 atomic wait for
        deterministic shutdown completion without sleeping. */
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
                if (gate_.active_.fetch_sub(1, std::memory_order_seq_cst) == 1
                    && gate_.shuttingDown_.load(std::memory_order_seq_cst))
                {
                    gate_.active_.notify_all();
                }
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
        [[nodiscard]] int activeCount() const noexcept { return active_.load(std::memory_order_seq_cst); }

        void waitForCallbacksToFinish() noexcept
        {
            waiting_.store(true, std::memory_order_seq_cst);
            wakeWaitObserver();
            int current = active_.load(std::memory_order_seq_cst);
            while (current > 0)
            {
                active_.wait(current, std::memory_order_seq_cst);
                current = active_.load(std::memory_order_seq_cst);
            }
            waiting_.store(false, std::memory_order_seq_cst);
        }

        void wakeWaitObserver() noexcept
        {
            waitSignal_.fetch_add(1, std::memory_order_seq_cst);
            waitSignal_.notify_all();
        }

        template <class Pred>
        void waitUntilWaitingOr(Pred&& pred) noexcept
        {
            while (! waiting_.load(std::memory_order_seq_cst) && ! pred())
            {
                const int seen = waitSignal_.load(std::memory_order_seq_cst);
                if (waiting_.load(std::memory_order_seq_cst) || pred())
                    break;
                waitSignal_.wait(seen, std::memory_order_seq_cst);
            }
        }

    private:
        std::atomic<bool> shuttingDown_ { false };
        std::atomic<int> active_ { 0 };
        std::atomic<bool> waiting_ { false };
        std::atomic<int> waitSignal_ { 0 };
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
        bool audioBackendInitialized_ = false;
        bool streamOpened_ = false;
        bool pluginLoaded_ = false;
        bool editorOpened_ = false;
        bool streamStarted_ = false;
        bool timerStarted_ = false;
        bool exitLatched_ = false;
        bool shutdownDone_ = false;
        AsioSessionResult result_;
    };
} // namespace soundor::vst3host
