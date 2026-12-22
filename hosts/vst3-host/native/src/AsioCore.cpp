#include "AsioCore.h"

#include "Paths.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>

namespace soundor::vst3host
{
    namespace
    {
        int parseStrictPositiveInt(std::string_view text, const char* name, int minValue, int maxValue)
        {
            if (text.empty())
                throw std::invalid_argument(std::string(name) + " must be an integer");
            for (const char ch : text)
            {
                if (ch < '0' || ch > '9')
                    throw std::invalid_argument(std::string(name) + " must be a positive integer: \""
                                                + std::string(text) + "\"");
            }
            int value = 0;
            const char* const begin = text.data();
            const char* const end = begin + text.size();
            const auto [ptr, ec] = std::from_chars(begin, end, value, 10);
            if (ec != std::errc() || ptr != end)
                throw std::invalid_argument(std::string(name) + " is out of range: \"" + std::string(text) + "\"");
            if (value < minValue || value > maxValue)
                throw std::invalid_argument(std::string(name) + " must be between " + std::to_string(minValue) + " and "
                                            + std::to_string(maxValue) + ": " + std::to_string(value));
            return value;
        }
    } // namespace

    Request parseAsio(std::span<const std::string_view> args)
    {
        if (args.empty())
            throw std::invalid_argument("missing ASIO command (--asio-list or --asio)");

        if (args[0] == "--asio-list")
        {
            if (args.size() != 1)
                throw std::invalid_argument("--asio-list does not accept extra arguments");
            return List {};
        }

        if (args[0] == "--asio")
        {
            if (args.size() != 5 && (args.size() != 6 || args.back() != "--no-toolbar"))
                throw std::invalid_argument("usage: --asio <bundle> <driver> <input> <frames> [--no-toolbar]");
            if (args[1].empty())
                throw std::invalid_argument("bundle path must not be empty");
            if (args[2].empty())
                throw std::invalid_argument("ASIO driver name must not be empty");

            Play play;
            play.toolbar = args.size() == 5;
            play.bundle = std::string(args[1]);
            play.driver = std::string(args[2]);
            play.input = parseStrictPositiveInt(args[3], "input", minAudioChannel, maxAudioChannel);
            play.frames = parseStrictPositiveInt(args[4], "frames", minAudioFrames, maxAudioFrames);
            return play;
        }

        if (args[0] == "--asio-settings")
        {
            if (args.size() < 2 || args[1].empty())
                throw std::invalid_argument(
                    "usage: --asio-settings <bundle> [--driver <name>] [--input <n>] [--frames <n>] [--no-toolbar]");

            Restore restore;
            restore.bundle = std::string(args[1]);
            for (size_t i = 2; i < args.size();)
            {
                const std::string_view flag = args[i++];
                if (flag == "--no-toolbar")
                {
                    if (! restore.toolbar)
                        throw std::invalid_argument("duplicate flag --no-toolbar");
                    restore.toolbar = false;
                    continue;
                }
                if (i >= args.size())
                    throw std::invalid_argument("missing value for " + std::string(flag));
                const std::string_view value = args[i++];

                if (flag == "--driver")
                {
                    if (restore.driver.has_value())
                        throw std::invalid_argument("duplicate flag --driver");
                    if (! validAudioDeviceName(value))
                        throw std::invalid_argument("ASIO driver name must be non-empty valid UTF-8");
                    restore.driver = std::string(value);
                }
                else if (flag == "--input")
                {
                    if (restore.input.has_value())
                        throw std::invalid_argument("duplicate flag --input");
                    restore.input = parseStrictPositiveInt(value, "input", minAudioChannel, maxAudioChannel);
                }
                else if (flag == "--frames")
                {
                    if (restore.frames.has_value())
                        throw std::invalid_argument("duplicate flag --frames");
                    restore.frames = parseStrictPositiveInt(value, "frames", minAudioFrames, maxAudioFrames);
                }
                else
                {
                    throw std::invalid_argument("unknown --asio-settings flag: " + std::string(flag));
                }
            }
            return restore;
        }

        throw std::invalid_argument("unknown ASIO flag: " + std::string(args[0]));
    }

    std::vector<AsioDeviceDescriptor> listAsioDevices(std::span<const AsioDeviceDescriptor> devices)
    {
        std::vector<AsioDeviceDescriptor> result;
        for (const auto& device : devices)
        {
            if (device.isAsio)
                result.push_back(device);
        }
        return result;
    }

    SelectedAsioDevice selectAsioDevice(std::span<const AsioDeviceDescriptor> devices, std::string_view driverName,
                                        int oneBasedInput, bool stereoInput)
    {
        if (driverName.empty())
            throw std::invalid_argument("ASIO driver name must not be empty");
        if (! validAudioInput(oneBasedInput, stereoInput))
            throw std::invalid_argument("Invalid input channel or stereo pair start");
        const int lastInput = oneBasedInput + (stereoInput ? 1 : 0);

        const AsioDeviceDescriptor* match = nullptr;
        size_t matchCount = 0;
        bool foundNonAsio = false;
        for (const auto& device : devices)
        {
            if (device.name != driverName)
                continue;
            if (! device.isAsio)
            {
                foundNonAsio = true;
                continue;
            }
            match = &device;
            ++matchCount;
        }

        if (matchCount == 0)
        {
            if (foundNonAsio)
                throw std::runtime_error("device \"" + std::string(driverName)
                                         + "\" is not an ASIO driver; refusing non-ASIO backend");
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" was not found");
        }
        if (matchCount > 1)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" is ambiguous ("
                                     + std::to_string(matchCount) + " matching ASIO devices)");

        if (match->index < 0)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" has an invalid device index");
        if (match->maxInputChannels < lastInput)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" has only "
                                     + std::to_string(match->maxInputChannels) + " input channel(s); requested input "
                                     + std::to_string(lastInput));
        if (match->maxOutputChannels < 2)
            throw std::runtime_error("ASIO driver \"" + std::string(driverName) + "\" has only "
                                     + std::to_string(match->maxOutputChannels)
                                     + " output channel(s); stereo outputs 1-2 are required");

        SelectedAsioDevice selected;
        selected.index = match->index;
        selected.name = match->name;
        selected.inputChannelCount = std::max(lastInput, std::min(match->maxInputChannels, 2));
        selected.outputChannelCount = 2;
        selected.inputChannelIndex = static_cast<size_t>(oneBasedInput - 1);
        return selected;
    }

    std::array<int, 2> outputSelectors(const AsioDeviceDescriptor& device, int firstOutput)
    {
        if (firstOutput < 1 || firstOutput == std::numeric_limits<int>::max() || (firstOutput % 2) != 1)
            throw std::invalid_argument("firstOutput must be an odd positive integer: " + std::to_string(firstOutput));
        if (! device.isAsio)
            throw std::runtime_error("device \"" + device.name + "\" is not an ASIO driver");
        if (device.maxOutputChannels < 2 || firstOutput > device.maxOutputChannels - 1)
            throw std::runtime_error("ASIO driver \"" + device.name + "\" has only "
                                     + std::to_string(device.maxOutputChannels) + " output channel(s); outputs "
                                     + std::to_string(firstOutput) + "-" + std::to_string(firstOutput + 1)
                                     + " are unavailable");
        return { firstOutput - 1, firstOutput };
    }

    AudioSettings resolve(const Restore& request, const Saved& saved, int defaultFrames)
    {
        AudioSettings result { .driver = {}, .frames = defaultFrames };
        if (const auto* stored = std::get_if<AudioSettings>(&saved))
            result = *stored;
        if (request.driver.has_value())
            result.driver = *request.driver;
        if (request.input.has_value())
        {
            result.input = *request.input;
            result.stereoInput = false;
        }
        if (request.frames.has_value())
            result.frames = *request.frames;
        return result;
    }

    std::filesystem::path localSoundorDirectory()
    {
#if defined(_WIN32)
        wchar_t* localAppData = nullptr;
        size_t len = 0;
        if (_wdupenv_s(&localAppData, &len, L"LOCALAPPDATA") != 0 || localAppData == nullptr
            || localAppData[0] == L'\0')
        {
            std::free(localAppData);
            return {};
        }
        const std::filesystem::path base(localAppData);
        std::free(localAppData);
        return base / L"Soundor";
#else
        return {};
#endif
    }

    std::filesystem::path asioSettingsPath(const std::filesystem::path& base, const std::string& bundle)
    {
        auto path = toPath(bundle);
        if (! path.has_filename())
            path = path.parent_path();
        const auto name = path.stem();
        if (base.empty() || name.empty() || name == "." || name == "..")
            return {};
        return base / name / "asio-v1.json";
    }

    std::optional<double> totalLatencyMs(const StreamReport& report) noexcept
    {
        if (! report.inputMs.has_value() || ! report.outputMs.has_value())
            return std::nullopt;
        if (! std::isfinite(*report.inputMs) || ! std::isfinite(*report.outputMs) || *report.inputMs < 0.0
            || *report.outputMs < 0.0)
            return std::nullopt;
        return *report.inputMs + *report.outputMs;
    }

    std::vector<int> availableOutputPairStarts(const AsioDeviceDescriptor& device)
    {
        std::vector<int> starts;
        if (! device.isAsio || device.maxOutputChannels < 2)
            return starts;
        for (int first = 1; first <= device.maxOutputChannels - 1; first += 2)
            starts.push_back(first);
        return starts;
    }

    const AsioDeviceDescriptor* findUniqueAsioDevice(std::span<const AsioDeviceDescriptor> devices,
                                                     std::string_view driverName) noexcept
    {
        if (driverName.empty())
            return nullptr;
        const AsioDeviceDescriptor* match = nullptr;
        size_t count = 0;
        for (const auto& device : devices)
        {
            if (device.isAsio && device.name == driverName)
            {
                match = &device;
                ++count;
            }
        }
        return count == 1 ? match : nullptr;
    }

    bool isDraftValid(const AudioSettings& draft, std::span<const AsioDeviceDescriptor> devices) noexcept
    {
        if (draft.frames < minAudioFrames || draft.frames > maxAudioFrames)
            return false;
        if (! validAudioInput(draft.input, draft.stereoInput))
            return false;
        if (draft.firstOutput < 1 || (draft.firstOutput % 2) != 1)
            return false;
        const AsioDeviceDescriptor* dev = findUniqueAsioDevice(devices, draft.driver);
        if (dev == nullptr || dev->index < 0)
            return false;
        return dev->maxInputChannels >= draft.input + (draft.stereoInput ? 1 : 0) && dev->maxOutputChannels >= 2
               && draft.firstOutput <= dev->maxOutputChannels - 1;
    }

    DialogActions dialogActions(const AsioSessionController& controller, const AudioSettings& draft) noexcept
    {
        DialogActions actions {};
        if (controller.busy() || std::holds_alternative<Preserved>(controller.playback())
            || std::holds_alternative<Closed>(controller.playback()))
        {
            actions.canCancel = ! controller.busy();
            return actions;
        }
        actions.canCancel = true;
        if (std::holds_alternative<Starting>(controller.playback()))
            return actions;
        actions.canApply = isDraftValid(draft, controller.devices());
        actions.canRetry = std::holds_alternative<Idle>(controller.playback());
        if (const auto* playing = std::get_if<Playing>(&controller.playback()))
            actions.canOpenPanel = (playing->current.driver == draft.driver);
        return actions;
    }

    AsioSessionController::AsioSessionController(AsioSessionHooks hooks) : hooks_(std::move(hooks)) {}

    std::optional<StreamReport> AsioSessionController::report() const noexcept
    {
        if (! active_.has_value())
            return std::nullopt;
        if (std::holds_alternative<Playing>(playback_) || std::holds_alternative<Starting>(playback_))
            return active_->report;
        return std::nullopt;
    }

    void AsioSessionController::setIdleError(std::string error)
    {
        if (std::holds_alternative<Idle>(playback_))
        {
            playback_ = Idle { .error = std::move(error) };
            notifyStateChanged();
        }
    }

    void AsioSessionController::refreshDeviceList()
    {
        if (inTransition_ || inPanel_ || exitLatched_ || shutdownDone_ || ! std::holds_alternative<Idle>(playback_))
            return;
        if (! hooks_.refreshDevices)
            return;
        std::vector<AsioDeviceDescriptor> refreshed;
        std::string error;
        if (hooks_.refreshDevices(refreshed, error))
        {
            devices_ = std::move(refreshed);
        }
        else
        {
            devices_.clear();
            if (! error.empty())
                playback_ = Idle { .error = std::move(error) };
        }
        notifyStateChanged();
    }

    void AsioSessionController::notifyStateChanged()
    {
        if (hooks_.onStateChanged)
            hooks_.onStateChanged();
    }

    void AsioSessionController::enterIdle(std::string error)
    {
        savePending_ = false;
        fromInvalidation_ = false;
        playback_ = Idle { .error = std::move(error) };
        notifyStateChanged();
    }

    void AsioSessionController::enterPreserved(std::string error)
    {
        savePending_ = false;
        fromInvalidation_ = false;
        result_.preservedCallbackResources = true;
        if (result_.exitCode == 0)
            result_.exitCode = 1;
        if (result_.error.empty())
            result_.error = error;
        playback_ = Preserved { .error = std::move(error) };
        exitLatched_ = true;
        if (hooks_.cancelTimer)
            hooks_.cancelTimer();
        if (hooks_.onFatalShutdown)
            hooks_.onFatalShutdown();
        notifyStateChanged();
    }

    bool AsioSessionController::teardownActiveAttempt(bool isAbortPath)
    {
        if (! active_.has_value())
        {
            if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
            {
                enterPreserved("ASIO backend entered preserved state");
                return false;
            }
            return true;
        }

        if (active_->stats != nullptr)
            active_->stats->muted.store(true, std::memory_order_release);
        if (active_->gate != nullptr)
            active_->gate->beginShutdown();

        if (active_->startAttempted)
        {
            if (isAbortPath)
            {
                const std::optional<bool> stopped =
                    hooks_.isStreamStopped ? hooks_.isStreamStopped() : std::optional<bool>(false);
                if (! stopped.has_value())
                {
                    enterPreserved("ASIO stream stop state unknown after failed start; preserving resources");
                    return false;
                }
                if (! *stopped)
                {
                    const bool aborted = hooks_.abortAttempt ? hooks_.abortAttempt() : false;
                    if (! aborted)
                    {
                        enterPreserved("failed to abort ASIO stream after failed start; preserving resources");
                        return false;
                    }
                }
            }
            else
            {
                const bool stopped = hooks_.stopAttempt ? hooks_.stopAttempt() : true;
                if (! stopped)
                {
                    enterPreserved("failed to stop ASIO stream cleanly; preserving callback-owned resources");
                    return false;
                }
            }
        }

        bool closePreserved = false;
        const bool closed = hooks_.closeAttempt ? hooks_.closeAttempt(closePreserved) : true;
        if (! closed || closePreserved || (hooks_.isBackendPreserved && hooks_.isBackendPreserved()))
        {
            enterPreserved("failed to close ASIO stream cleanly; preserving callback-owned resources");
            return false;
        }

        if (active_->startAttempted && active_->gate != nullptr)
        {
            if (hooks_.beforeGateDrain)
                hooks_.beforeGateDrain();
            active_->gate->waitForCallbacksToFinish();
        }

        if (hooks_.destroyAttemptState)
            hooks_.destroyAttemptState();
        active_.reset();
        return true;
    }

    void AsioSessionController::handleCandidateFailure(const std::optional<AudioSettings>& rollback, std::string error)
    {
        if (exitLatched_ || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;

        if (rollback.has_value())
        {
            const std::string primaryError = std::move(error);
            startCandidate(*rollback, std::nullopt, false, false);
            if (auto* idle = std::get_if<Idle>(&playback_))
            {
                idle->error = primaryError + " (rollback also failed: " + idle->error + ')';
                notifyStateChanged();
            }
            else if (std::holds_alternative<Starting>(playback_))
            {
                lastPanelError_ = primaryError + " (reverted to previous settings)";
                notifyStateChanged();
            }
            return;
        }

        enterIdle(std::move(error));
    }

    void AsioSessionController::startCandidate(const AudioSettings& candidate, std::optional<AudioSettings> rollback,
                                               bool saveOnConfirm, bool fromInvalidation)
    {
        if (exitLatched_ || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;

        if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
        {
            enterPreserved("ASIO backend entered preserved state");
            return;
        }

        std::string error;
        if (hooks_.refreshDevices)
        {
            std::vector<AsioDeviceDescriptor> refreshed;
            if (! hooks_.refreshDevices(refreshed, error))
            {
                devices_.clear();
                if (exitLatched_)
                    return;
                handleCandidateFailure(rollback,
                                       error.empty() ? "failed to refresh ASIO device list" : std::move(error));
                return;
            }
            devices_ = std::move(refreshed);
            if (exitLatched_)
                return;
        }

        SelectedAsioDevice selected;
        std::array<int, 2> selectors { 0, 1 };
        try
        {
            if (candidate.frames < minAudioFrames || candidate.frames > maxAudioFrames)
                throw std::invalid_argument("frames must be between 16 and 16384");
            selected = selectAsioDevice(devices_, candidate.driver, candidate.input, candidate.stereoInput);
            const AsioDeviceDescriptor* descriptor = findUniqueAsioDevice(devices_, candidate.driver);
            if (descriptor == nullptr)
                throw std::runtime_error("ASIO driver \"" + candidate.driver + "\" was not found");
            selectors = outputSelectors(*descriptor, candidate.firstOutput);
        }
        catch (const std::exception& ex)
        {
            handleCandidateFailure(rollback, ex.what());
            return;
        }

        const unsigned long preOpenGen = hooks_.generation ? hooks_.generation() : 0UL;
        AsioAttempt attempt;
        attempt.id = nextAttemptId_++;
        attempt.startGeneration = preOpenGen;

        bool openPreserved = false;
        if (hooks_.openAttempt && ! hooks_.openAttempt(candidate, selected, selectors, attempt, openPreserved, error))
        {
            if (openPreserved || (hooks_.isBackendPreserved && hooks_.isBackendPreserved()))
            {
                enterPreserved(error.empty() ? "ASIO stream open disposal failed; preserving resources"
                                             : std::move(error));
                return;
            }
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, error.empty() ? "failed to open ASIO stream" : std::move(error));
            return;
        }

        active_ = attempt;
        if (exitLatched_)
        {
            (void)teardownActiveAttempt(false);
            return;
        }

        bool prepareOk = true;
        if (hooks_.preparePlugin)
        {
            try
            {
                prepareOk = hooks_.preparePlugin(active_->report, candidate, *active_, error);
            }
            catch (const std::exception& ex)
            {
                prepareOk = false;
                if (error.empty())
                    error = ex.what();
            }
            catch (...)
            {
                prepareOk = false;
                if (error.empty())
                    error = "VST3 plugin preparation threw an unknown exception";
            }
        }
        if (! prepareOk)
        {
            if (! teardownActiveAttempt(false))
                return;
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, error.empty() ? "failed to configure VST3 plugin" : std::move(error));
            return;
        }
        if (exitLatched_)
        {
            (void)teardownActiveAttempt(false);
            return;
        }

        if (hooks_.generation && hooks_.generation() != active_->startGeneration)
        {
            if (! teardownActiveAttempt(false))
                return;
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, "ASIO driver configuration changed before stream start");
            return;
        }

        active_->startAttempted = true;
        if (hooks_.startAttempt && ! hooks_.startAttempt(*active_, error))
        {
            if (! teardownActiveAttempt(true))
                return;
            if (exitLatched_)
                return;
            handleCandidateFailure(rollback, error.empty() ? "failed to start ASIO stream" : std::move(error));
            return;
        }
        if (exitLatched_)
        {
            (void)teardownActiveAttempt(false);
            return;
        }

        const uint64_t now = hooks_.nowMs ? hooks_.nowMs() : 0;
        active_->startedAtMs = now;
        active_->lastProgressAtMs = now;
        active_->lastProcessedBlocks = 0;
        savePending_ = saveOnConfirm;
        fromInvalidation_ = fromInvalidation;
        playback_ = Starting { .candidate = candidate, .rollback = std::move(rollback) };
        notifyStateChanged();
    }

    void AsioSessionController::apply(const AudioSettings& candidate)
    {
        if (inTransition_ || inPanel_ || exitLatched_ || shutdownDone_ || std::holds_alternative<Starting>(playback_)
            || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;

        struct TransitionGuard
        {
            bool& flag;
            ~TransitionGuard() noexcept { flag = false; }
        } guard { .flag = inTransition_ };
        inTransition_ = true;
        fromInvalidation_ = false;
        lastPanelError_.clear();
        lastSaveError_.clear();

        if (const auto* playing = std::get_if<Playing>(&playback_))
        {
            // Validate cached selection before disrupting active audio.
            try
            {
                if (candidate.frames < minAudioFrames || candidate.frames > maxAudioFrames)
                    throw std::invalid_argument("frames must be between 16 and 16384");
                (void)selectAsioDevice(devices_, candidate.driver, candidate.input, candidate.stereoInput);
                const AsioDeviceDescriptor* descriptor = findUniqueAsioDevice(devices_, candidate.driver);
                if (descriptor == nullptr)
                    throw std::runtime_error("ASIO driver \"" + candidate.driver + "\" was not found");
                (void)outputSelectors(*descriptor, candidate.firstOutput);
            }
            catch (const std::exception& ex)
            {
                lastPanelError_ = ex.what();
                notifyStateChanged();
                return;
            }

            const AudioSettings previous = playing->current;
            if (! teardownActiveAttempt(false))
                return;
            startCandidate(candidate, previous, hooks_.persistConfirmed, false);
            return;
        }

        startCandidate(candidate, std::nullopt, hooks_.persistConfirmed, false);
    }

    void AsioSessionController::panel(std::string_view driver)
    {
        if (inTransition_ || inPanel_ || exitLatched_ || shutdownDone_ || std::holds_alternative<Preserved>(playback_)
            || std::holds_alternative<Closed>(playback_))
            return;

        const auto* playing = std::get_if<Playing>(&playback_);
        if (playing == nullptr || ! active_.has_value() || playing->current.driver != driver)
        {
            lastPanelError_ = "ASIO Control Panel requires the selected driver to be actively playing";
            notifyStateChanged();
            return;
        }

        const AudioSettings current = playing->current;
        inPanel_ = true;
        fromInvalidation_ = false;
        panelInvalidated_ = false;
        panelFatal_ = false;
        lastPanelError_.clear();
        notifyStateChanged();

        std::string panelError;
        const bool panelOk = hooks_.openControlPanel ? hooks_.openControlPanel(panelError) : false;

        // Keep controller guarded (busy) seamlessly from openControlPanel
        // through every post-panel vendor query and any reopen so nested ticks
        // or actions can never tear down or replace active_ mid-reconciliation.
        struct TransitionGuard
        {
            bool& flag;
            ~TransitionGuard() noexcept { flag = false; }
        } guard { .flag = inTransition_ };
        inTransition_ = true;
        inPanel_ = false;

        if (! panelOk)
            lastPanelError_ = panelError.empty() ? "ASIO Control Panel failed" : std::move(panelError);

        auto abortIfExitedOrPreserved = [&]() -> bool
        {
            if (exitLatched_ || shutdownDone_)
            {
                notifyStateChanged();
                return true;
            }
            if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
            {
                enterPreserved("ASIO backend entered preserved state during control panel");
                return true;
            }
            return false;
        };

        auto checkAtomicSignals = [&](const AsioAttempt& attempt) -> bool
        {
            if (panelInvalidated_ || panelFatal_)
                return true;
            if (hooks_.generation && hooks_.generation() != attempt.startGeneration)
                return true;
            if (attempt.stats != nullptr && attempt.stats->fatalError.load(std::memory_order_acquire))
                return true;
            return false;
        };

        if (abortIfExitedOrPreserved() || ! active_.has_value())
        {
            if (! exitLatched_ && ! shutdownDone_ && ! std::holds_alternative<Preserved>(playback_))
                notifyStateChanged();
            return;
        }

        bool needsReopen = checkAtomicSignals(*active_);
        if (! needsReopen && hooks_.isStreamActive)
        {
            const auto streamActive = hooks_.isStreamActive();
            if (abortIfExitedOrPreserved() || ! active_.has_value())
                return;
            if (! streamActive.has_value() || ! *streamActive || checkAtomicSignals(*active_))
                needsReopen = true;
        }

        if (! active_.has_value())
            return;
        double queriedRate = active_->report.rate;
        bool hasQueriedRate = false;
        if (! needsReopen && hooks_.queryLiveRate)
        {
            double liveRate = 0.0;
            const bool rateOk = hooks_.queryLiveRate(liveRate);
            if (abortIfExitedOrPreserved() || ! active_.has_value())
                return;
            if (! rateOk || ! std::isfinite(liveRate) || liveRate <= 0.0
                || std::fabs(liveRate - active_->report.rate) > 1e-3 || checkAtomicSignals(*active_))
            {
                needsReopen = true;
            }
            else
            {
                queriedRate = liveRate;
                hasQueriedRate = true;
            }
        }

        if (needsReopen)
        {
            if (active_.has_value() && active_->stats != nullptr)
                active_->stats->muted.store(true, std::memory_order_release);
            if (! teardownActiveAttempt(false))
                return;
            if (exitLatched_ || shutdownDone_)
                return;
            startCandidate(current, std::nullopt, false, true);
            return;
        }

        if (! active_.has_value())
            return;
        if (hasQueriedRate)
            active_->report.rate = queriedRate;
        if (hooks_.refreshLiveReport)
        {
            hooks_.refreshLiveReport(active_->report);
            if (abortIfExitedOrPreserved() || ! active_.has_value())
                return;
            if (checkAtomicSignals(*active_))
            {
                if (active_->stats != nullptr)
                    active_->stats->muted.store(true, std::memory_order_release);
                if (! teardownActiveAttempt(false))
                    return;
                if (exitLatched_ || shutdownDone_)
                    return;
                startCandidate(current, std::nullopt, false, true);
                return;
            }
        }
        if (! active_.has_value())
            return;
        const uint64_t now = hooks_.nowMs ? hooks_.nowMs() : 0;
        active_->lastProgressAtMs = now;
        if (active_->stats != nullptr)
            active_->lastProcessedBlocks = active_->stats->processedBlocks.load(std::memory_order_acquire);
        notifyStateChanged();
    }

    void AsioSessionController::tick()
    {
        if (inTransition_ || exitLatched_ || shutdownDone_ || ! active_.has_value()
            || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_)
            || std::holds_alternative<Idle>(playback_))
            return;

        if (inPanel_)
        {
            // During a vendor modal control panel, latch lock-free atomic
            // signals only; defer driver queries (queryLiveRate /
            // isStreamActive) until openControlPanel returns.
            if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
                panelFatal_ = true;
            if (hooks_.generation && hooks_.generation() != active_->startGeneration)
                panelInvalidated_ = true;
            if (active_->stats != nullptr && active_->stats->fatalError.load(std::memory_order_acquire))
                panelFatal_ = true;
            return;
        }

        if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
        {
            enterPreserved("ASIO backend entered preserved state");
            return;
        }

        struct TransitionGuard
        {
            bool& flag;
            ~TransitionGuard() noexcept { flag = false; }
        } guard { .flag = inTransition_ };
        inTransition_ = true;

        const std::optional<bool> streamActive =
            hooks_.isStreamActive ? hooks_.isStreamActive() : std::optional<bool>(true);
        if (exitLatched_ || shutdownDone_ || ! active_.has_value())
            return;
        const uint64_t processed =
            active_->stats != nullptr ? active_->stats->processedBlocks.load(std::memory_order_acquire) : 0;
        const uint64_t now = hooks_.nowMs ? hooks_.nowMs() : 0;
        if (exitLatched_ || shutdownDone_ || ! active_.has_value())
            return;
        if (hooks_.isBackendPreserved && hooks_.isBackendPreserved())
        {
            enterPreserved("ASIO backend entered preserved state");
            return;
        }
        const bool invalidated = hooks_.generation && hooks_.generation() != active_->startGeneration;
        const bool fatal = active_->stats != nullptr && active_->stats->fatalError.load(std::memory_order_acquire);
        const bool inactiveOrError = ! streamActive.has_value() || ! *streamActive;

        if (const auto* starting = std::get_if<Starting>(&playback_))
        {
            const AudioSettings candidate = starting->candidate;
            const std::optional<AudioSettings> rollback = starting->rollback;

            if (invalidated)
            {
                if (active_->stats != nullptr)
                    active_->stats->muted.store(true, std::memory_order_release);
                if (! teardownActiveAttempt(false))
                    return;
                handleCandidateFailure(rollback, "ASIO driver configuration changed while starting");
                return;
            }

            if (fatal || inactiveOrError)
            {
                if (fatal)
                    result_.callbackFailed = true;
                if (! teardownActiveAttempt(false))
                    return;
                handleCandidateFailure(rollback, fatal ? "ASIO audio callback encountered a fatal error"
                                                       : "ASIO stream became inactive before audio started");
                return;
            }

            if (processed > 0)
            {
                if (exitLatched_)
                    return;
                const bool shouldSave = savePending_;
                savePending_ = false;
                active_->lastProcessedBlocks = processed;
                active_->lastProgressAtMs = now;
                playback_ = Playing { .current = candidate };
                hasPlayed_ = true;
                if (shouldSave && hooks_.save)
                {
                    std::string saveError;
                    if (! hooks_.save(candidate, saveError))
                    {
                        lastSaveError_ = saveError.empty() ? "failed to save ASIO settings" : std::move(saveError);
                        if (hooks_.onSaveError)
                            hooks_.onSaveError();
                    }
                }
                notifyStateChanged();
                return;
            }

            if (now >= active_->startedAtMs && (now - active_->startedAtMs) >= hooks_.progressTimeoutMs)
            {
                result_.timedOutWaitingForCallback = true;
                if (! teardownActiveAttempt(false))
                    return;
                handleCandidateFailure(rollback, "no processed ASIO audio block arrived within "
                                                     + std::to_string(hooks_.progressTimeoutMs) + " ms");
                return;
            }
            return;
        }

        if (const auto* playing = std::get_if<Playing>(&playback_))
        {
            const AudioSettings current = playing->current;
            if (invalidated)
            {
                if (active_->stats != nullptr)
                    active_->stats->muted.store(true, std::memory_order_release);
                const bool alreadyReopened = fromInvalidation_;
                if (! teardownActiveAttempt(false))
                    return;
                if (exitLatched_)
                    return;
                if (! alreadyReopened)
                    startCandidate(current, std::nullopt, false, true);
                else
                    enterIdle("ASIO driver repeatedly invalidated playback; click Retry to reconnect");
                return;
            }

            if (fatal || inactiveOrError)
            {
                if (fatal)
                    result_.callbackFailed = true;
                if (! teardownActiveAttempt(false))
                    return;
                enterIdle(fatal ? "ASIO audio callback encountered a fatal error"
                                : "ASIO audio device stopped unexpectedly");
                return;
            }

            if (processed > active_->lastProcessedBlocks)
            {
                active_->lastProcessedBlocks = processed;
                active_->lastProgressAtMs = now;
                return;
            }

            if (now >= active_->lastProgressAtMs && (now - active_->lastProgressAtMs) >= hooks_.progressTimeoutMs)
            {
                result_.timedOutWaitingForCallback = true;
                if (! teardownActiveAttempt(false))
                    return;
                enterIdle("ASIO audio stalled (no processed block for " + std::to_string(hooks_.progressTimeoutMs)
                          + " ms)");
            }
        }
    }

    void AsioSessionController::failAndClose(std::string error)
    {
        if (std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;
        if (result_.exitCode == 0)
            result_.exitCode = 1;
        if (result_.error.empty() && ! error.empty())
            result_.error = std::move(error);
        requestClose();
    }

    void AsioSessionController::requestClose()
    {
        if (exitLatched_ || std::holds_alternative<Preserved>(playback_) || std::holds_alternative<Closed>(playback_))
            return;
        exitLatched_ = true;
        if (hooks_.onFatalShutdown)
            hooks_.onFatalShutdown();
    }

    void AsioSessionController::shutdown()
    {
        if (shutdownDone_)
            return;
        shutdownDone_ = true;
        exitLatched_ = true;

        if (std::holds_alternative<Preserved>(playback_))
            return;

        if (hooks_.cancelTimer)
            hooks_.cancelTimer();
        if (hooks_.onFatalShutdown)
            hooks_.onFatalShutdown();

        if (! teardownActiveAttempt(false))
            return;

        // Only a confirmed session with fully drained callbacks owns a final snapshot.
        if (hasPlayed_ && result_.exitCode == 0 && hooks_.savePluginState)
            hooks_.savePluginState();
        if (hooks_.closeEditor)
            hooks_.closeEditor();
        if (hooks_.destroyPlugin)
            hooks_.destroyPlugin();
        if (hooks_.terminateAudioBackend)
            hooks_.terminateAudioBackend();
        if (hooks_.uninitOle)
            hooks_.uninitOle();
        playback_ = Closed {};
    }

    SessionFinish finishAsioSession(AsioSessionController& controller, int fallbackExitCode)
    {
        controller.shutdown();
        const AsioSessionResult result = controller.result();
        const bool preserve =
            std::holds_alternative<Preserved>(controller.playback()) || result.preservedCallbackResources;
        int code = result.exitCode;
        if (code == 0)
            code = preserve ? 1 : fallbackExitCode;
        return SessionFinish {
            .exitCode = code,
            .preservePlayer = preserve,
            .error = result.error,
        };
    }

    void applySettingsDialogDismiss(bool ownerlessRecovery, bool dismissedByCancel, bool dialogFailed,
                                    AsioSessionController& controller)
    {
        if (! ownerlessRecovery)
            return;
        if (dialogFailed || dismissedByCancel || ! std::holds_alternative<Playing>(controller.playback()))
            controller.requestClose();
    }
} // namespace soundor::vst3host
