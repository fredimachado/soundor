// Pure, backend-independent ASIO CLI parsing, device selection, settings
// storage, callback rendering, restartable lifecycle controller, and dialog
// draft logic. Built and tested even when SOUNDOR_VST3_HOST_ASIO is OFF.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
        int input = 1;
        int firstOutput = 1;
        int frames = 128;
        bool stereoInput = false;
        int alsaPeriods = 3;
        int alsaRate = 0; // Zero selects the preferred duplex rate.

        bool operator==(const AudioSettings&) const = default;
    };

    struct Play
    {
        std::string bundle;
        std::string driver;
        int input = 0;
        int frames = 0;
        bool toolbar = true;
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
        bool toolbar = true;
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
    int checkStandalonePlugin(const std::string& bundle);
    int runStandalone(const Restore& request, int defaultFrames = 128);

    Saved readSettings(const std::filesystem::path& path);
    void saveSettings(const std::filesystem::path& path, const AudioSettings& settings);
    AudioSettings resolve(const Restore& request, const Saved& saved, int defaultFrames = 128);
    std::filesystem::path localSoundorDirectory();
    std::filesystem::path asioSettingsPath(const std::filesystem::path& base, const std::string& bundle);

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
                                        int oneBasedInput, bool stereoInput = false);

    std::vector<AsioDeviceDescriptor> listAsioDevices(std::span<const AsioDeviceDescriptor> devices);
    std::array<int, 2> outputSelectors(const AsioDeviceDescriptor& device, int firstOutput);

    enum class ProcessStatus
    {
        ok,
        busy,
        failed,
    };

    inline constexpr int defaultMonitorPercent = 55;

    // One writer (the callback) and one reader (the toolbar). Controls live
    // across stream changes. They are independent of the shutdown mute.
    struct AsioMonitor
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
        AsioMonitor* monitor = nullptr;
        bool stereoInput = false;
    };

    using InputChannels = std::span<const float* const>;

    inline constexpr float asioMonitorTargetGain = defaultMonitorPercent / 100.0F;
    inline constexpr float asioMonitorGainStep = 1.0F / 480.0F;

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
                                 : asioMonitorTargetGain;
        for (size_t frame = 0; frame < frames; ++frame)
        {
            state.gain += std::clamp(target - state.gain, -asioMonitorGainStep, asioMonitorGainStep);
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
            AsioMonitor::publish(state.monitor->inputPeak, inputPeak);
            AsioMonitor::publish(state.monitor->outputPeak, outputPeak);
        }
        processedOk = innerProcessed;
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
        std::atomic<uint64_t> processedBlocks { 0 };
        std::atomic<uint64_t> minFrames { std::numeric_limits<uint64_t>::max() };
        std::atomic<uint64_t> maxFrames { 0 };
        std::atomic<uint64_t> lastFrames { 0 };
        std::atomic<uint64_t> mismatchedFrameCallbacks { 0 };
        std::atomic<uint64_t> inputOverflows { 0 };
        std::atomic<uint64_t> outputUnderflows { 0 };
        std::atomic<uint64_t> hostSkips { 0 };
        std::atomic<uint64_t> hostErrors { 0 };
        std::atomic<bool> fatalError { false };
        std::atomic<bool> muted { false };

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

    struct StreamReport
    {
        double rate = 0.0;
        unsigned long driverFrames = 0;
        std::optional<double> inputMs;
        std::optional<double> outputMs;
        uint32_t pluginSamples = 0;
        int pluginInputs = 0;
        int pluginOutputs = 0;
    };

    /** Returns inputMs + outputMs only when both are present, finite, and
        non-negative; returns nullopt otherwise (never sums missing as zero). */
    std::optional<double> totalLatencyMs(const StreamReport& report) noexcept;

    struct Idle
    {
        std::string error;
    };

    struct Starting
    {
        AudioSettings candidate;
        std::optional<AudioSettings> rollback;
    };

    struct Playing
    {
        AudioSettings current;
    };

    struct Preserved
    {
        std::string error;
    };

    struct Closed
    {
    };

    using Playback = std::variant<Idle, Starting, Playing, Preserved, Closed>;

    struct AsioAttempt
    {
        uint64_t id = 0;
        AsioCallbackGate* gate = nullptr;
        AsioStats* stats = nullptr;
        StreamReport report {};
        unsigned long startGeneration = 0;
        uint64_t startedAtMs = 0;
        uint64_t lastProgressAtMs = 0;
        uint64_t lastProcessedBlocks = 0;
        bool startAttempted = false;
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
        bool persistConfirmed = false;
        uint64_t progressTimeoutMs = 5000;

        // Refresh PortAudio (balance Pa_Terminate + fresh Pa_Initialize when
        // closed) and return fresh ASIO device descriptors.
        std::function<bool(std::vector<AsioDeviceDescriptor>& devices, std::string& error)> refreshDevices;

        // Per-attempt stream lifecycle hooks (all UI thread).
        std::function<bool(const AudioSettings& settings, const SelectedAsioDevice& selected,
                           std::array<int, 2> outputSelectors, AsioAttempt& attempt, bool& preserved,
                           std::string& error)>
            openAttempt;
        std::function<bool(const StreamReport& report, const AudioSettings& settings, AsioAttempt& attempt,
                           std::string& error)>
            preparePlugin;
        std::function<bool(AsioAttempt& attempt, std::string& error)> startAttempt;

        std::function<std::optional<bool>()> isStreamActive;
        std::function<std::optional<bool>()> isStreamStopped;
        std::function<bool()> stopAttempt;
        std::function<bool()> abortAttempt;
        std::function<bool(bool& preserved)> closeAttempt;
        std::function<void()> beforeGateDrain;
        std::function<void()> destroyAttemptState;

        std::function<unsigned long()> generation;
        std::function<bool()> isBackendPreserved;
        std::function<bool(double& liveRate)> queryLiveRate;
        std::function<bool(StreamReport& report)> refreshLiveReport;
        std::function<bool(std::string& error)> openControlPanel;

        std::function<bool(const AudioSettings& settings, std::string& error)> save;
        std::function<uint64_t()> nowMs;

        // UI & outer lifecycle hooks.
        std::function<void()> onStateChanged;
        std::function<void()> onSaveError;
        std::function<void()> onFatalShutdown;
        std::function<void()> cancelTimer;
        std::function<void()> savePluginState;
        std::function<void()> closeEditor;
        std::function<void()> destroyPlugin;
        std::function<void()> terminateAudioBackend;
        std::function<void()> uninitOle;
    };

    /** Tracks initial plugin/editor acquisition separately from subsequent
        reconfigurations so a failed load() or openEditor() can never be
        mistaken for a ready plugin on Retry, while failed reconfiguration
        preserves the live editor and forces explicit rollback reconfigure. */
    enum class PluginAcquireStage
    {
        uninitialized,
        ready,
        failedInitial,
    };

    struct PluginLifecycle
    {
        PluginAcquireStage stage = PluginAcquireStage::uninitialized;
        bool setupValid = false;
        bool configuredStereoInput = false;
        double configuredRate = 0.0;
        int32_t configuredBlockSize = 0;

        template <class LoadFn, class OpenEditorFn, class ReconfigureFn, class VerifyReadyFn>
        bool prepare(double targetRate, int32_t targetBlockSize, LoadFn&& loadPlugin, OpenEditorFn&& openEditor,
                     ReconfigureFn&& reconfigure, VerifyReadyFn&& verifyActiveWithEditor, bool& unrecoverable,
                     std::string& error, bool stereoInput = false)
        {
            unrecoverable = false;
            if (stage == PluginAcquireStage::failedInitial)
            {
                unrecoverable = true;
                error = "initial VST3 plugin/editor acquisition failed; restart host to retry";
                return false;
            }

            if (stage == PluginAcquireStage::uninitialized)
            {
                try
                {
                    if (! loadPlugin(targetRate, targetBlockSize, error))
                    {
                        stage = PluginAcquireStage::failedInitial;
                        setupValid = false;
                        unrecoverable = true;
                        return false;
                    }
                    if (! openEditor(error) || ! verifyActiveWithEditor(error))
                    {
                        stage = PluginAcquireStage::failedInitial;
                        setupValid = false;
                        unrecoverable = true;
                        return false;
                    }
                }
                catch (const std::exception& ex)
                {
                    stage = PluginAcquireStage::failedInitial;
                    setupValid = false;
                    unrecoverable = true;
                    error = ex.what();
                    return false;
                }
                stage = PluginAcquireStage::ready;
                configuredStereoInput = stereoInput;
                configuredRate = targetRate;
                configuredBlockSize = targetBlockSize;
                setupValid = true;
                return true;
            }

            // Already acquired with a live editor: preserve editor on failed reconfigure.
            if (! setupValid || configuredStereoInput != stereoInput || std::fabs(configuredRate - targetRate) > 1e-3
                || configuredBlockSize != targetBlockSize)
            {
                setupValid = false;
                try
                {
                    if (! reconfigure(targetRate, targetBlockSize, error) || ! verifyActiveWithEditor(error))
                        return false;
                }
                catch (const std::exception& ex)
                {
                    error = ex.what();
                    return false;
                }
                configuredStereoInput = stereoInput;
                configuredRate = targetRate;
                configuredBlockSize = targetBlockSize;
                setupValid = true;
                return true;
            }

            return verifyActiveWithEditor(error);
        }
    };

    /** UI-owned restartable ASIO session controller. Retains outer editor and
        plugin across stream restarts, confirms playback only after a processed
        block, rolls back once on failed candidate switches, reconciles vendor
        ASIO control panel changes, and enters terminal Preserved on uncertain
        teardown. */
    class AsioSessionController
    {
    public:
        explicit AsioSessionController(AsioSessionHooks hooks);

        void apply(const AudioSettings& candidate);
        void panel(std::string_view driver);
        void tick();
        void requestClose();
        void shutdown();

        [[nodiscard]] const Playback& playback() const noexcept { return playback_; }
        [[nodiscard]] std::optional<StreamReport> report() const noexcept;
        [[nodiscard]] std::span<const AsioDeviceDescriptor> devices() const noexcept { return devices_; }
        [[nodiscard]] bool busy() const noexcept { return inTransition_ || inPanel_; }
        [[nodiscard]] bool exitRequested() const noexcept { return exitLatched_; }
        [[nodiscard]] const std::string& lastPanelError() const noexcept { return lastPanelError_; }
        [[nodiscard]] const std::string& lastSaveError() const noexcept { return lastSaveError_; }
        [[nodiscard]] const AsioSessionResult& result() const noexcept { return result_; }

        /** Seeds an initial error (e.g. invalid settings file confirmation)
            while keeping playback Idle before the user confirms Apply/Retry. */
        void setIdleError(std::string error);

        /** Refreshes the cached ASIO device list while Idle (never while a stream is open). */
        void refreshDeviceList();

        /** Records a fatal non-retryable error (such as initial plugin/editor
            acquisition failure) and latches exit for clean teardown after unwind. */
        void failAndClose(std::string error);

        /** Controls whether the next confirmed Apply persists settings to disk. */
        void setPersistConfirmed(bool persist) noexcept { hooks_.persistConfirmed = persist; }

    private:
        bool teardownActiveAttempt(bool isAbortPath);
        void startCandidate(const AudioSettings& candidate, std::optional<AudioSettings> rollback, bool saveOnConfirm,
                            bool fromInvalidation);
        void handleCandidateFailure(const std::optional<AudioSettings>& rollback, std::string error);
        void enterIdle(std::string error);
        void enterPreserved(std::string error);
        void notifyStateChanged();

        AsioSessionHooks hooks_;
        Playback playback_ { Idle {} };
        std::vector<AsioDeviceDescriptor> devices_;
        std::optional<AsioAttempt> active_;
        uint64_t nextAttemptId_ = 1;
        bool inTransition_ = false;
        bool inPanel_ = false;
        bool panelInvalidated_ = false;
        bool panelFatal_ = false;
        bool hasPlayed_ = false;
        bool savePending_ = false;
        bool fromInvalidation_ = false;
        bool exitLatched_ = false;
        bool shutdownDone_ = false;
        std::string lastPanelError_;
        std::string lastSaveError_;
        AsioSessionResult result_;
    };

    /** Pure settings dialog model and transition helpers (tested with ASIO OFF). */
    struct SettingsDialog
    {
        AudioSettings draft;
        std::optional<StreamReport> live;
    };

    struct DialogActions
    {
        bool canApply = false;
        bool canRetry = false;
        bool canOpenPanel = false;
        bool canCancel = true;
    };

    std::vector<int> availableOutputPairStarts(const AsioDeviceDescriptor& device);
    const AsioDeviceDescriptor* findUniqueAsioDevice(std::span<const AsioDeviceDescriptor> devices,
                                                     std::string_view driverName) noexcept;
    bool isDraftValid(const AudioSettings& draft, std::span<const AsioDeviceDescriptor> devices) noexcept;
    DialogActions dialogActions(const AsioSessionController& controller, const AudioSettings& draft) noexcept;

    struct SessionFinish
    {
        int exitCode = 0;
        bool preservePlayer = false;
        std::string error;
    };

    /** Unified terminal finish for all session exit paths (including startup
        and ownerless recovery). Runs shutdown() first and checks Preserved
        afterward so a shutdown-time stop/close failure always preserves the
        heap player instead of destroying it. */
    SessionFinish finishAsioSession(AsioSessionController& controller, int fallbackExitCode);

    /** Applies modal settings dialog dismissal policy. Ownerless Cancel,
        close, DialogBox failure, or dismissal prior to confirmed Playing
        latches exit; ordinary owned settings Cancel retains the editor. */
    void applySettingsDialogDismiss(bool ownerlessRecovery, bool dismissedByCancel, bool dialogFailed,
                                    AsioSessionController& controller);
} // namespace soundor::vst3host
