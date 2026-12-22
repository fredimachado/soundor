// Hardware-free unit tests for ASIO argument parsing, device selection,
// callback rendering, and lifecycle teardown.
#include "AsioCore.h"
#include "AsioPublication.h"
#if defined(SOUNDOR_VST3_HOST_HAS_ASIO)
    #include "AsioSettingsDialog.h"
#endif
#include "Json.h"
#include "SessionStorage.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#endif

#if defined(SOUNDOR_VST3_HOST_HAS_ASIO)
    #include "AsioSettingsDialog.h"
    #include "AsioToolbar.h"

    #include <commctrl.h>
#endif

using namespace soundor::vst3host;

namespace
{
    int failures = 0;

    void check(bool condition, const char* what, int line)
    {
        if (! condition)
        {
            std::fprintf(stderr, "FAILED (line %d): %s\n", line, what);
            ++failures;
        }
    }
#define CHECK(condition) check((condition), #condition, __LINE__)

    bool approx(float a, float b, float eps = 1e-5F)
    {
        return std::fabs(a - b) <= eps;
    }

    template <typename Exception, typename F>
    bool throws(F&& fn)
    {
        try
        {
            fn();
        }
        catch (const Exception&)
        {
            return true;
        }
        catch (...)
        {
            return false;
        }
        return false;
    }

    void testParseAsio()
    {
        const std::array<std::string_view, 6> bare { "--asio", "fx.vst3", "device", "1", "64", "--no-toolbar" };
        CHECK(! std::get<Play>(parseAsio(bare)).toolbar);
        const std::array<std::string_view, 5> restoreArgs { "--asio-settings", "fx.vst3", "--no-toolbar", "--frames",
                                                            "64" };
        const auto hidden = std::get<Restore>(parseAsio(restoreArgs));
        CHECK(! hidden.toolbar && hidden.frames == 64);
        const std::array<std::string_view, 4> duplicate { "--asio-settings", "fx.vst3", "--no-toolbar",
                                                          "--no-toolbar" };
        CHECK(throws<std::invalid_argument>([&] { (void)parseAsio(duplicate); }));

        // Valid --asio-list
        {
            const std::array<std::string_view, 1> args { "--asio-list" };
            const Request req = parseAsio(args);
            CHECK(std::holds_alternative<List>(req));
        }

        // Valid --asio
        {
            const std::array<std::string_view, 5> args { "--asio", "D:/plugins/Example.vst3", "Example ASIO", "2",
                                                         "128" };
            const Request req = parseAsio(args);
            CHECK(std::holds_alternative<Play>(req));
            if (const auto* play = std::get_if<Play>(&req))
            {
                CHECK(play->bundle == "D:/plugins/Example.vst3");
                CHECK(play->driver == "Example ASIO");
                CHECK(play->input == 2);
                CHECK(play->frames == 128);
                CHECK(play->toolbar);
            }
        }

        // Valid boundary values (input 1, frames 16 and 16384)
        {
            const std::array<std::string_view, 5> low { "--asio", "a.vst3", "Driver", "1", "16" };
            const auto playLow = std::get<Play>(parseAsio(low));
            CHECK(playLow.input == 1);
            CHECK(playLow.frames == 16);

            const std::array<std::string_view, 5> high { "--asio", "a.vst3", "Driver", "64", "16384" };
            const auto playHigh = std::get<Play>(parseAsio(high));
            CHECK(playHigh.input == 64);
            CHECK(playHigh.frames == 16384);
        }

        // Reject empty and unknown flags
        CHECK(throws<std::invalid_argument>([] { (void)parseAsio({}); }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 1> args { "--headless" };
                (void)parseAsio(args);
            }));

        // Reject extra arguments after --asio-list
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 2> args { "--asio-list", "extra" };
                (void)parseAsio(args);
            }));

        // Reject missing arguments for --asio
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio", "a.vst3", "Driver", "2" };
                (void)parseAsio(args);
            }));

        // Reject extra arguments for --asio
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 6> args { "--asio", "a.vst3", "Driver", "2", "128", "extra" };
                (void)parseAsio(args);
            }));

        // Reject empty bundle or driver
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 5> args { "--asio", "", "Driver", "2", "128" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 5> args { "--asio", "a.vst3", "", "2", "128" };
                (void)parseAsio(args);
            }));

        // Reject trailing junk, leading whitespace, signs, and non-numeric input/frames
        for (const std::string_view badInput : { "2abc", "2 ", " 2", "+2", "-1", "0", "1025", "999999999999", "" })
        {
            const std::array<std::string_view, 5> args { "--asio", "a.vst3", "Driver", badInput, "128" };
            CHECK(throws<std::invalid_argument>([&] { (void)parseAsio(args); }));
        }
        for (const std::string_view badFrames :
             { "128ms", "128 ", " 128", "+128", "-128", "0", "15", "16385", "999999999999", "" })
        {
            const std::array<std::string_view, 5> args { "--asio", "a.vst3", "Driver", "2", badFrames };
            CHECK(throws<std::invalid_argument>([&] { (void)parseAsio(args); }));
        }
    }

    void testSelectDevice()
    {
        const std::vector<AsioDeviceDescriptor> devices {
            { .index = 0,
              .name = "Example ASIO",
              .isAsio = false,
              .maxInputChannels = 4,
              .maxOutputChannels = 4 }, // Wrong backend (e.g. WASAPI) with same name
            { .index = 1,
              .name = "Example ASIO",
              .isAsio = true,
              .maxInputChannels = 2,
              .maxOutputChannels = 2 }, // Valid ASIO device
            { .index = 2,
              .name = "MonoIn ASIO",
              .isAsio = true,
              .maxInputChannels = 1,
              .maxOutputChannels = 2 }, // Single-input ASIO device
            { .index = 3,
              .name = "MonoOut ASIO",
              .isAsio = true,
              .maxInputChannels = 2,
              .maxOutputChannels = 1 }, // Insufficient outputs
            { .index = 4,
              .name = "Dup ASIO",
              .isAsio = true,
              .maxInputChannels = 2,
              .maxOutputChannels = 2 }, // Duplicate ASIO name #1
            { .index = 5,
              .name = "Dup ASIO",
              .isAsio = true,
              .maxInputChannels = 4,
              .maxOutputChannels = 4 }, // Duplicate ASIO name #2
            { .index = 6,
              .name = "WASAPI Only",
              .isAsio = false,
              .maxInputChannels = 2,
              .maxOutputChannels = 2 }, // Wrong backend only
            { .index = 7,
              .name = "Quad ASIO",
              .isAsio = true,
              .maxInputChannels = 4,
              .maxOutputChannels = 4 }, // 4-input ASIO device
        };

        // List returns only ASIO devices
        const auto listed = listAsioDevices(devices);
        CHECK(listed.size() == 6);
        for (const auto& device : listed)
            CHECK(device.isAsio);

        // Selects exact ASIO device, ignoring non-ASIO device with same name
        {
            const auto selected = selectAsioDevice(devices, "Example ASIO", 2);
            CHECK(selected.index == 1);
            CHECK(selected.name == "Example ASIO");
            CHECK(selected.inputChannelCount == 2);
            CHECK(selected.outputChannelCount == 2);
            CHECK(selected.inputChannelIndex == 1);
        }

        // Single-input ASIO device opens 1 input channel when input=1
        {
            const auto selected = selectAsioDevice(devices, "MonoIn ASIO", 1);
            CHECK(selected.index == 2);
            CHECK(selected.inputChannelCount == 1);
            CHECK(selected.outputChannelCount == 2);
            CHECK(selected.inputChannelIndex == 0);
        }

        // 4-input ASIO device with input 3 opens 3 inputs and selects index 2
        {
            const auto pair = selectAsioDevice(devices, "Quad ASIO", 3, true);
            CHECK(pair.inputChannelCount == 4 && pair.inputChannelIndex == 2);
            CHECK(isDraftValid(AudioSettings { .driver = "Quad ASIO", .input = 3, .stereoInput = true }, devices));
            CHECK(! isDraftValid(AudioSettings { .driver = "MonoIn ASIO", .input = 1, .stereoInput = true }, devices));
            CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "MonoIn ASIO", 1, true); }));
            CHECK(throws<std::invalid_argument>([&] { (void)selectAsioDevice(devices, "Quad ASIO", 2, true); }));
            const auto selected = selectAsioDevice(devices, "Quad ASIO", 3);
            CHECK(selected.index == 7);
            CHECK(selected.inputChannelCount == 3);
            CHECK(selected.outputChannelCount == 2);
            CHECK(selected.inputChannelIndex == 2);
        }

        // Reject out-of-bounds input channel (input=2 on 1-input device, input=0)
        CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "MonoIn ASIO", 2); }));
        CHECK(throws<std::invalid_argument>([&] { (void)selectAsioDevice(devices, "Example ASIO", 0); }));

        // Reject insufficient output channels (< 2)
        CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "MonoOut ASIO", 1); }));

        // Reject wrong backend (WASAPI Only)
        CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "WASAPI Only", 1); }));

        // Reject missing driver
        CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "Missing ASIO", 1); }));

        // Reject ambiguous duplicate ASIO driver names
        CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "Dup ASIO", 1); }));

        // Reject empty driver name
        CHECK(throws<std::invalid_argument>([&] { (void)selectAsioDevice(devices, "", 1); }));
    }

    void testRestore()
    {
        // Minimal --asio-settings <bundle>
        {
            const std::array<std::string_view, 2> args { "--asio-settings", "D:/Example.vst3" };
            const Request req = parseAsio(args);
            CHECK(std::holds_alternative<Restore>(req));
            if (const auto* restore = std::get_if<Restore>(&req))
            {
                CHECK(restore->bundle == "D:/Example.vst3");
                CHECK(! restore->driver.has_value());
                CHECK(! restore->input.has_value());
                CHECK(! restore->frames.has_value());
                CHECK(restore->toolbar);
            }
        }

        // Full overrides in arbitrary order
        {
            const std::array<std::string_view, 8> args { "--asio-settings", "D:/Example.vst3", "--frames", "128",
                                                         "--driver",        "Example ASIO",    "--input",  "1" };
            const auto restore = std::get<Restore>(parseAsio(args));
            CHECK(restore.bundle == "D:/Example.vst3");
            CHECK(restore.driver == std::optional<std::string>("Example ASIO"));
            CHECK(restore.input == std::optional<int>(1));
            CHECK(restore.frames == std::optional<int>(128));
        }

        // Reject missing/empty bundle, unknown, mis-cased, repeated, incomplete, or bad override values
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 1> args { "--asio-settings" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 2> args { "--asio-settings", "" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--output", "1" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--Driver", "Test" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--FRAMES", "64" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 6> args { "--asio-settings", "a.vst3", "--frames", "64",
                                                             "--frames",        "128" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 6> args { "--asio-settings", "a.vst3", "--driver", "A",
                                                             "--driver",        "B" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 6> args {
                    "--asio-settings", "a.vst3", "--input", "1", "--input", "2"
                };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 3> args { "--asio-settings", "a.vst3", "--driver" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--driver", "" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--input", "2x" };
                (void)parseAsio(args);
            }));
        CHECK(throws<std::invalid_argument>(
            []
            {
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--frames", "12" };
                (void)parseAsio(args);
            }));

        // Resolve precedence: explicit overrides > saved settings > first-run defaults
        {
            const Restore bare {
                .bundle = "a.vst3", .driver = std::nullopt, .input = std::nullopt, .frames = std::nullopt
            };
            const AudioSettings fromMissing = resolve(bare, Missing {});
            CHECK(fromMissing.driver.empty());
            CHECK(fromMissing.input == 1);
            CHECK(resolve(bare, Missing {}, 256).frames == 256);
            CHECK(fromMissing.firstOutput == 1);
            CHECK(fromMissing.frames == 128);

            const AudioSettings saved { .driver = "Other ASIO", .input = 1, .firstOutput = 3, .frames = 64 };
            const AudioSettings fromSaved = resolve(bare, Saved { saved });
            CHECK(resolve(bare, Saved { saved }, 256).frames == 64);
            CHECK(fromSaved.driver == "Other ASIO");
            CHECK(fromSaved.input == 1);
            CHECK(fromSaved.firstOutput == 3);
            CHECK(fromSaved.frames == 64);

            // --frames 128 must override saved 64 while keeping saved driver/input/firstOutput
            const Restore framesOverride {
                .bundle = "a.vst3", .driver = std::nullopt, .input = std::nullopt, .frames = 128
            };
            const AudioSettings overridden = resolve(framesOverride, Saved { saved });
            CHECK(overridden.driver == "Other ASIO");
            CHECK(overridden.input == 1);
            CHECK(overridden.firstOutput == 3);
            CHECK(overridden.frames == 128);

            // Independent driver/input overrides over saved
            const Restore driverInput {
                .bundle = "a.vst3", .driver = "Example ASIO", .input = 2, .frames = std::nullopt
            };
            const AudioSettings partial = resolve(driverInput, Saved { saved });
            CHECK(partial.driver == "Example ASIO");
            CHECK(partial.input == 2);
            CHECK(partial.firstOutput == 3);
            CHECK(partial.frames == 64);

            // Invalid saved falls back to defaults plus explicit overrides
            const AudioSettings fromInvalid = resolve(framesOverride, Invalid { .error = "corrupt" });
            CHECK(fromInvalid.driver.empty());
            CHECK(fromInvalid.input == 1);
            CHECK(fromInvalid.firstOutput == 1);
            CHECK(fromInvalid.frames == 128);
        }
    }

    void testOutputSelectors()
    {
        const AsioDeviceDescriptor sixOut {
            .index = 0, .name = "Example ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 6
        };
        CHECK((outputSelectors(sixOut, 1) == std::array<int, 2> { 0, 1 }));
        CHECK((outputSelectors(sixOut, 3) == std::array<int, 2> { 2, 3 }));
        CHECK((outputSelectors(sixOut, 5) == std::array<int, 2> { 4, 5 }));
        CHECK(throws<std::runtime_error>([&] { (void)outputSelectors(sixOut, 7); }));

        const AsioDeviceDescriptor oddOut {
            .index = 1, .name = "Odd ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 5
        };
        CHECK((outputSelectors(oddOut, 1) == std::array<int, 2> { 0, 1 }));
        CHECK((outputSelectors(oddOut, 3) == std::array<int, 2> { 2, 3 }));
        CHECK(throws<std::runtime_error>([&] { (void)outputSelectors(oddOut, 5); }));

        // Invalid starts: non-positive, even, signed overflow, non-ASIO, too few outputs
        for (const int badStart : { 0, -1, -3, 2, 4, std::numeric_limits<int>::max() })
            CHECK(throws<std::invalid_argument>([&] { (void)outputSelectors(sixOut, badStart); }));

        const AsioDeviceDescriptor nonAsio {
            .index = 2, .name = "WASAPI", .isAsio = false, .maxInputChannels = 2, .maxOutputChannels = 6
        };
        CHECK(throws<std::runtime_error>([&] { (void)outputSelectors(nonAsio, 1); }));

        const AsioDeviceDescriptor monoOut {
            .index = 3, .name = "MonoOut", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 1
        };
        CHECK(throws<std::runtime_error>([&] { (void)outputSelectors(monoOut, 1); }));
    }

    std::filesystem::path createPrivateTempDir()
    {
        const auto base = std::filesystem::temp_directory_path();
        static std::atomic<uint64_t> counter { 0 };
        std::random_device rd;
        const uint64_t seed = (static_cast<uint64_t>(rd()) << 32U)
                              ^ static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
            const auto candidate = base
                                   / ("soundor-asio-test-" + std::to_string(seed ^ (seq * 0x9E3779B97F4A7C15ULL)) + "-"
                                      + std::to_string(attempt));
#if defined(_WIN32)
            if (CreateDirectoryW(candidate.c_str(), nullptr) != 0)
                return candidate;
            if (GetLastError() != ERROR_ALREADY_EXISTS)
                throw std::runtime_error("failed to create private temp directory");
#else
            std::error_code ec;
            if (std::filesystem::create_directory(candidate, ec) && ! ec)
                return candidate;
            if (ec && ec != std::errc::file_exists)
                throw std::runtime_error("failed to create private temp directory");
#endif
        }
        throw std::runtime_error("exhausted private temp directory collision retries");
    }

    struct ExamplePlugin
    {
        std::vector<uint8_t> bytes { 1, 0, 42, 255, 9 };
        size_t split = 3;
        bool reject = false;
        int restores = 0;
        int fresh = 0;

        std::vector<uint8_t> getState(size_t& componentSize) const
        {
            componentSize = split;
            return bytes;
        }

        void setState(const uint8_t* component, size_t componentSize, const uint8_t* controller, size_t controllerSize)
        {
            ++restores;
            bytes.assign(component, component + componentSize);
            split = componentSize;
            if (reject)
                throw std::runtime_error("incompatible plugin state");
            bytes.insert(bytes.end(), controller, controller + controllerSize);
        }

        void recreate()
        {
            ++fresh;
            bytes = { 0 };
            split = 1;
        }
    };

    void testPluginSession(const std::filesystem::path& root)
    {
        const std::string firstId = "11223344556677889900AABBCCDDEEFF";
        const std::string otherId = "11223344556677889900AABBCCDDEE00";
        CHECK(throws<std::invalid_argument>([&] { PluginSession invalid(root, "../not-a-class"); }));
        CHECK(throws<std::invalid_argument>([&] { PluginSession invalid({}, firstId); }));

        ExamplePlugin original;
        PluginSession first(root, firstId);
        CHECK(first.restore(original).empty());
        CHECK(original.restores == 0);
        first.save(original);
        const auto file = root / (firstId + ".v1");
        CHECK(std::filesystem::is_regular_file(file));

        ExamplePlugin next;
        next.bytes.clear();
        PluginSession second(root, firstId);
        CHECK(second.restore(next).empty());
        CHECK(next.bytes == original.bytes && next.split == original.split && next.restores == 1);
        // A controller with no separate state must also round-trip.
        next.bytes = { 0, 4, 0 };
        next.split = next.bytes.size();
        second.save(next);
        ExamplePlugin reopened;
        PluginSession third(root, firstId);
        CHECK(third.restore(reopened).empty());
        CHECK(reopened.bytes == next.bytes && reopened.split == next.split);

        ExamplePlugin other;
        PluginSession independent(root, otherId);
        CHECK(independent.restore(other).empty() && other.restores == 0);
        independent.save(other);
        std::filesystem::copy_file(file, root / (otherId + ".v1"), std::filesystem::copy_options::overwrite_existing);
        CHECK(! independent.restore(other).empty() && other.restores == 0);

        ExamplePlugin broken;
        broken.bytes.clear();
        broken.split = 0;
        CHECK(throws<std::runtime_error>([&] { third.save(broken); }));
        broken.bytes = { 1, 2 };
        broken.split = 4;
        CHECK(throws<std::runtime_error>([&] { third.save(broken); }));
        CHECK(third.restore(reopened).empty() && reopened.bytes == next.bytes);

        // The component may already have been mutated when the controller rejects the state.
        ExamplePlugin incompatible;
        incompatible.reject = true;
        PluginSession rejected(root, firstId);
        CHECK(! rejected.restore(incompatible).empty());
        CHECK(incompatible.fresh == 1 && incompatible.bytes == std::vector<uint8_t> { 0 });
        rejected.save(incompatible);
        const auto backup = root / (firstId + ".v1.rejected");
        CHECK(std::filesystem::exists(backup));
        const auto recovered = root / "recovered";
        std::filesystem::create_directory(recovered);
        std::filesystem::copy_file(backup, recovered / file.filename());
        ExamplePlugin previous;
        PluginSession recovery(recovered, firstId);
        CHECK(recovery.restore(previous).empty() && previous.bytes == next.bytes);
        CHECK(third.restore(reopened).empty() && reopened.bytes == incompatible.bytes);

        // A damaged payload, a truncated header and an oversized file never reach the plugin.
        const int restores = reopened.restores;
        {
            std::ifstream input(file, std::ios::binary);
            std::ostringstream contents;
            contents << input.rdbuf();
            auto damaged = contents.str();
            input.close();
            damaged.at(damaged.size() - 1) = 'x';
            writeFileAtomically(file, damaged);
        }
        CHECK(! third.restore(reopened).empty());
        std::filesystem::resize_file(file, 2);
        CHECK(! third.restore(reopened).empty());
        const uintmax_t oversized = uintmax_t { 17 } * 1024 * 1024;
        std::filesystem::resize_file(file, oversized);
        CHECK(! third.restore(reopened).empty());
        CHECK(throws<std::runtime_error>([&] { third.save(reopened); }));
        CHECK(std::filesystem::file_size(file) == oversized);
        CHECK(reopened.restores == restores);
    }

#if defined(SOUNDOR_VST3_HOST_HAS_ASIO)
    void testToolbar(const std::filesystem::path& root);
#endif

    void testSettingsFile()
    {
        const auto root = createPrivateTempDir();
        std::error_code ec;
        struct TempCleanup
        {
            std::filesystem::path dir;
            ~TempCleanup() noexcept
            {
                try
                {
                    std::error_code ignore;
                    std::filesystem::remove_all(dir, ignore);
                }
                catch (...)
                {
                    std::fprintf(stderr, "soundor_vst3_host_asio_test: temp dir cleanup failed\n");
                }
            }
        } cleanup { .dir = root };

        testPluginSession(root / "sessions");
#if defined(SOUNDOR_VST3_HOST_HAS_ASIO)
        testToolbar(root / "zoom");
#endif
        const auto file = asioSettingsPath(root, "plugins/Effect.vst3");
        CHECK(file == root / "Effect" / "asio-v1.json");
        CHECK(file == asioSettingsPath(root, "elsewhere/Effect.vst3/"));
        CHECK(file != asioSettingsPath(root, "plugins/Other.vst3"));
        CHECK(asioSettingsPath({}, "plugins/Effect.vst3").empty());

        // Older mono preferences and stereo pairs share the same settings file.
        const AudioSettings pair { .driver = "Example ASIO", .input = 3, .stereoInput = true };
        const auto pairFile = file.parent_path() / "stereo.json";
        saveSettings(pairFile, pair);
        const auto savedPair = readSettings(pairFile);
        CHECK(std::get<AudioSettings>(savedPair) == pair);
        Restore request;
        request.bundle = "effect";
        CHECK(resolve(request, savedPair) == pair);
        request.input = 2;
        const auto overrideInput = resolve(request, savedPair);
        CHECK(! overrideInput.stereoInput && overrideInput.input == 2);
        CHECK(throws<std::invalid_argument>(
            [&] { saveSettings(pairFile, AudioSettings { .driver = "A", .input = 2, .stereoInput = true }); }));

        for (int periods : { 2, 3, 4 })
        {
            const AudioSettings alsa {
                .driver = "Test PCM", .stereoInput = true, .alsaPeriods = periods, .alsaRate = 44100
            };
            saveSettings(pairFile, alsa);
            CHECK(std::get<AudioSettings>(readSettings(pairFile)) == alsa);
        }
        CHECK(throws<std::invalid_argument>(
            [&] { saveSettings(pairFile, AudioSettings { .driver = "A", .alsaPeriods = 5 }); }));
        CHECK(throws<std::invalid_argument>(
            [&] { saveSettings(pairFile, AudioSettings { .driver = "A", .alsaRate = -1 }); }));

        // Missing file returns Missing
        CHECK(std::holds_alternative<Missing>(readSettings(file)));

        // Roundtrip save & load (including UTF-8 driver name)
        const AudioSettings first { .driver = "Example ASIO", .input = 2, .firstOutput = 3, .frames = 64 };
        saveSettings(file, first);
        {
            const Saved loaded = readSettings(file);
            CHECK(std::holds_alternative<AudioSettings>(loaded));
            if (const auto* s = std::get_if<AudioSettings>(&loaded))
            {
                CHECK(s->driver == "Example ASIO");
                CHECK(! s->stereoInput);
                CHECK(s->input == 2);
                CHECK(s->firstOutput == 3);
                CHECK(s->frames == 64);
                CHECK(s->alsaPeriods == 3);
                CHECK(s->alsaRate == 0);
            }
        }

        // Repeated save updates values and does not remove an unrelated abandoned sibling
        const auto abandoned = file.parent_path() / "asio-v1.json.tmp.abandoned";
        {
            std::ofstream out(abandoned, std::ios::binary);
            out << "keep-me";
        }
        const AudioSettings second { .driver = "Steinberg \xC3\xA9 ASIO", .input = 1, .firstOutput = 5, .frames = 128 };
        saveSettings(file, second);
        CHECK(std::filesystem::exists(abandoned));
        {
            const auto loaded = std::get<AudioSettings>(readSettings(file));
            CHECK(loaded.driver == "Steinberg \xC3\xA9 ASIO");
            CHECK(loaded.input == 1);
            CHECK(loaded.firstOutput == 5);
            CHECK(loaded.frames == 128);
        }

        // Refusals: malformed, null, extra, wrong-case, unsupported version, fractional, out-of-range, invalid UTF-8,
        // embedded NUL, oversized (> 16 KiB), directory
        auto writeRaw = [&](const std::filesystem::path& target, std::string_view bytes)
        {
            std::ofstream out(target, std::ios::binary);
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        };
        const auto badFile = root / "bad.json";
        const std::vector<std::string> invalidPayloads {
            "{not json",
            "null",
            "[]",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"stereoInput":true})",
            R"({"version":1,"driver":"A","input":1,"firstOutput":1,"frames":128,"stereoInput":1})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"extra":true})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"alsaPeriods":1})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"alsaPeriods":5})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"alsaPeriods":2.5})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"alsaRate":-1})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"alsaRate":44100.5})",
            R"({"Version":1,"driver":"A","input":2,"firstOutput":1,"frames":128})",
            R"({"version":2,"driver":"A","input":2,"firstOutput":1,"frames":128})",
            R"({"version":1.5,"driver":"A","input":2,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"","input":2,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":null,"input":2,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A\u0000B","input":2,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A","input":2.5,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A","input":0,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A","input":1025,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":2,"frames":128})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1.5,"frames":128})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128.5})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":15})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":16385})",
            R"({"version":1,"driver":"A","input":02,"firstOutput":1,"frames":128})",
            R"({"version":01,"driver":"A","input":2,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":01,"frames":128})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":0128})",
            R"({"version":1,"driver":"A","input":00,"firstOutput":1,"frames":128})",
            R"({"version":1,"driver":"A","input":-02,"firstOutput":1,"frames":128})",
            std::string(R"({"version":1,"driver":"bad)") + "\xFF\xFE" + R"(","input":2,"firstOutput":1,"frames":128})",
            std::string(R"({"version":1,"driver":")") + std::string(17000, 'a')
                + R"(","input":2,"firstOutput":1,"frames":128})",
        };
        for (const auto& payload : invalidPayloads)
        {
            writeRaw(badFile, payload);
            const Saved res = readSettings(badFile);
            CHECK(std::holds_alternative<Invalid>(res));
        }

        // Non-settings JSON protocol parser keeps existing permissive behavior unchanged.
        {
            const Json permissive = Json::parse(R"({"n":02})");
            CHECK(permissive.isObject());
            const Json* n = permissive.find("n");
            CHECK(n != nullptr && n->isNumber() && n->asNumber() == 2.0);
        }

        // Concurrent private temp directories never collide or delete each other's files.
        {
            std::atomic<int> concurrentFailures { 0 };
            auto worker = [&](int workerId)
            {
                try
                {
                    const auto privateDir = createPrivateTempDir();
                    struct Guard
                    {
                        std::filesystem::path dir;
                        ~Guard() noexcept
                        {
                            try
                            {
                                std::error_code ignore;
                                std::filesystem::remove_all(dir, ignore);
                            }
                            catch (...)
                            {
                                std::fprintf(stderr, "soundor_vst3_host_asio_test: worker cleanup failed\n");
                            }
                        }
                    } guard { .dir = privateDir };
                    const auto p = privateDir / "asio-v1.json";
                    const AudioSettings cfg {
                        .driver = "Concurrent ASIO " + std::to_string(workerId),
                        .input = 1 + (workerId % 2),
                        .firstOutput = 1,
                        .frames = 128,
                    };
                    saveSettings(p, cfg);
                    const Saved loaded = readSettings(p);
                    const auto* s = std::get_if<AudioSettings>(&loaded);
                    if (s == nullptr || ! (*s == cfg))
                        concurrentFailures.fetch_add(1, std::memory_order_relaxed);
                }
                catch (...)
                {
                    concurrentFailures.fetch_add(1, std::memory_order_relaxed);
                }
            };
            std::thread t1(worker, 1);
            std::thread t2(worker, 2);
            t1.join();
            t2.join();
            CHECK(concurrentFailures.load(std::memory_order_relaxed) == 0);
        }

        // Directory at settings path is rejected as Invalid
        const auto dirAsFile = root / "dir-as-settings";
        std::filesystem::create_directories(dirAsFile, ec);
        CHECK(std::holds_alternative<Invalid>(readSettings(dirAsFile)));

        // Invalid AudioSettings rejected before touching disk
        CHECK(throws<std::invalid_argument>(
            [&] { saveSettings(file, AudioSettings { .driver = "", .input = 2, .firstOutput = 1, .frames = 128 }); }));
        CHECK(throws<std::invalid_argument>(
            [&]
            { saveSettings(file, AudioSettings { .driver = "AXE", .input = 2, .firstOutput = 2, .frames = 128 }); }));

#if defined(_WIN32)
        // Denied replacement on Windows: lock existing file exclusively (shareMode = 0),
        // verify saveSettings fails, removes only its own temp file, and preserves previous data.
        {
            const auto lockedPath = root / "locked" / "asio-v1.json";
            const AudioSettings original { .driver = "Keep Me ASIO", .input = 2, .firstOutput = 1, .frames = 64 };
            saveSettings(lockedPath, original);
            const auto siblingKeep = lockedPath.parent_path() / "asio-v1.json.tmp.other";
            writeRaw(siblingKeep, "untouched");

            HANDLE lockHandle = CreateFileW(lockedPath.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                            FILE_ATTRIBUTE_NORMAL, nullptr);
            CHECK(lockHandle != INVALID_HANDLE_VALUE);
            if (lockHandle != INVALID_HANDLE_VALUE)
            {
                const AudioSettings replacement {
                    .driver = "Replaced ASIO", .input = 1, .firstOutput = 3, .frames = 256
                };
                CHECK(throws<std::runtime_error>([&] { saveSettings(lockedPath, replacement); }));
                CloseHandle(lockHandle);
            }

            // Previous file must be intact, abandoned sibling preserved, and no new temp file left behind.
            const auto after = std::get<AudioSettings>(readSettings(lockedPath));
            CHECK(after.driver == "Keep Me ASIO");
            CHECK(after.frames == 64);
            CHECK(std::filesystem::exists(siblingKeep));
            size_t fileCount = 0;
            for (const auto& entry : std::filesystem::directory_iterator(lockedPath.parent_path()))
            {
                (void)entry;
                ++fileCount;
            }
            CHECK(fileCount == 2); // lockedPath + siblingKeep only
        }
#endif
    }

    void testRender()
    {
        // 1. Distinct channels (input 1 vs input 2), short block, separate L/R,
        //    gain ramp from 0 -> 0.55, and extra-channel clearing.
        {
            constexpr size_t capacity = 128;
            constexpr size_t shortFrames = 32;
            Render state { .capacity = capacity, .gain = 0.0F };

            std::vector<float> in0(shortFrames, 0.9F);
            std::vector<float> in1(shortFrames, 0.4F);
            std::vector<float> out0(shortFrames, 77.0F);
            std::vector<float> out1(shortFrames, -77.0F);
            std::vector<float> out2(shortFrames, 88.0F);
            std::vector<float> out3(shortFrames, -88.0F);
            std::array<const float*, 2> ins { in0.data(), in1.data() };
            std::array<float*, 4> outs { out0.data(), out1.data(), out2.data(), out3.data() };

            auto fakeProcess = [&](InputChannels selected, std::span<float> left, std::span<float> right)
            {
                CHECK(selected.size() == 1);
                const std::span<const float> monoIn(selected[0], left.size());
                CHECK(monoIn.size() == shortFrames);
                // Confirm selected input is channel 2 (0.4F), NOT channel 1 (0.9F).
                for (float s : monoIn)
                    CHECK(approx(s, 0.4F));
                for (size_t i = 0; i < monoIn.size(); ++i)
                {
                    left[i] = monoIn[i];
                    right[i] = monoIn[i] * -0.5F;
                }
                return ProcessStatus::ok;
            };

            CHECK(render(state, ins, 1, outs, shortFrames, fakeProcess));

            // Extra outputs 2 and 3 must be completely cleared.
            for (size_t i = 0; i < shortFrames; ++i)
            {
                CHECK(out2[i] == 0.0F);
                CHECK(out3[i] == 0.0F);
            }

            // First block must ramp monotonically from near 0 (not jump immediately to 0.55).
            CHECK(out0[0] > 0.0F);
            CHECK(out0[0] < 0.4F * asioMonitorTargetGain);
            CHECK(out0[shortFrames - 1] > out0[0]);
            // L and R must remain separate and opposite-signed.
            CHECK(out1[0] < 0.0F);
            CHECK(approx(out1[shortFrames - 1], -0.5F * out0[shortFrames - 1]));

            // Run enough full blocks for gain to reach target 0.55 and settle.
            std::vector<float> fullIn0(capacity, -0.8F);
            std::vector<float> fullIn1(capacity, 0.5F);
            std::vector<float> fullOut0(capacity, 9.0F);
            std::vector<float> fullOut1(capacity, 9.0F);
            std::array<const float*, 2> fullIns { fullIn0.data(), fullIn1.data() };
            std::array<float*, 2> fullOuts { fullOut0.data(), fullOut1.data() };

            for (int block = 0; block < 4; ++block)
            {
                CHECK(render(state, fullIns, 1, fullOuts, capacity,
                             [](InputChannels selected, std::span<float> l, std::span<float> r)
                             {
                                 const std::span<const float> mono(selected[0], l.size());
                                 for (size_t i = 0; i < mono.size(); ++i)
                                 {
                                     l[i] = mono[i];
                                     r[i] = mono[i] * 0.5F;
                                 }
                                 return ProcessStatus::ok;
                             }));
            }
            CHECK(approx(state.gain, asioMonitorTargetGain));
            CHECK(approx(fullOut0[capacity - 1], 0.5F * asioMonitorTargetGain));
            CHECK(approx(fullOut1[capacity - 1], 0.25F * asioMonitorTargetGain));
        }

        // 2. Clamping finite values to [-1, 1] and sanitizing NaN / +/-inf to 0.
        {
            Render state { .capacity = 8, .gain = asioMonitorTargetGain };
            std::array<float, 4> in0 { 1.0F, 1.0F, 1.0F, 1.0F };
            std::array<float, 4> out0 { 5.0F, 5.0F, 5.0F, 5.0F };
            std::array<float, 4> out1 { 5.0F, 5.0F, 5.0F, 5.0F };
            std::array<const float*, 1> ins { in0.data() };
            std::array<float*, 2> outs { out0.data(), out1.data() };

            CHECK(render(state, ins, 0, outs, 4,
                         [](InputChannels, std::span<float> l, std::span<float> r)
                         {
                             l[0] = 10.0F;
                             r[0] = -10.0F;
                             l[1] = std::numeric_limits<float>::quiet_NaN();
                             r[1] = std::numeric_limits<float>::infinity();
                             l[2] = -std::numeric_limits<float>::infinity();
                             r[2] = 0.5F;
                             l[3] = -0.5F;
                             r[3] = 0.0F;
                             return ProcessStatus::ok;
                         }));
            CHECK(out0[0] == 1.0F);
            CHECK(out1[0] == -1.0F);
            CHECK(out0[1] == 0.0F);
            CHECK(out1[1] == 0.0F);
            CHECK(out0[2] == 0.0F);
            CHECK(approx(out1[2], 0.5F * asioMonitorTargetGain));
            CHECK(approx(out0[3], -0.5F * asioMonitorTargetGain));
            CHECK(out1[3] == 0.0F);
        }

        // 3. Oversized block: clears valid outputs, never calls process, returns false.
        {
            Render state { .capacity = 64, .gain = asioMonitorTargetGain };
            std::vector<float> in0(65, 0.5F);
            std::vector<float> out0(65, 3.0F);
            std::vector<float> out1(65, -3.0F);
            std::vector<float> out2(65, 4.0F);
            std::array<const float*, 1> ins { in0.data() };
            std::array<float*, 3> outs { out0.data(), out1.data(), out2.data() };
            bool called = false;
            CHECK(! render(state, ins, 0, outs, 65,
                           [&](InputChannels, std::span<float>, std::span<float>)
                           {
                               called = true;
                               return ProcessStatus::ok;
                           }));
            CHECK(! called);
            CHECK(state.gain == 0.0F);
            for (size_t i = 0; i < 65; ++i)
            {
                CHECK(out0[i] == 0.0F);
                CHECK(out1[i] == 0.0F);
                CHECK(out2[i] == 0.0F);
            }
        }

        // 4. Invalid pointers & out-of-bounds input index: clears all valid outputs, returns false.
        {
            Render state { .capacity = 16, .gain = asioMonitorTargetGain };
            std::array<float, 4> in0 { 1.0F, 1.0F, 1.0F, 1.0F };
            std::array<float, 4> out0 { 2.0F, 2.0F, 2.0F, 2.0F };
            std::array<float, 4> out1 { 2.0F, 2.0F, 2.0F, 2.0F };
            bool called = false;
            auto noop = [&](InputChannels, std::span<float>, std::span<float>)
            {
                called = true;
                return ProcessStatus::ok;
            };

            // Null selected input
            std::array<const float*, 2> nullIn { in0.data(), nullptr };
            std::array<float*, 2> outs { out0.data(), out1.data() };
            CHECK(! render(state, nullIn, 1, outs, 4, noop));
            CHECK(! called);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);

            // Out-of-bounds input index
            out0.fill(5.0F);
            out1.fill(5.0F);
            CHECK(! render(state, nullIn, 2, outs, 4, noop));
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);

            // Null output[1]: valid output[0] must still be cleared
            out0.fill(5.0F);
            std::array<float*, 2> halfNullOuts { out0.data(), nullptr };
            std::array<const float*, 1> validIn { in0.data() };
            CHECK(! render(state, validIn, 0, halfNullOuts, 4, noop));
            CHECK(out0[0] == 0.0F);

            // Fewer than 2 outputs: valid output[0] still cleared
            out0.fill(5.0F);
            std::array<float*, 1> monoOut { out0.data() };
            CHECK(! render(state, validIn, 0, monoOut, 4, noop));
            CHECK(out0[0] == 0.0F);

            // Zero frames rejected
            CHECK(! render(state, validIn, 0, outs, 0, noop));
            CHECK(! called);
        }

        // 5. Contention (busy): clears stale outputs, resets gain to 0, returns true (non-fatal).
        {
            Render state { .capacity = 16, .gain = asioMonitorTargetGain };
            std::array<float, 4> in0 { 1.0F, 1.0F, 1.0F, 1.0F };
            std::array<float, 4> out0 { 9.0F, 9.0F, 9.0F, 9.0F };
            std::array<float, 4> out1 { 9.0F, 9.0F, 9.0F, 9.0F };
            std::array<const float*, 1> ins { in0.data() };
            std::array<float*, 2> outs { out0.data(), out1.data() };

            CHECK(render(state, ins, 0, outs, 4,
                         [](InputChannels, std::span<float> l, std::span<float> r)
                         {
                             // Even if stale/partial writes occurred before reporting busy, render clears them.
                             l[0] = 0.7F;
                             r[0] = 0.7F;
                             return ProcessStatus::busy;
                         }));
            CHECK(state.gain == 0.0F);
            for (size_t i = 0; i < 4; ++i)
            {
                CHECK(out0[i] == 0.0F);
                CHECK(out1[i] == 0.0F);
            }
        }

        // 6. Processing failure & exceptions: silenced, gain reset, returns false, no exception escapes.
        {
            Render state { .capacity = 16, .gain = asioMonitorTargetGain };
            std::array<float, 4> in0 { 1.0F, 1.0F, 1.0F, 1.0F };
            std::array<float, 4> out0 { 9.0F, 9.0F, 9.0F, 9.0F };
            std::array<float, 4> out1 { 9.0F, 9.0F, 9.0F, 9.0F };
            std::array<const float*, 1> ins { in0.data() };
            std::array<float*, 2> outs { out0.data(), out1.data() };

            CHECK(! render(state, ins, 0, outs, 4,
                           [](InputChannels, std::span<float> l, std::span<float> r)
                           {
                               l[0] = 0.9F;
                               r[0] = -0.9F;
                               return ProcessStatus::failed;
                           }));
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);

            state.gain = asioMonitorTargetGain;
            CHECK(! render(state, ins, 0, outs, 4,
                           [](InputChannels, std::span<float> l, std::span<float> r) -> ProcessStatus
                           {
                               l[0] = 0.9F;
                               r[0] = 0.9F;
                               throw std::runtime_error("plugin boom");
                           }));
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);

            state.gain = asioMonitorTargetGain;
            CHECK(! render(
                state, ins, 0, outs, 4,
                [](InputChannels, std::span<float> l, std::span<float> r) -> ProcessStatus
                {
                    l[0] = 0.9F;
                    r[0] = 0.9F;
                    throw 42; // NOLINT(bugprone-std-exception-baseclass) -- verify catch(...) on non-std throws
                }));
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);
        }

        {
            AsioMonitor monitor;
            Render state { .capacity = 2, .gain = asioMonitorTargetGain, .monitor = &monitor, .stereoInput = true };
            const std::array left { 0.25F, 0.5F };
            const std::array right { -0.75F, -0.125F };
            std::array<const float*, 4> inputs { nullptr, nullptr, left.data(), right.data() };
            std::array<float, 2> outL {}, outR {};
            std::array outputs { outL.data(), outR.data() };
            bool processed = false;
            int calls = 0;
            const auto route = [&](InputChannels in, std::span<float> l, std::span<float> r)
            {
                ++calls;
                CHECK(in.size() == 2);
                std::copy_n(in[0], l.size(), l.data());
                std::copy_n(in[1], r.size(), r.data());
                return ProcessStatus::ok;
            };
            CHECK(renderGuarded(state, inputs, 2, outputs, 2, 1, [] { return 1UL; }, route, processed));
            CHECK(processed && calls == 1);
            CHECK(approx(outL[0], left[0] * asioMonitorTargetGain));
            CHECK(approx(outR[0], right[0] * asioMonitorTargetGain));
            CHECK(approx(monitor.inputPeak.load(), 0.75F));
            CHECK(! render(state, inputs, 3, outputs, 2, route));
            inputs[3] = nullptr;
            CHECK(! render(state, inputs, 2, outputs, 2, route));
            CHECK(outL[0] == 0 && outR[0] == 0 && calls == 1);
        }

        // 7. renderGuarded checks lock-free generation before processing and before publishing audio
        //    (e.g. invalidation arriving while a modal panel is open or mid-render).
        {
            std::array<float, 4> in0 { 0.5F, 0.5F, 0.5F, 0.5F };
            std::array<float, 4> out0 { 9.0F, 9.0F, 9.0F, 9.0F };
            std::array<float, 4> out1 { 9.0F, 9.0F, 9.0F, 9.0F };
            std::array<const float*, 1> ins { in0.data() };
            std::array<float*, 2> outs { out0.data(), out1.data() };

            // 8a. Already invalidated before processing: clears outputs, skips process, processedOk == false.
            Render state { .capacity = 4, .gain = asioMonitorTargetGain };
            std::atomic<unsigned long> gen { 2 };
            int processCalls = 0;
            bool processedOk = true;
            CHECK(renderGuarded(
                state, ins, 0, outs, 4, 1UL, [&]() noexcept { return gen.load(std::memory_order_acquire); },
                [&](InputChannels, std::span<float> l, std::span<float> r) -> ProcessStatus
                {
                    ++processCalls;
                    std::ranges::fill(l, 1.0F);
                    std::ranges::fill(r, 1.0F);
                    return ProcessStatus::ok;
                },
                processedOk));
            CHECK(processCalls == 0);
            CHECK(! processedOk);
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);

            // 8b. Invalidated mid-render (during process): wipes rendered audio to silence, processedOk == false.
            state.gain = asioMonitorTargetGain;
            gen.store(5, std::memory_order_release);
            CHECK(renderGuarded(
                state, ins, 0, outs, 4, 5UL, [&]() noexcept { return gen.load(std::memory_order_acquire); },
                [&](InputChannels, std::span<float> l, std::span<float> r) -> ProcessStatus
                {
                    std::ranges::fill(l, 0.8F);
                    std::ranges::fill(r, 0.8F);
                    gen.store(6, std::memory_order_release);
                    return ProcessStatus::ok;
                },
                processedOk));
            CHECK(! processedOk);
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out0[3] == 0.0F);
            CHECK(out1[0] == 0.0F && out1[3] == 0.0F);

            // 8c. Matching generation publishes audio and sets processedOk == true.
            state.gain = asioMonitorTargetGain;
            gen.store(6, std::memory_order_release);
            CHECK(renderGuarded(
                state, ins, 0, outs, 4, 6UL, [&]() noexcept { return gen.load(std::memory_order_acquire); },
                [&](InputChannels, std::span<float> l, std::span<float> r) -> ProcessStatus
                {
                    std::ranges::fill(l, 0.5F);
                    std::ranges::fill(r, -0.5F);
                    return ProcessStatus::ok;
                },
                processedOk));
            CHECK(processedOk);
            CHECK(out0[0] > 0.2F && out1[0] < -0.2F);
        }

        // 8. Shared final driver output publication gate (finalizeDriverOutputPublication):
        //    simulated queued nonzero samples emitted by PortAudio's buffer processor without
        //    any fresh plugin callback (e.g. requested 192 frames on fixed 128-frame driver).
        {
            std::atomic<unsigned long> gen { 7 };

            // 9a. Expected generation retains queued nonzero samples (both with and without postOutput).
            std::array<int32_t, 8> ch0 { 11, 22, 33, 44, 55, 66, 77, 88 };
            std::array<int32_t, 8> ch1 { -11, -22, -33, -44, -55, -66, -77, -88 };
            int outputReadyCalls = 0;
            const bool keptWithPost = finalizeDriverOutputPublication(
                7UL, [&]() noexcept { return gen.load(std::memory_order_acquire); }, true,
                [&]() noexcept
                {
                    std::ranges::fill(ch0, 0);
                    std::ranges::fill(ch1, 0);
                },
                [&]() noexcept { ++outputReadyCalls; });
            CHECK(keptWithPost);
            CHECK(outputReadyCalls == 1);
            CHECK(ch0[0] == 11 && ch0[7] == 88 && ch1[0] == -11 && ch1[7] == -88);

            const bool keptNoPost = finalizeDriverOutputPublication(
                7UL, [&]() noexcept { return gen.load(std::memory_order_acquire); }, false,
                [&]() noexcept
                {
                    std::ranges::fill(ch0, 0);
                    std::ranges::fill(ch1, 0);
                },
                [&]() noexcept { ++outputReadyCalls; });
            CHECK(keptNoPost);
            CHECK(outputReadyCalls == 1);
            CHECK(ch0[0] == 11 && ch1[7] == -88);

            // 9b. Stale generation silences ALL channels even when postOutput == false (no ASIOOutputReady).
            gen.store(8, std::memory_order_release);
            const bool staleNoPost = finalizeDriverOutputPublication(
                7UL, [&]() noexcept { return gen.load(std::memory_order_acquire); }, false,
                [&]() noexcept
                {
                    std::ranges::fill(ch0, 0);
                    std::ranges::fill(ch1, 0);
                },
                [&]() noexcept { ++outputReadyCalls; });
            CHECK(! staleNoPost);
            CHECK(outputReadyCalls == 1);
            for (size_t i = 0; i < ch0.size(); ++i)
                CHECK(ch0[i] == 0 && ch1[i] == 0);

            // 9c. Stale generation with postOutput == true clears ALL channels BEFORE ASIOOutputReady().
            std::ranges::fill(ch0, 1234);
            std::ranges::fill(ch1, -5678);
            bool zeroWhenReadyCalled = false;
            const bool staleWithPost = finalizeDriverOutputPublication(
                7UL, [&]() noexcept { return gen.load(std::memory_order_acquire); }, true,
                [&]() noexcept
                {
                    std::ranges::fill(ch0, 0);
                    std::ranges::fill(ch1, 0);
                },
                [&]() noexcept
                {
                    ++outputReadyCalls;
                    zeroWhenReadyCalled = (ch0[0] == 0 && ch0[7] == 0 && ch1[0] == 0 && ch1[7] == 0);
                });
            CHECK(! staleWithPost);
            CHECK(outputReadyCalls == 2);
            CHECK(zeroWhenReadyCalled);
        }
    }

    struct FakeAttemptState
    {
        AsioCallbackGate gate;
        AsioStats stats;
    };

    struct FakeAsioEnv
    {
        std::vector<AsioDeviceDescriptor> devices {
            AsioDeviceDescriptor {
                .index = 1, .name = "Example ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 6 },
            AsioDeviceDescriptor {
                .index = 2, .name = "Backup ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 2 },
        };

        std::vector<std::string> order;
        std::vector<AudioSettings> savedSettings;

        int refreshCalls = 0;
        int openCalls = 0;
        int startCalls = 0;
        int stopCalls = 0;
        int abortCalls = 0;
        int closeCalls = 0;
        int destroyStateCalls = 0;
        int pluginLoadCalls = 0;
        int pluginConfigureCalls = 0;
        int editorOpenCalls = 0;
        int panelCalls = 0;
        int queryLiveRateCalls = 0;
        int isStreamActiveCalls = 0;
        int saveCalls = 0;
        int saveErrorCalls = 0;
        int fatalShutdownCalls = 0;

        int lastOpenedIndex = -1;
        std::array<int, 2> lastOutputSelectors { -1, -1 };
        int pluginInstanceId = 0;
        int pluginEditsVersion = 0;
        double pluginRate = 0.0;
        int pluginBlockSize = 0;

        bool streamOpen = false;
        bool streamStarted = false;
        bool pluginLoaded = false;
        bool editorOpen = false;
        bool paInitialized = false;
        bool oleAlive = true;

        bool failRefresh = false;
        bool failOpen = false;
        bool openPreserved = false;
        bool failPreparePlugin = false;
        bool failStart = false;
        bool failStop = false;
        bool failAbort = false;
        bool failClose = false;
        bool closePreserved = false;
        bool backendPreserved = false;
        bool failPanel = false;
        bool failSave = false;

        std::optional<bool> isActiveResult = true;
        std::optional<bool> isStoppedResult = false;
        double openRate = 48000.0;
        unsigned long openDriverFrames = 0; // 0 => use candidate.frames
        std::optional<double> openInputMs = 2.5;
        std::optional<double> openOutputMs = 3.5;
        uint32_t pluginLatencySamples = 32;
        double liveRate = 48000.0;
        bool liveRateValid = true;
        std::atomic<unsigned long> generation { 0 };
        uint64_t nowMs = 1000;

        std::unique_ptr<FakeAttemptState> state;

        std::function<void(FakeAsioEnv&, const AudioSettings&, AsioAttempt&)> onOpen;
        std::function<void(FakeAsioEnv&)> onPreparePlugin;
        std::function<void(FakeAsioEnv&)> onStartAttempt;
        std::function<void(FakeAsioEnv&)> onIsStreamActive;
        std::function<void(FakeAsioEnv&)> onQueryLiveRate;
        std::function<void(FakeAsioEnv&)> onNowMs;
        std::function<void(FakeAsioEnv&)> onCloseAttempt;
        std::function<void(FakeAsioEnv&)> onPanel;
        std::function<void(FakeAsioEnv&)> onBeforeGateDrain;
        std::function<void(FakeAsioEnv&)> onStateChanged;

        AsioSessionHooks makeHooks(bool persistConfirmed = false)
        {
            AsioSessionHooks hooks;
            hooks.persistConfirmed = persistConfirmed;
            hooks.progressTimeoutMs = 5000;

            hooks.refreshDevices = [this](std::vector<AsioDeviceDescriptor>& out, std::string& error)
            {
                ++refreshCalls;
                CHECK(! streamOpen);
                if (paInitialized)
                {
                    order.emplace_back("paTerminateForRefresh");
                    paInitialized = false;
                }
                order.emplace_back("refreshDevices");
                if (failRefresh)
                {
                    error = "refresh failed";
                    return false;
                }
                paInitialized = true;
                out = devices;
                return true;
            };

            hooks.openAttempt = [this](const AudioSettings& settings, const SelectedAsioDevice& selected,
                                       std::array<int, 2> selectors, AsioAttempt& attempt, bool& preserved,
                                       std::string& error)
            {
                ++openCalls;
                CHECK(! streamOpen);
                order.emplace_back("openAttempt");
                lastOpenedIndex = selected.index;
                lastOutputSelectors = selectors;
                if (failOpen)
                {
                    preserved = openPreserved;
                    error = openPreserved ? "open disposal failed" : "open failed";
                    return false;
                }
                state = std::make_unique<FakeAttemptState>();
                streamOpen = true;
                attempt.gate = &state->gate;
                attempt.stats = &state->stats;
                attempt.report = StreamReport {
                    .rate = openRate,
                    .driverFrames =
                        openDriverFrames != 0 ? openDriverFrames : static_cast<unsigned long>(settings.frames),
                    .inputMs = openInputMs,
                    .outputMs = openOutputMs,
                    .pluginSamples = pluginLatencySamples,
                };
                if (onOpen)
                    onOpen(*this, settings, attempt);
                return true;
            };

            hooks.preparePlugin = [this](const StreamReport& report, const AudioSettings& settings,
                                         AsioAttempt& attempt, std::string& error)
            {
                order.emplace_back("preparePlugin");
                if (onPreparePlugin)
                    onPreparePlugin(*this);
                if (failPreparePlugin)
                {
                    error = "plugin configure failed";
                    return false;
                }
                const int targetBlock = std::max<int>(settings.frames, static_cast<int>(report.driverFrames));
                if (! pluginLoaded)
                {
                    pluginLoaded = true;
                    ++pluginLoadCalls;
                    pluginInstanceId = 101;
                    pluginRate = report.rate;
                    pluginBlockSize = targetBlock;
                    editorOpen = true;
                    ++editorOpenCalls;
                }
                else if (std::fabs(pluginRate - report.rate) > 1e-3 || pluginBlockSize != targetBlock)
                {
                    ++pluginConfigureCalls;
                    pluginRate = report.rate;
                    pluginBlockSize = targetBlock;
                }
                attempt.report.pluginSamples = pluginLatencySamples;
                return true;
            };

            hooks.startAttempt = [this](AsioAttempt&, std::string& error)
            {
                ++startCalls;
                order.emplace_back("startAttempt");
                if (onStartAttempt)
                    onStartAttempt(*this);
                if (failStart)
                {
                    error = "start failed";
                    return false;
                }
                streamStarted = true;
                return true;
            };

            hooks.isStreamActive = [this]() -> std::optional<bool>
            {
                ++isStreamActiveCalls;
                if (onIsStreamActive)
                    onIsStreamActive(*this);
                return isActiveResult;
            };
            hooks.isStreamStopped = [this]() -> std::optional<bool> { return isStoppedResult; };

            hooks.stopAttempt = [this]
            {
                ++stopCalls;
                order.emplace_back("stopAttempt");
                if (failStop)
                    return false;
                streamStarted = false;
                return true;
            };

            hooks.abortAttempt = [this]
            {
                ++abortCalls;
                order.emplace_back("abortAttempt");
                if (failAbort)
                    return false;
                streamStarted = false;
                return true;
            };

            hooks.closeAttempt = [this](bool& preserved)
            {
                ++closeCalls;
                order.emplace_back("closeAttempt");
                if (onCloseAttempt)
                    onCloseAttempt(*this);
                if (failClose || closePreserved)
                {
                    preserved = closePreserved;
                    return false;
                }
                streamOpen = false;
                streamStarted = false;
                return true;
            };

            hooks.beforeGateDrain = [this]
            {
                order.emplace_back("beforeGateDrain");
                if (onBeforeGateDrain)
                    onBeforeGateDrain(*this);
            };

            hooks.destroyAttemptState = [this]
            {
                ++destroyStateCalls;
                order.emplace_back("destroyAttemptState");
                if (state)
                    CHECK(state->gate.activeCount() == 0);
                state.reset();
            };

            hooks.generation = [this] { return generation.load(std::memory_order_acquire); };
            hooks.isBackendPreserved = [this] { return backendPreserved; };

            hooks.queryLiveRate = [this](double& outRate)
            {
                ++queryLiveRateCalls;
                if (onQueryLiveRate)
                    onQueryLiveRate(*this);
                if (! liveRateValid)
                    return false;
                outRate = liveRate;
                return true;
            };

            hooks.refreshLiveReport = [this](StreamReport& report)
            {
                report.rate = liveRate;
                report.driverFrames = openDriverFrames != 0 ? openDriverFrames : report.driverFrames;
                report.inputMs = openInputMs;
                report.outputMs = openOutputMs;
                report.pluginSamples = pluginLatencySamples;
                return true;
            };

            hooks.openControlPanel = [this](std::string& error)
            {
                ++panelCalls;
                CHECK(streamOpen && streamStarted);
                order.emplace_back("openControlPanel");
                if (onPanel)
                    onPanel(*this);
                if (failPanel)
                {
                    error = "panel open failed";
                    return false;
                }
                return true;
            };

            hooks.save = [this](const AudioSettings& settings, std::string& error)
            {
                ++saveCalls;
                order.emplace_back("save");
                if (failSave)
                {
                    error = "disk write denied";
                    return false;
                }
                savedSettings.push_back(settings);
                return true;
            };

            hooks.nowMs = [this]
            {
                if (onNowMs)
                    onNowMs(*this);
                return nowMs;
            };
            hooks.onStateChanged = [this]
            {
                if (onStateChanged)
                    onStateChanged(*this);
            };
            hooks.onSaveError = [this] { ++saveErrorCalls; };
            hooks.onFatalShutdown = [this]
            {
                ++fatalShutdownCalls;
                order.emplace_back("onFatalShutdown");
            };
            hooks.cancelTimer = [this] { order.emplace_back("cancelTimer"); };
            hooks.closeEditor = [this]
            {
                if (editorOpen)
                {
                    order.emplace_back("closeEditor");
                    editorOpen = false;
                }
            };
            hooks.destroyPlugin = [this]
            {
                if (pluginLoaded)
                {
                    order.emplace_back("destroyPlugin");
                    pluginLoaded = false;
                }
            };
            hooks.terminateAudioBackend = [this]
            {
                if (paInitialized)
                {
                    order.emplace_back("terminateAudioBackend");
                    paInitialized = false;
                }
            };
            hooks.uninitOle = [this]
            {
                if (oleAlive)
                {
                    order.emplace_back("uninitOle");
                    oleAlive = false;
                }
            };

            return hooks;
        }
    };

    void testMonitor()
    {
        AsioMonitor monitor;
        Render state { .capacity = 512, .gain = asioMonitorTargetGain, .monitor = &monitor };
        std::array<float, 512> in {}, left {}, right {};
        std::array<const float*, 1> inputs { in.data() };
        std::array<float*, 2> outputs { left.data(), right.data() };
        unsigned long generation = 1;
        bool processed = false;
        const auto run = [&](float level, bool invalidate = false)
        {
            processed = false;
            CHECK(renderGuarded(
                state, inputs, 0, outputs, in.size(), 1UL, [&] { return generation; },
                [&](InputChannels, std::span<float> l, std::span<float> r)
                {
                    if (invalidate)
                        ++generation;
                    std::ranges::fill(l, 0.0F);
                    std::ranges::fill(r, -level);
                    return ProcessStatus::ok;
                },
                processed));
        };
        in[1] = 1.2F;
        in[2] = std::numeric_limits<float>::quiet_NaN();
        run(0.5F);
        CHECK(processed && approx(right.back(), -0.275F));
        in[1] = 0.25F;
        run(0.25F);
        CHECK(approx(monitor.inputPeak.exchange(0), 1.2F));
        CHECK(approx(monitor.outputPeak.exchange(0), 0.275F));

        monitor.muted.store(true);
        monitor.volume.store(80);
        run(1.0F);
        CHECK(processed && state.gain == 0.0F);
        CHECK(std::ranges::all_of(right, [](float f) { return f == 0; }));
        CHECK(approx(monitor.inputPeak.exchange(0), 0.25F));
        CHECK(monitor.outputPeak.exchange(0) == 0);
        monitor.muted.store(false);
        run(1.0F);
        CHECK(right.front() < 0 && right.front() > -0.01F);
        CHECK(approx(right.back(), -0.8F));
        run(2.0F);
        CHECK(monitor.outputPeak.exchange(0) == 1.0F);
        monitor.volume.store(0);
        run(1.0F);
        CHECK(right.front() < -0.7F && right.back() == 0);
        monitor.outputPeak.store(0);
        monitor.inputPeak.store(0);
        monitor.volume.store(100);
        run(1.0F, true);
        CHECK(! processed && monitor.inputPeak.load() == 0 && monitor.outputPeak.load() == 0);
    }

#if defined(SOUNDOR_VST3_HOST_HAS_ASIO)
    void testToolbar(const std::filesystem::path& root)
    {
        FakeAsioEnv env;
        AsioSessionController controller(env.makeHooks());
        AsioMonitor monitor;
        auto loop = EventLoop::create(false);
        std::string error;
        auto bare = createAsioEditor(*loop, "Effect 1.2.3", 480, 240, {}, error, nullptr, controller);
        CHECK(bare != nullptr);
        if (! bare)
            return;
        const auto window = static_cast<HWND>(bare->parentHandle());
        CHECK(GetParent(window) == nullptr);
        constexpr auto property = L"Soundor.AudioSettingsCommand.v1";
        CHECK(GetPropW(window, property) == nullptr);
        int requests = 0;
        attachAsioSettingsMenu(window, [&requests] { ++requests; });
        std::array<wchar_t, 128> title {};
        GetWindowTextW(window, title.data(), static_cast<int>(title.size()));
        CHECK(std::wstring_view(title.data()) == L"Effect 1.2.3");
        const auto command = reinterpret_cast<WPARAM>(GetPropW(window, property));
        CHECK(command == kSysMenuAudioSettingsId);
        SendMessageW(window, WM_SYSCOMMAND, command, 0);
        CHECK(requests == 1);
        detachAsioSettingsMenu(window);
        CHECK(GetPropW(window, property) == nullptr);
        CHECK((bare->windowSize() == std::pair { 480, 240 }));
        bare.reset();

        const PluginSession first(root, "11223344556677889900AABBCCDDEEFF");
        const PluginSession other(root, "11223344556677889900AABBCCDDEE00");
        const auto path = first.editorSizePath();
        CHECK(readAsioEditorSize(path) == 100);
        std::unique_ptr<EditorWindow> editor;
        EditorWindow::Callbacks callbacks;
        callbacks.resized = [&](int w, int h) { editor->setContentSize(w, h); };
        editor = createAsioEditor(*loop, "Toolbar", 480, 240, std::move(callbacks), error, &monitor, controller, path);
        CHECK(editor != nullptr);
        if (! editor)
            return;
        const auto view = static_cast<HWND>(editor->parentHandle());
        const auto owner = GetParent(view);
        const auto bar = FindWindowExW(owner, nullptr, L"SoundorAsioToolbar", nullptr);
        CHECK(bar != nullptr);
        if (! bar)
            return;
        editor->setResizable(false);
        for (const int width : { 240, 480, 1024 })
        {
            editor->setContentSize(width, 240);
            CHECK((editor->windowSize() == std::pair { width, 240 }));
            RECT strip {}, content {};
            GetWindowRect(bar, &strip);
            GetWindowRect(view, &content);
            CHECK(strip.bottom == content.top);
            CHECK(content.left >= strip.left && content.right <= strip.right);
        }

        // Fixed views, invalid percentages and rejected sizes leave the preference alone.
        SendMessageW(bar, WM_COMMAND, 75, 0);
        CHECK(! std::filesystem::exists(path));
        editor->setResizable(true);
        editor->setEditorMaximum(480, 240);
        SendMessageW(bar, WM_COMMAND, 75, 0);
        CHECK((editor->windowSize() == std::pair { 360, 180 }));
        CHECK(readAsioEditorSize(path) == 75);
        CHECK(readAsioEditorSize(other.editorSizePath()) == 100);
        SendMessageW(bar, WM_COMMAND, 125, 0);
        SendMessageW(bar, WM_COMMAND, 82, 0);
        CHECK(readAsioEditorSize(path) == 75);
        writeFileAtomically(path, "750000");
        CHECK(readAsioEditorSize(path) == 100);

        const auto mute = FindWindowExW(bar, nullptr, L"BUTTON", L"Mute");
        const auto slider = FindWindowExW(bar, nullptr, TRACKBAR_CLASSW, nullptr);
        const auto settings = FindWindowExW(bar, nullptr, L"BUTTON", L"Audio Settings");
        CHECK(mute && slider && settings);
        SendMessageW(mute, BM_CLICK, 0, 0);
        CHECK(monitor.muted.load());
        SendMessageW(slider, TBM_SETPOS, TRUE, 32);
        SendMessageW(bar, WM_HSCROLL, 0, reinterpret_cast<LPARAM>(slider));
        CHECK(monitor.volume.load() == 32 && monitor.muted.load());
        SendMessageW(mute, BM_CLICK, 0, 0);
        CHECK(! monitor.muted.load());
        SendMessageW(settings, BM_CLICK, 0, 0);
        MSG message {};
        CHECK(PeekMessageW(&message, owner, WM_SYSCOMMAND, WM_SYSCOMMAND, PM_REMOVE));
        CHECK(message.wParam == kSysMenuAudioSettingsId);
        monitor.inputPeak.store(1.0F);
        SendMessageW(bar, WM_TIMER, 1, 0);
        CHECK(monitor.inputPeak.load() == 0);
        editor.reset();
        CHECK(! IsWindow(bar) && ! IsWindow(view) && ! IsWindow(owner));
    }
#endif

    void testSessionShutdown()
    {
        const AudioSettings initial { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 };
        for (int scenario = 0; scenario < 4; ++scenario)
        {
            FakeAsioEnv env;
            int saves = 0;
            auto hooks = env.makeHooks(true);
            hooks.savePluginState = [&]
            {
                ++saves;
                CHECK(! env.streamOpen && ! env.state && env.pluginLoaded);
            };
            AsioSessionController controller(std::move(hooks));
            controller.apply(initial);
            if (scenario != 0)
            {
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
                controller.tick();
                auto switched = initial;
                switched.frames = 64;
                controller.apply(switched);
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
                controller.tick();
            }
            CHECK(saves == 0);
            env.failClose = scenario == 2;
            if (scenario == 3)
                controller.failAndClose("fatal error");
            else
                controller.requestClose();
            controller.shutdown();
            controller.shutdown();
            CHECK(saves == (scenario == 1 ? 1 : 0));
        }
    }

    void testRestart()
    {
        const AudioSettings initial { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 };

        // 1. Active callback held through stop uses deterministic drain-entry notification (no yield/sleep guessing).
        {
            FakeAsioEnv env;
            std::atomic<bool> callbackEntered { false };
            std::atomic<bool> drainEntered { false };
            std::atomic<bool> stateDestroyed { false };
            std::atomic<bool> callbackSawDestroyed { false };

            env.onBeforeGateDrain = [&](FakeAsioEnv&)
            {
                CHECK(! stateDestroyed.load(std::memory_order_acquire));
                drainEntered.store(true, std::memory_order_release);
                drainEntered.notify_all();
            };

            AsioSessionHooks hooks = env.makeHooks(false);
            const auto origDestroy = hooks.destroyAttemptState;
            hooks.destroyAttemptState = [&]
            {
                stateDestroyed.store(true, std::memory_order_release);
                origDestroy();
            };

            AsioSessionController controller(std::move(hooks));
            controller.apply(initial);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            CHECK(env.state != nullptr);

            std::thread callbackThread(
                [&]
                {
                    const AsioCallbackGate::Scope scope(env.state->gate);
                    env.state->stats.recordCallbackFrames(128, 128);
                    env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
                    callbackEntered.store(true, std::memory_order_release);
                    callbackEntered.notify_all();
                    drainEntered.wait(false, std::memory_order_acquire);
                    if (stateDestroyed.load(std::memory_order_acquire))
                        callbackSawDestroyed.store(true, std::memory_order_release);
                });

            callbackEntered.wait(false, std::memory_order_acquire);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            controller.shutdown();
            callbackThread.join();

            CHECK(! callbackSawDestroyed.load(std::memory_order_acquire));
            CHECK(stateDestroyed.load(std::memory_order_acquire));
            CHECK(std::holds_alternative<Closed>(controller.playback()));
            CHECK(! env.pluginLoaded);
            CHECK(! env.editorOpen);
            CHECK(! env.paInitialized);
            CHECK(! env.oleAlive);
        }

        // 2. Same plugin & queued edits retained across frame/output switches; stale device indices refreshed;
        //    differing driverFrames reported separately from requested frames.
        {
            FakeAsioEnv env;
            env.openDriverFrames = 256;
            AsioSessionController controller(env.makeHooks(false));

            controller.apply(initial);
            CHECK(env.lastOpenedIndex == 1);
            CHECK((env.lastOutputSelectors == std::array<int, 2> { 0, 1 }));
            const auto firstReport = controller.report();
            CHECK(firstReport.has_value());
            if (firstReport.has_value())
            {
                CHECK(firstReport->driverFrames == 256);
                CHECK(firstReport->rate == 48000.0);
                CHECK(firstReport->pluginSamples == 32);
            }
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // Simulate user edits inside the loaded plugin.
            const int originalPluginId = env.pluginInstanceId;
            env.pluginEditsVersion = 7;

            // Change device index on refresh (stale index check) and switch to 64 frames, outputs 3-4.
            env.devices[0].index = 9;
            env.openDriverFrames = 64;
            const AudioSettings updated { .driver = "Example ASIO", .input = 2, .firstOutput = 3, .frames = 64 };
            controller.apply(updated);
            CHECK(env.lastOpenedIndex == 9);
            CHECK((env.lastOutputSelectors == std::array<int, 2> { 2, 3 }));
            CHECK(env.pluginLoadCalls == 1);
            CHECK(env.editorOpenCalls == 1);
            CHECK(env.pluginConfigureCalls == 1);
            CHECK(env.pluginInstanceId == originalPluginId);
            CHECK(env.pluginEditsVersion == 7);

            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // Switch output pair only (same rate and frames) -> plugin must NOT reconfigure.
            const AudioSettings pairOnly { .driver = "Example ASIO", .input = 2, .firstOutput = 5, .frames = 64 };
            controller.apply(pairOnly);
            CHECK((env.lastOutputSelectors == std::array<int, 2> { 4, 5 }));
            CHECK(env.pluginConfigureCalls == 1);
            CHECK(env.pluginEditsVersion == 7);

            controller.shutdown();
            // Repeated shutdown is a no-op.
            const size_t orderSize = env.order.size();
            controller.shutdown();
            CHECK(env.order.size() == orderSize);
        }

        // 3. Live ASIO Control Panel: nested actions rejected, 6s modal ticks do not stall, unchanged rate stays
        //    Playing without reopen, and progress observation resets on return.
        {
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            bool nestedWasBusy = false;
            env.onPanel = [&](FakeAsioEnv& e)
            {
                nestedWasBusy = controllerPtr->busy();
                // Nested apply and panel must be ignored.
                controllerPtr->apply(
                    AudioSettings { .driver = "Backup ASIO", .input = 1, .firstOutput = 1, .frames = 64 });
                controllerPtr->panel("Example ASIO");
                // Nested 6-second ticks during modal panel must NOT trigger stall teardown.
                e.nowMs += 6000;
                controllerPtr->tick();
            };

            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            const int opensBefore = env.openCalls;
            controller.panel("Example ASIO");
            CHECK(nestedWasBusy);
            CHECK(! controller.busy());
            CHECK(env.panelCalls == 1);
            CHECK(env.openCalls == opensBefore);
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // Progress timer was reset on panel return, so a tick 100 ms later must NOT stall.
            env.nowMs += 100;
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            controller.shutdown();
        }

        // 4. Nested close during modal panel latches exit and prevents reopen on panel return.
        {
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onPanel = [&](FakeAsioEnv& e)
            {
                e.generation.fetch_add(1, std::memory_order_release);
                controllerPtr->tick();
                controllerPtr->requestClose();
            };

            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            const int opensBefore = env.openCalls;
            controller.panel("Example ASIO");
            CHECK(controller.exitRequested());
            CHECK(env.openCalls == opensBefore);
            controller.shutdown();
            CHECK(std::holds_alternative<Closed>(controller.playback()));
        }

        // 5. Panel-triggered reopen counts toward the single automatic retry: a subsequent reset
        //    after confirmed recovery enters Idle without another automatic reopen. Normal Playing
        //    without panel reopens once on first delayed reset and enters Idle on a second reset.
        {
            FakeAsioEnv env;
            env.onPanel = [](FakeAsioEnv& e)
            {
                e.liveRate = 96000.0;
                e.openRate = 96000.0;
            };
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // Panel-triggered reopen counts as the one automatic recovery attempt.
            controller.panel("Example ASIO");
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            CHECK(env.openCalls == 2);
            CHECK(controller.report().has_value());
            if (controller.report().has_value())
                CHECK(controller.report()->rate == 96000.0);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // Reset following confirmed panel recovery must go Idle without another auto reopen.
            env.generation.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            CHECK(env.openCalls == 2);
            controller.shutdown();
        }
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // First delayed reset from normal Playing reopens once.
            env.generation.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            CHECK(env.openCalls == 2);
            if (env.state)
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            // Second reset without user action enters Idle.
            env.generation.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            CHECK(env.openCalls == 2);
            controller.shutdown();
        }

        // 6. Second Apply while Starting is disabled in dialogActions and rejected at controller
        //    boundary (A confirmed, B awaiting processing, C refused, B fails -> A restored);
        //    safe close/shutdown while Starting remains permitted.
        {
            FakeAsioEnv env;
            const AudioSettings configB { .driver = "Example ASIO", .input = 2, .firstOutput = 3, .frames = 64 };
            const AudioSettings configC { .driver = "Backup ASIO", .input = 1, .firstOutput = 1, .frames = 256 };
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            controller.apply(configB);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            const DialogActions startingActions = dialogActions(controller, configC);
            CHECK(! startingActions.canApply);
            CHECK(! startingActions.canRetry);
            CHECK(! startingActions.canOpenPanel);
            CHECK(startingActions.canCancel);

            const int opensBefore = env.openCalls;
            controller.apply(configC);
            CHECK(env.openCalls == opensBefore);
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == configB);

            // B stalls -> rolls back to A (not lost by C).
            env.nowMs += 5000;
            controller.tick();
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == initial);
            if (env.state)
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            if (const auto* p = std::get_if<Playing>(&controller.playback()))
                CHECK(p->current == initial);

            // Safe close while Starting still works cleanly.
            controller.apply(configB);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            controller.requestClose();
            controller.shutdown();
            CHECK(std::holds_alternative<Closed>(controller.playback()));
            CHECK(! env.streamOpen);
        }

        // 6b. Invalidation, fatal error, or close arriving during isStreamActive() before
        //     confirmation prevents confirming Playing or saving settings.
        {
            // Invalidated during isStreamActive() when processedBlocks > 0.
            FakeAsioEnv env;
            env.onIsStreamActive = [](FakeAsioEnv& e) { e.generation.fetch_add(1, std::memory_order_release); };
            AsioSessionController controller(env.makeHooks(true));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            CHECK(env.saveCalls == 0);
            controller.shutdown();
        }
        {
            // Fatal callback error arriving during isStreamActive() when processedBlocks > 0.
            FakeAsioEnv env;
            env.onIsStreamActive = [](FakeAsioEnv& e)
            {
                if (e.state)
                    e.state->stats.fatalError.store(true, std::memory_order_release);
            };
            AsioSessionController controller(env.makeHooks(true));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            CHECK(env.saveCalls == 0);
            controller.shutdown();
        }
        {
            // Nested requestClose() arriving during isStreamActive() when processedBlocks > 0.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onIsStreamActive = [&](FakeAsioEnv&)
            {
                if (controllerPtr != nullptr)
                    controllerPtr->requestClose();
            };
            AsioSessionController controller(env.makeHooks(true));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(controller.exitRequested());
            CHECK(! std::holds_alternative<Playing>(controller.playback()));
            CHECK(env.saveCalls == 0);
            controller.shutdown();
        }

        // 6c. Invalidation or fatal error arriving during nowMs() AFTER one good processed block
        //     must NOT confirm or save; rolls back to previous settings or goes Idle.
        {
            // Switching from Playing A -> Starting B: B gets 1 good block, then nowMs injects generation bump.
            FakeAsioEnv env;
            const AudioSettings configB { .driver = "Example ASIO", .input = 2, .firstOutput = 3, .frames = 64 };
            AsioSessionController controller(env.makeHooks(true));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            CHECK(env.saveCalls == 1);

            controller.apply(configB);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            bool injected = false;
            env.onNowMs = [&](FakeAsioEnv& e)
            {
                if (! injected)
                {
                    injected = true;
                    e.generation.fetch_add(1, std::memory_order_release);
                }
            };
            controller.tick();
            // Must NOT confirm B or save B; must roll back to A.
            CHECK(env.saveCalls == 1);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == initial);
            controller.shutdown();
        }
        {
            // Initial Starting (no rollback): 1 good block, then nowMs injects fatalError -> Idle, no save.
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(true));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            env.onNowMs = [](FakeAsioEnv& e)
            {
                if (e.state)
                    e.state->stats.fatalError.store(true, std::memory_order_release);
            };
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            CHECK(env.saveCalls == 0);
            controller.shutdown();
        }

        // 7. Early shutdown before any apply cleans up outer resources once.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.shutdown();
            CHECK(std::holds_alternative<Closed>(controller.playback()));
            CHECK(! env.oleAlive);
            CHECK(env.openCalls == 0);
        }

        // 8. Tick while inPanel must NOT call vendor driver functions (queryLiveRate / isStreamActive);
        //    only atomic signals are latched and driver queries are deferred until panel returns.
        {
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            int rateCallsDuringPanel = -1;
            int activeCallsDuringPanel = -1;
            env.onPanel = [&](FakeAsioEnv& e)
            {
                const int rateBefore = e.queryLiveRateCalls;
                const int activeBefore = e.isStreamActiveCalls;
                e.nowMs += 200;
                controllerPtr->tick();
                rateCallsDuringPanel = e.queryLiveRateCalls - rateBefore;
                activeCallsDuringPanel = e.isStreamActiveCalls - activeBefore;
            };

            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            const int rateBeforePanel = env.queryLiveRateCalls;
            controller.panel("Example ASIO");
            CHECK(rateCallsDuringPanel == 0);
            CHECK(activeCallsDuringPanel == 0);
            CHECK(env.queryLiveRateCalls - rateBeforePanel == 1);
            controller.shutdown();
        }

        // 8b. Post-panel vendor queries (isStreamActive / queryLiveRate) remain guarded by
        //     controller.busy(), preventing nested tick/teardown/replacement inside the query;
        //     latched reset or close during queryLiveRate is honored after return.
        {
            // Nested tick + reset inside queryLiveRate: no teardown inside query, single reopen after.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            bool busyDuringRateQuery = false;
            int stopsInsideQuery = -1;
            int opensInsideQuery = -1;
            env.onQueryLiveRate = [&](FakeAsioEnv& e)
            {
                busyDuringRateQuery = controllerPtr->busy();
                const int stopsBefore = e.stopCalls;
                const int opensBefore = e.openCalls;
                e.generation.fetch_add(1, std::memory_order_release);
                controllerPtr->tick();
                stopsInsideQuery = e.stopCalls - stopsBefore;
                opensInsideQuery = e.openCalls - opensBefore;
            };

            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            controller.panel("Example ASIO");
            CHECK(busyDuringRateQuery);
            CHECK(stopsInsideQuery == 0);
            CHECK(opensInsideQuery == 0);
            CHECK(env.queryLiveRateCalls == 1);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            CHECK(env.openCalls == 2);
            controller.shutdown();
        }
        {
            // Nested tick + requestClose inside queryLiveRate: no teardown inside query, no reopen after.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            bool busyDuringRateQuery = false;
            int stopsInsideQuery = -1;
            env.onQueryLiveRate = [&](FakeAsioEnv& e)
            {
                busyDuringRateQuery = controllerPtr->busy();
                const int stopsBefore = e.stopCalls;
                e.generation.fetch_add(1, std::memory_order_release);
                controllerPtr->tick();
                controllerPtr->requestClose();
                stopsInsideQuery = e.stopCalls - stopsBefore;
            };

            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            controller.panel("Example ASIO");
            CHECK(busyDuringRateQuery);
            CHECK(stopsInsideQuery == 0);
            CHECK(controller.exitRequested());
            CHECK(env.openCalls == 1);
            controller.shutdown();
        }

        // 9. Nested requestClose() during openAttempt, preparePlugin, startAttempt, or tick teardown
        //    must stop before starting, confirming/saving, rolling back, or reopening.
        {
            // 9a: close during openAttempt -> skips preparePlugin and startAttempt.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onOpen = [&](FakeAsioEnv&, const AudioSettings&, AsioAttempt&)
            {
                if (controllerPtr != nullptr)
                    controllerPtr->requestClose();
            };
            AsioSessionController controller(env.makeHooks(true));
            controllerPtr = &controller;
            controller.apply(initial);
            CHECK(controller.exitRequested());
            CHECK(env.pluginLoadCalls == 0);
            CHECK(env.startCalls == 0);
            CHECK(env.saveCalls == 0);
            CHECK(! env.streamOpen);
            controller.shutdown();
        }
        {
            // 9b: close during preparePlugin -> skips startAttempt and does not roll back or save.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onPreparePlugin = [&](FakeAsioEnv&)
            {
                if (controllerPtr != nullptr && env.openCalls == 2)
                    controllerPtr->requestClose();
            };
            AsioSessionController controller(env.makeHooks(true));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(env.saveCalls == 1);

            controller.apply(AudioSettings { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 64 });
            CHECK(controller.exitRequested());
            CHECK(env.startCalls == 1);
            CHECK(env.openCalls == 2); // no rollback
            CHECK(env.saveCalls == 1);
            CHECK(! env.streamOpen);
            controller.shutdown();
        }
        {
            // 9c: close during startAttempt -> tears down cleanly and never saves or rolls back.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onStartAttempt = [&](FakeAsioEnv&)
            {
                if (controllerPtr != nullptr)
                    controllerPtr->requestClose();
            };
            AsioSessionController controller(env.makeHooks(true));
            controllerPtr = &controller;
            controller.apply(initial);
            CHECK(controller.exitRequested());
            CHECK(! env.streamOpen);
            CHECK(env.saveCalls == 0);
            controller.shutdown();
        }
        {
            // 9d: close during tick() teardown before invalidation reopen -> must NOT reopen.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onCloseAttempt = [&](FakeAsioEnv&)
            {
                if (controllerPtr != nullptr)
                    controllerPtr->requestClose();
            };
            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            env.generation.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(controller.exitRequested());
            CHECK(env.openCalls == 1);
            CHECK(! env.streamOpen);
            controller.shutdown();
        }

        // 10. Rate notification during close increments generation safely, and next apply snapshots
        //     fresh generation without busy-loop restarting.
        {
            FakeAsioEnv env;
            env.onCloseAttempt = [](FakeAsioEnv& e) { e.generation.fetch_add(1, std::memory_order_release); };
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(initial);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            const AudioSettings next { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 64 };
            controller.apply(next);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            CHECK(env.openCalls == 2);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            controller.shutdown();
        }
    }

    void testRecovery()
    {
        const AudioSettings good { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 };
        const AudioSettings candidate { .driver = "Backup ASIO", .input = 1, .firstOutput = 1, .frames = 64 };

        // 1. Invalid draft while Playing is rejected from cache without disrupting active audio.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            controller.apply(AudioSettings { .driver = "Backup ASIO", .input = 1, .firstOutput = 3, .frames = 64 });
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            CHECK(env.stopCalls == 0);
            CHECK(env.openCalls == 1);
            CHECK(! controller.lastPanelError().empty());
            controller.shutdown();
        }

        // 2. Failed open / configure / pre-start clock mismatch / failed start each roll back ONCE to good.
        {
            // 2a: failOpen -> rollback once.
            FakeAsioEnv env;
            bool clearedOnce = false;
            AsioSessionHooks hooks = env.makeHooks(false);
            const auto baseOpen = hooks.openAttempt;
            hooks.openAttempt = [&](const AudioSettings& s, const SelectedAsioDevice& d, std::array<int, 2> sel,
                                    AsioAttempt& a, bool& preserved, std::string& err)
            {
                const bool ok = baseOpen(s, d, sel, a, preserved, err);
                if (! ok && ! clearedOnce)
                {
                    clearedOnce = true;
                    env.failOpen = false;
                }
                return ok;
            };
            AsioSessionController c2(std::move(hooks));
            c2.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            c2.tick();
            env.failOpen = true;
            c2.apply(candidate);
            CHECK(std::holds_alternative<Starting>(c2.playback()));
            if (const auto* st = std::get_if<Starting>(&c2.playback()))
                CHECK(st->candidate == good);
            c2.shutdown();
        }

        // 2b: pre-start clock mismatch (generation bumped between open and start) rejects candidate & rolls back.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            env.onOpen = [](FakeAsioEnv& e, const AudioSettings& s, AsioAttempt&)
            {
                if (s.driver == "Backup ASIO")
                    e.generation.fetch_add(1, std::memory_order_release);
            };
            controller.apply(candidate);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == good);
            CHECK(env.startCalls == 2); // initial good + rollback good; Backup ASIO never started.
            controller.shutdown();
        }

        // 2c: failed start with unstopped stream uses abortAttempt (not stopAttempt), closes cleanly, rolls back once.
        {
            FakeAsioEnv env;
            AsioSessionHooks hooks = env.makeHooks(false);
            const auto baseStart = hooks.startAttempt;
            hooks.startAttempt = [&](AsioAttempt& a, std::string& err)
            {
                const bool ok = baseStart(a, err);
                if (! ok)
                    env.failStart = false;
                return ok;
            };
            AsioSessionController controller(std::move(hooks));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            env.failStart = true;
            env.isStoppedResult = false;
            controller.apply(candidate);
            CHECK(env.abortCalls == 1);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == good);
            controller.shutdown();
        }

        // 2d: rollback failure enters Idle and NEVER tries rollback twice.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            const int opensBefore = env.openCalls;
            env.failOpen = true;
            controller.apply(candidate);
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            // Exactly 2 opens: candidate + single rollback attempt (never 3).
            CHECK(env.openCalls == opensBefore + 2);
            controller.shutdown();
        }

        // 3. Unknown stop state after failed start enters terminal Preserved (no close/free).
        {
            FakeAsioEnv env;
            env.failStart = true;
            env.isStoppedResult = std::nullopt;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            CHECK(std::holds_alternative<Preserved>(controller.playback()));
            CHECK(controller.result().preservedCallbackResources);
            CHECK(env.closeCalls == 0);
            CHECK(env.destroyStateCalls == 0);
            controller.shutdown();
            CHECK(env.destroyStateCalls == 0);
            CHECK(env.paInitialized);
        }

        // 4. Failed-open disposal failure enters terminal Preserved immediately without rollback;
        //    subsequent apply/panel/tick/requestClose/shutdown never close, retry, or destroy resources.
        {
            FakeAsioEnv env;
            env.failOpen = true;
            env.openPreserved = true;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            CHECK(std::holds_alternative<Preserved>(controller.playback()));
            CHECK(env.openCalls == 1);

            env.failOpen = false;
            env.openPreserved = false;
            controller.apply(good);
            controller.panel("Example ASIO");
            controller.tick();
            controller.requestClose();
            controller.shutdown();
            CHECK(std::holds_alternative<Preserved>(controller.playback()));
            CHECK(env.openCalls == 1);
            CHECK(env.closeCalls == 0);
            CHECK(env.destroyStateCalls == 0);
            CHECK(env.paInitialized);
            CHECK(env.oleAlive);
        }

        // 5. Failed-close disposal failure enters terminal Preserved without destroying callback state.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();

            env.closePreserved = true;
            controller.apply(candidate);
            CHECK(std::holds_alternative<Preserved>(controller.playback()));
            CHECK(env.destroyStateCalls == 0);
            controller.shutdown();
            CHECK(env.destroyStateCalls == 0);
            CHECK(env.paInitialized);
        }

        // 6. Mere callbacks with contention (processedBlocks == 0) do NOT count as progress; stalled candidate times
        //    out and rolls back to previous working settings.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            controller.apply(candidate);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            for (int i = 0; i < 20; ++i)
            {
                env.state->stats.recordCallbackFrames(64, 64);
                env.state->stats.hostSkips.fetch_add(1, std::memory_order_relaxed);
            }
            env.nowMs += 4900;
            controller.tick();
            CHECK(std::holds_alternative<Starting>(controller.playback()));

            env.nowMs += 100;
            controller.tick();
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == good);
            controller.shutdown();
        }

        // 7. Playing stall, fatal callback error, and inactive stream each enter Idle without substituting drivers.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            env.nowMs += 5000;
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));

            // Retry recovers, then fatal callback enters Idle.
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            env.state->stats.fatalError.store(true, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));

            // Retry recovers, then stream inactive enters Idle.
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            env.isActiveResult = false;
            controller.tick();
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            controller.shutdown();
        }

        // 8. Retry refreshes previously cached empty device list when the driver returns.
        {
            FakeAsioEnv env;
            env.devices.clear();
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            CHECK(std::holds_alternative<Idle>(controller.playback()));
            CHECK(controller.devices().empty());

            // Hardware reconnects; Retry must re-enumerate instead of reusing cached empty list.
            env.devices.push_back(AsioDeviceDescriptor {
                .index = 4, .name = "Example ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 6 });
            controller.apply(good);
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            CHECK(env.refreshCalls == 2);
            CHECK(env.lastOpenedIndex == 4);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            controller.shutdown();
        }

        // 9. Inactive or mismatched-driver panel refusal, and panel error reporting without dropping audio.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.panel("Example ASIO");
            CHECK(env.panelCalls == 0);
            CHECK(! controller.lastPanelError().empty());

            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            controller.panel("Backup ASIO");
            CHECK(env.panelCalls == 0);
            CHECK(! controller.lastPanelError().empty());

            env.failPanel = true;
            controller.panel("Example ASIO");
            CHECK(env.panelCalls == 1);
            CHECK(! controller.lastPanelError().empty());
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            controller.shutdown();
        }

        {
            PluginLifecycle lifecycle;
            int switches = 0;
            const auto changeInput = [&](bool stereo)
            {
                bool fatal = false;
                std::string error;
                const auto load = [](double, int32_t, std::string&) { return true; };
                const auto ready = [](std::string&) { return true; };
                return lifecycle.prepare(
                    48000, 128, load, ready,
                    [&](double, int32_t, std::string&)
                    {
                        ++switches;
                        return true;
                    },
                    ready, fatal, error, stereo);
            };
            CHECK(changeInput(false));
            CHECK(changeInput(true));
            CHECK(changeInput(true));
            CHECK(changeInput(false));
            CHECK(switches == 2);
        }

        // 10. PluginLifecycle distinguishes initial acquisition from previously opened plugin:
        //     failed load/openEditor marks failedInitial (unrecoverable), never skips to configure
        //     on retry, never starts audio without a ready editor, and never destroys plugin mid-call;
        //     failed reconfiguration preserves live editor and forces explicit rollback configure.
        {
            // 10a: load throws after plugin allocation -> unrecoverable, retry refuses configure.
            PluginLifecycle lc;
            bool pluginAllocated = false;
            int configureCalls = 0;
            bool unrecoverable = false;
            std::string err;
            CHECK(! lc.prepare(
                48000.0, 128,
                [&](double, int32_t, std::string&) -> bool
                {
                    pluginAllocated = true;
                    throw std::runtime_error("load failed");
                },
                [](std::string&) { return true; },
                [&](double, int32_t, std::string&)
                {
                    ++configureCalls;
                    return true;
                },
                [](std::string&) { return true; }, unrecoverable, err));
            CHECK(pluginAllocated);
            CHECK(unrecoverable);
            CHECK(lc.stage == PluginAcquireStage::failedInitial);

            // Subsequent Retry must NOT call configure or succeed without UI.
            unrecoverable = false;
            CHECK(! lc.prepare(
                48000.0, 128, [](double, int32_t, std::string&) { return true; }, [](std::string&) { return true; },
                [&](double, int32_t, std::string&)
                {
                    ++configureCalls;
                    return true;
                },
                [](std::string&) { return true; }, unrecoverable, err));
            CHECK(unrecoverable);
            CHECK(configureCalls == 0);
        }
        {
            // 10b: openEditor throws after load -> unrecoverable; controller fails cleanly without starting audio.
            FakeAsioEnv env;
            PluginLifecycle lc;
            AsioSessionController* controllerPtr = nullptr;
            bool pluginDestroyedMidPrepare = false;
            AsioSessionHooks hooks = env.makeHooks(false);
            hooks.preparePlugin = [&](const StreamReport& r, const AudioSettings& s, AsioAttempt&, std::string& err)
            {
                bool unrecoverable = false;
                const bool ok = lc.prepare(
                    r.rate, static_cast<int32_t>(s.frames),
                    [&](double, int32_t, std::string&)
                    {
                        env.pluginLoaded = true;
                        return true;
                    },
                    [](std::string&) -> bool { throw std::runtime_error("editor creation failed"); },
                    [](double, int32_t, std::string&) { return true; }, [](std::string&) { return true; },
                    unrecoverable, err);
                if (! ok && unrecoverable && controllerPtr != nullptr)
                    controllerPtr->failAndClose(err);
                pluginDestroyedMidPrepare = ! env.pluginLoaded;
                return ok;
            };
            AsioSessionController controller(std::move(hooks));
            controllerPtr = &controller;
            controller.apply(good);
            CHECK(! pluginDestroyedMidPrepare);
            CHECK(controller.exitRequested());
            CHECK(env.startCalls == 0);
            CHECK(! env.streamOpen);
            CHECK(env.pluginLoaded); // destroyed only in terminal shutdown after unwind
            controller.shutdown();
            CHECK(! env.pluginLoaded);
            CHECK(std::holds_alternative<Closed>(controller.playback()));
        }
        {
            // 10c: ready plugin + failed reconfigure preserves ready stage and forces explicit rollback reconfigure.
            PluginLifecycle lc;
            int configureCalls = 0;
            bool unrecoverable = false;
            std::string err;
            CHECK(lc.prepare(
                48000.0, 128, [](double, int32_t, std::string&) { return true; }, [](std::string&) { return true; },
                [&](double, int32_t, std::string&)
                {
                    ++configureCalls;
                    return true;
                },
                [](std::string&) { return true; }, unrecoverable, err));
            CHECK(lc.stage == PluginAcquireStage::ready);
            CHECK(configureCalls == 0);

            // Reconfigure to 64 fails -> stage remains ready (live editor preserved), setupValid becomes false.
            CHECK(! lc.prepare(
                48000.0, 64, [](double, int32_t, std::string&) { return true; }, [](std::string&) { return true; },
                [&](double, int32_t, std::string&) -> bool
                {
                    ++configureCalls;
                    throw std::runtime_error("configure 64 failed");
                },
                [](std::string&) { return true; }, unrecoverable, err));
            CHECK(! unrecoverable);
            CHECK(lc.stage == PluginAcquireStage::ready);
            CHECK(! lc.setupValid);
            CHECK(configureCalls == 1);

            // Rollback back to 128 MUST explicitly reconfigure (not assume failed configure kept 128).
            CHECK(lc.prepare(
                48000.0, 128, [](double, int32_t, std::string&) { return true; }, [](std::string&) { return true; },
                [&](double, int32_t, std::string&)
                {
                    ++configureCalls;
                    return true;
                },
                [](std::string&) { return true; }, unrecoverable, err));
            CHECK(configureCalls == 2);
            CHECK(lc.setupValid);
        }

        // 11. Throwing preparePlugin hook after openAttempt never escapes teardown:
        //     no startAttempt, stream closed cleanly, error preserved, rollback or Preserved on close failure.
        {
            // 11a: Switching Playing A -> B where preparePlugin throws -> tears down B and rolls back to A.
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            bool threwOnce = false;
            env.onPreparePlugin = [&](FakeAsioEnv&)
            {
                if (! threwOnce)
                {
                    threwOnce = true;
                    throw std::runtime_error("job allocation failed");
                }
            };
            bool escaped = false;
            try
            {
                controller.apply(candidate);
            }
            catch (...)
            {
                escaped = true;
            }
            CHECK(! escaped);
            CHECK(threwOnce);
            CHECK(env.startCalls == 2); // initial good + rollback good; candidate B never started
            CHECK(std::holds_alternative<Starting>(controller.playback()));
            if (const auto* st = std::get_if<Starting>(&controller.playback()))
                CHECK(st->candidate == good);
            CHECK(controller.lastPanelError().find("job allocation failed") != std::string::npos);
            controller.shutdown();
        }
        {
            // 11b: preparePlugin throws after openAttempt AND closeAttempt fails -> terminal Preserved, state kept.
            FakeAsioEnv env;
            env.onPreparePlugin = [](FakeAsioEnv&) { throw std::runtime_error("latency query failed"); };
            env.closePreserved = true;
            AsioSessionController controller(env.makeHooks(false));
            bool escaped = false;
            try
            {
                controller.apply(good);
            }
            catch (...)
            {
                escaped = true;
            }
            CHECK(! escaped);
            CHECK(env.startCalls == 0);
            CHECK(env.closeCalls == 1);
            CHECK(std::holds_alternative<Preserved>(controller.playback()));
            CHECK(env.destroyStateCalls == 0);
            CHECK(env.paInitialized);
            controller.shutdown();
            CHECK(env.destroyStateCalls == 0);
        }
        {
            // 11c: preparePlugin calls failAndClose and throws -> clean teardown, exitRequested, no rollback.
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            env.onPreparePlugin = [&](FakeAsioEnv&)
            {
                if (controllerPtr != nullptr)
                    controllerPtr->failAndClose("fatal initial load");
                throw std::runtime_error("fatal initial load");
            };
            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;
            bool escaped = false;
            try
            {
                controller.apply(good);
            }
            catch (...)
            {
                escaped = true;
            }
            CHECK(! escaped);
            CHECK(env.startCalls == 0);
            CHECK(! env.streamOpen);
            CHECK(controller.exitRequested());
            CHECK(controller.result().error.find("fatal initial load") != std::string::npos);
            controller.shutdown();
            CHECK(std::holds_alternative<Closed>(controller.playback()));
        }
    }

    void testCommit()
    {
        const AudioSettings good { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 };
        const AudioSettings next { .driver = "Example ASIO", .input = 2, .firstOutput = 3, .frames = 64 };

        // 1. Restore / confirmed persistence: never saves on start, contention, rollback, invalidation, or repeat tick.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(true));
            controller.apply(good);
            CHECK(env.saveCalls == 0);

            // Callbacks with skips only (processedBlocks == 0) must not save.
            env.state->stats.recordCallbackFrames(128, 128);
            env.state->stats.hostSkips.fetch_add(1, std::memory_order_relaxed);
            controller.tick();
            CHECK(env.saveCalls == 0);

            // First confirmed processed block saves exactly once.
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            CHECK(env.saveCalls == 1);
            CHECK(env.savedSettings.size() == 1 && env.savedSettings[0] == good);

            // Repeated ticks while Playing do not save again.
            env.state->stats.processedBlocks.fetch_add(5, std::memory_order_release);
            env.nowMs += 100;
            controller.tick();
            CHECK(env.saveCalls == 1);
            controller.shutdown();

            // Failed candidate rollback must NOT save.
            FakeAsioEnv env2;
            AsioSessionHooks hooks = env2.makeHooks(true);
            int failOnce = 1;
            const auto basePrepare = hooks.preparePlugin;
            hooks.preparePlugin = [&](const StreamReport& r, const AudioSettings& s, AsioAttempt& a, std::string& err)
            {
                if (failOnce > 0 && s.frames == 64)
                {
                    --failOnce;
                    err = "configure rejected";
                    return false;
                }
                return basePrepare(r, s, a, err);
            };
            AsioSessionController c2(std::move(hooks));
            c2.apply(good);
            env2.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            c2.tick();
            CHECK(env2.saveCalls == 1);

            c2.apply(next); // fails configure -> rolls back to good
            env2.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            c2.tick();
            CHECK(std::holds_alternative<Playing>(c2.playback()));
            CHECK(env2.saveCalls == 1); // rollback did NOT save

            // Delayed invalidation reopen must NOT save.
            env2.generation.fetch_add(1, std::memory_order_release);
            c2.tick();
            env2.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            c2.tick();
            CHECK(env2.saveCalls == 1);

            // Save failure reports error while keeping audio playing.
            env2.failSave = true;
            c2.apply(next);
            env2.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            c2.tick();
            CHECK(std::holds_alternative<Playing>(c2.playback()));
            CHECK(env2.saveErrorCalls == 1);
            CHECK(! c2.lastSaveError().empty());
            c2.shutdown();
        }

        // 2. Positional launch (persistConfirmed = false) bypasses save until user Apply enables persistence.
        {
            FakeAsioEnv env;
            AsioSessionController controller(env.makeHooks(false));
            controller.apply(good);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));
            CHECK(env.saveCalls == 0);

            controller.setPersistConfirmed(true);
            controller.apply(next);
            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(env.saveCalls == 1);
            CHECK(env.savedSettings.size() == 1 && env.savedSettings[0] == next);
            controller.shutdown();
        }
    }

    void testSettingsDialog()
    {
        const AsioDeviceDescriptor sixOut {
            .index = 0, .name = "Example ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 6
        };
        const AsioDeviceDescriptor oddOut {
            .index = 1, .name = "Five Out ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 5
        };
        const AsioDeviceDescriptor twoOut {
            .index = 2, .name = "Stereo ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 2
        };
        const AsioDeviceDescriptor monoOut {
            .index = 3, .name = "Mono ASIO", .isAsio = true, .maxInputChannels = 1, .maxOutputChannels = 1
        };

        // 1. Available output pair starts per device.
        CHECK((availableOutputPairStarts(sixOut) == std::vector<int> { 1, 3, 5 }));
        CHECK((availableOutputPairStarts(oddOut) == std::vector<int> { 1, 3 }));
        CHECK((availableOutputPairStarts(twoOut) == std::vector<int> { 1 }));
        CHECK(availableOutputPairStarts(monoOut).empty());

        // 2. Reject invalid output pair after switching from 6-output driver (5-6) to 2-output driver.
        const std::array<AsioDeviceDescriptor, 2> devs { sixOut, twoOut };
        AudioSettings draft { .driver = "Example ASIO", .input = 2, .firstOutput = 5, .frames = 128 };
        CHECK(isDraftValid(draft, devs));
        draft.driver = "Stereo ASIO";
        CHECK(! isDraftValid(draft, devs));
        draft.firstOutput = 1;
        CHECK(isDraftValid(draft, devs));

        // 3. totalLatencyMs: never sums missing, negative, or non-finite latency as zero.
        {
            const StreamReport complete {
                .rate = 48000.0, .driverFrames = 128, .inputMs = 2.5, .outputMs = 3.25, .pluginSamples = 16
            };
            const auto sum = totalLatencyMs(complete);
            CHECK(sum.has_value() && std::fabs(*sum - 5.75) < 1e-6);

            const StreamReport missingIn {
                .rate = 48000.0, .driverFrames = 128, .inputMs = std::nullopt, .outputMs = 3.25, .pluginSamples = 16
            };
            CHECK(! totalLatencyMs(missingIn).has_value());

            const StreamReport missingOut {
                .rate = 48000.0, .driverFrames = 128, .inputMs = 2.5, .outputMs = std::nullopt, .pluginSamples = 16
            };
            CHECK(! totalLatencyMs(missingOut).has_value());

            const StreamReport negative {
                .rate = 48000.0, .driverFrames = 128, .inputMs = -1.0, .outputMs = 2.0, .pluginSamples = 16
            };
            CHECK(! totalLatencyMs(negative).has_value());

            const StreamReport nonFinite { .rate = 48000.0,
                                           .driverFrames = 128,
                                           .inputMs = std::numeric_limits<double>::quiet_NaN(),
                                           .outputMs = 2.0,
                                           .pluginSamples = 16 };
            CHECK(! totalLatencyMs(nonFinite).has_value());
        }

        // 4. Dialog actions: disabled mid-transition, inactive/mismatched panel refusal, unavailable device,
        //    draft cancel leaves playing audio untouched, startup cancel leaves Idle.
        {
            FakeAsioEnv env;
            AsioSessionController* controllerPtr = nullptr;
            std::optional<DialogActions> actionsMidTransition;
            env.onStateChanged = [&](FakeAsioEnv&)
            {
                if (controllerPtr != nullptr && controllerPtr->busy() && ! actionsMidTransition.has_value())
                {
                    actionsMidTransition = dialogActions(
                        *controllerPtr,
                        AudioSettings { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 });
                }
            };

            AsioSessionController controller(env.makeHooks(false));
            controllerPtr = &controller;

            // Idle before launch (e.g. invalid settings recovery): Retry enabled, Apply disabled until device list
            // is refreshed, Cancel enabled (startup cancel leaves Idle).
            controller.setIdleError("invalid saved file");
            const AudioSettings initial { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 };
            const DialogActions idleActions = dialogActions(controller, initial);
            CHECK(! idleActions.canApply);
            CHECK(idleActions.canRetry);
            CHECK(! idleActions.canOpenPanel);
            CHECK(idleActions.canCancel);

            controller.apply(initial);
            CHECK(actionsMidTransition.has_value());
            if (actionsMidTransition.has_value())
            {
                CHECK(! actionsMidTransition->canApply);
                CHECK(! actionsMidTransition->canRetry);
                CHECK(! actionsMidTransition->canOpenPanel);
                CHECK(! actionsMidTransition->canCancel);
            }

            env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
            controller.tick();
            CHECK(std::holds_alternative<Playing>(controller.playback()));

            SettingsDialog dialog { .draft = initial, .live = controller.report() };
            const DialogActions playingSame = dialogActions(controller, dialog.draft);
            CHECK(playingSame.canApply);
            CHECK(! playingSame.canRetry);
            CHECK(playingSame.canOpenPanel);
            CHECK(playingSame.canCancel);

            // Editing draft to a different driver disables ASIO Control Panel; Cancel discards draft.
            dialog.draft.driver = "Backup ASIO";
            dialog.draft.firstOutput = 3;
            const DialogActions playingDiffInvalid = dialogActions(controller, dialog.draft);
            CHECK(! playingDiffInvalid.canApply);
            CHECK(! playingDiffInvalid.canOpenPanel);

            dialog.draft.firstOutput = 1;
            const DialogActions playingDiffValid = dialogActions(controller, dialog.draft);
            CHECK(playingDiffValid.canApply);
            CHECK(! playingDiffValid.canOpenPanel);

            // Discarding draft keeps controller Playing on initial settings.
            dialog.draft = initial;
            if (const auto* p = std::get_if<Playing>(&controller.playback()))
                CHECK(p->current == initial);

            controller.shutdown();
            const DialogActions closedActions = dialogActions(controller, initial);
            CHECK(! closedActions.canApply);
            CHECK(! closedActions.canRetry);
            CHECK(! closedActions.canOpenPanel);
        }

        // 5. Ownerless recovery Cancel/close while Starting latches exit (never enters loop or saves),
        //    DialogBox failure latches exit, confirmed Playing dismissal does not exit, and ordinary
        //    owned settings Cancel does not exit.
        {
            const AudioSettings initial { .driver = "Example ASIO", .input = 2, .firstOutput = 1, .frames = 128 };

            // 5a: Ownerless Cancel while Starting latches exit and blocks later confirmation/save.
            {
                FakeAsioEnv env;
                AsioSessionController controller(env.makeHooks(true));
                controller.apply(initial);
                CHECK(std::holds_alternative<Starting>(controller.playback()));

                applySettingsDialogDismiss(true, true, false, controller);
                CHECK(controller.exitRequested());

                // Even if audio block arrives before shutdown unwinds, tick must NOT confirm or save.
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
                controller.tick();
                CHECK(! std::holds_alternative<Playing>(controller.playback()));
                CHECK(env.saveCalls == 0);

                const SessionFinish done = finishAsioSession(controller, 1);
                CHECK(! done.preservePlayer);
                CHECK(done.exitCode == 1);
                CHECK(std::holds_alternative<Closed>(controller.playback()));
            }

            // 5b: Ownerless Cancel while Starting where shutdown() itself fails stop -> Preserved after shutdown.
            {
                FakeAsioEnv env;
                AsioSessionController controller(env.makeHooks(true));
                controller.apply(initial);
                CHECK(std::holds_alternative<Starting>(controller.playback()));
                applySettingsDialogDismiss(true, true, false, controller);
                CHECK(controller.exitRequested());

                // Stop fails during recovery shutdown -> finishAsioSession MUST report preservePlayer == true
                // AFTER shutdown() and must NOT destroy callback state or plugin.
                env.failStop = true;
                const SessionFinish done = finishAsioSession(controller, 1);
                CHECK(done.preservePlayer);
                CHECK(done.exitCode != 0);
                CHECK(std::holds_alternative<Preserved>(controller.playback()));
                CHECK(env.destroyStateCalls == 0);
                CHECK(env.pluginLoaded);
                CHECK(env.paInitialized);
            }

            // 5c: Ownerless DialogBoxParamW failure latches exit.
            {
                FakeAsioEnv env;
                AsioSessionController controller(env.makeHooks(false));
                controller.setIdleError("invalid settings");
                applySettingsDialogDismiss(true, true, true, controller);
                CHECK(controller.exitRequested());
                const SessionFinish done = finishAsioSession(controller, 1);
                CHECK(! done.preservePlayer);
                CHECK(done.exitCode == 1);
            }

            // 5d: Ownerless confirmed Playing automatic dismissal (IDOK) keeps session running.
            {
                FakeAsioEnv env;
                AsioSessionController controller(env.makeHooks(true));
                controller.apply(initial);
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
                controller.tick();
                CHECK(std::holds_alternative<Playing>(controller.playback()));

                applySettingsDialogDismiss(true, false, false, controller);
                CHECK(! controller.exitRequested());
                const SessionFinish done = finishAsioSession(controller, 0);
                CHECK(! done.preservePlayer);
                CHECK(done.exitCode == 0);
            }

            // 5e: Ordinary owned settings Cancel while Playing or Starting does NOT exit.
            {
                FakeAsioEnv env;
                AsioSessionController controller(env.makeHooks(false));
                controller.apply(initial);
                applySettingsDialogDismiss(false, true, false, controller);
                CHECK(! controller.exitRequested());
                env.state->stats.processedBlocks.fetch_add(1, std::memory_order_release);
                controller.tick();
                CHECK(std::holds_alternative<Playing>(controller.playback()));

                applySettingsDialogDismiss(false, true, false, controller);
                CHECK(! controller.exitRequested());
                controller.shutdown();
            }
        }
    }

    void testGateDecrementIsFinalAccess()
    {
        for (int iter = 0; iter < 200; ++iter)
        {
            auto gate = std::make_unique<AsioCallbackGate>();
            std::atomic<bool> entered { false };
            std::atomic<bool> release { false };
            std::thread worker(
                [&]
                {
                    const AsioCallbackGate::Scope scope(*gate);
                    entered.store(true, std::memory_order_release);
                    entered.notify_one();
                    release.wait(false, std::memory_order_acquire);
                });
            entered.wait(false, std::memory_order_acquire);
            gate->beginShutdown();
            release.store(true, std::memory_order_release);
            release.notify_one();
            gate->waitForCallbacksToFinish();
            // Destroy gate immediately once activeCount reaches 0.
            gate.reset();
            worker.join();
        }
    }
#if defined(SOUNDOR_PATCHED_PA_ASIO_FILE) && defined(SOUNDOR_UPSTREAM_PA_ASIO_FILE)
    void testPortAudioBackendAdaptation()
    {
        auto readAll = [](const char* path) -> std::string
        {
            std::ifstream stream(path);
            if (! stream)
                return {};
            std::ostringstream buffer;
            buffer << stream.rdbuf();
            return buffer.str();
        };

        const std::string patched = readAll(SOUNDOR_PATCHED_PA_ASIO_FILE);
        const std::string upstream = readAll(SOUNDOR_UPSTREAM_PA_ASIO_FILE);
        CHECK(! patched.empty());
        CHECK(! upstream.empty());

        // F4: generated private pa_asio.cpp must never call ASIOSetSampleRate()
        // and must reject any current-rate mismatch with paInvalidSampleRate.
        CHECK(patched.find("ASIOSetSampleRate(") == std::string::npos);
        CHECK(patched.find("if (oldRate != sampleRate){\n        result = paInvalidSampleRate;") != std::string::npos);

        // F2: EnsureCallbackHasCompleted must propagate paTimedOut on both
        // StopStream and AbortStream without silently succeeding.
        CHECK(patched.find("static PaError EnsureCallbackHasCompleted( PaAsioStream *stream )") != std::string::npos);
        CHECK(patched.find("return stream->reenterCount == -1 ? paNoError : paTimedOut;") != std::string::npos);
        const std::string propagatedCall = "PaError callbackResult = EnsureCallbackHasCompleted( stream );";
        size_t count = 0;
        size_t pos = 0;
        while ((pos = patched.find(propagatedCall, pos)) != std::string::npos)
        {
            ++count;
            pos += propagatedCall.size();
        }
        CHECK(count == 2);
        CHECK(patched.find("        EnsureCallbackHasCompleted( stream );") == std::string::npos);

        // B1: private accessors for generation, preservation, latency validity, and actual driver frames.
        CHECK(patched.find("extern \"C\" unsigned long SoundorAsioGeneration()") != std::string::npos);
        CHECK(patched.find("extern \"C\" bool SoundorAsioPreserved()") != std::string::npos);
        CHECK(patched.find("extern \"C\" bool SoundorAsioLatencyValid()") != std::string::npos);
        CHECK(patched.find("extern \"C\" unsigned long SoundorAsioDriverFrames()") != std::string::npos);

        // B1: checked ASIODisposeBuffers() runs before freeing stream memory in both failed-open and CloseStream,
        // latching SoundorAsioPreserved on disposal failure.
        const size_t errorLabel = patched.find("error:\n    PA_DEBUG((\"goto errored\\n\"));");
        const size_t closeFn = patched.find("static PaError CloseStream( PaStream* s )");
        CHECK(errorLabel != std::string::npos);
        CHECK(closeFn != std::string::npos && closeFn > errorLabel);
        if (errorLabel != std::string::npos && closeFn != std::string::npos && closeFn > errorLabel)
        {
            const std::string_view openErr(patched.data() + errorLabel, closeFn - errorLabel);
            const size_t errDispose = openErr.find("ASIODisposeBuffers()");
            const size_t errFree = openErr.find("PaUtil_FreeMemory( stream );");
            CHECK(errDispose != std::string_view::npos);
            CHECK(errFree != std::string_view::npos);
            CHECK(errDispose < errFree);
            CHECK(openErr.find("InterlockedExchange(&soundorAsioPreserved_, 1);") != std::string_view::npos);
        }
        if (closeFn != std::string::npos)
        {
            const size_t bufferSwitchFn = patched.find("static void bufferSwitch(", closeFn);
            CHECK(bufferSwitchFn != std::string::npos);
            if (bufferSwitchFn != std::string::npos)
            {
                const std::string_view closeBody(patched.data() + closeFn, bufferSwitchFn - closeFn);
                const size_t closeDispose = closeBody.find("ASIODisposeBuffers()");
                const size_t closeFree = closeBody.find("PaUtil_FreeMemory( stream );");
                CHECK(closeDispose != std::string_view::npos);
                CHECK(closeFree != std::string_view::npos);
                CHECK(closeDispose < closeFree);
                CHECK(closeBody.find("InterlockedExchange(&soundorAsioPreserved_, 1);") != std::string_view::npos);
            }
        }

        // B1: pre-start ASIOGetSampleRate check and failed ASIOStart remains abortable (isStopped stays 0).
        const size_t startFn = patched.find("static PaError StartStream( PaStream *s )");
        const size_t ensureFn = patched.find("static PaError EnsureCallbackHasCompleted(", startFn);
        CHECK(startFn != std::string::npos && ensureFn != std::string::npos && ensureFn > startFn);
        if (startFn != std::string::npos && ensureFn != std::string::npos && ensureFn > startFn)
        {
            const std::string_view startBody(patched.data() + startFn, ensureFn - startFn);
            const size_t preStartRate = startBody.find("ASIOGetSampleRate( &liveRate )");
            const size_t asioStart = startBody.find("ASIOStart()");
            CHECK(preStartRate != std::string_view::npos);
            CHECK(asioStart != std::string_view::npos);
            CHECK(preStartRate < asioStart);
            const size_t startFail = startBody.find("if( asioError != ASE_OK )", asioStart);
            CHECK(startFail != std::string_view::npos);
            if (startFail != std::string_view::npos)
            {
                const std::string_view failBlock = startBody.substr(startFail);
                CHECK(failBlock.find("stream->isStopped = 1;") == std::string_view::npos);
            }
        }

        // B1: invalidation counter increments on reset, buffer size, latency, and changed/invalid sample rate.
        CHECK(patched.find("InterlockedIncrement(&soundorAsioGeneration_);") != std::string::npos);
        CHECK(patched.find(
                  "ASIOGetLatencies( &stream->asioInputLatencyFrames, &stream->asioOutputLatencyFrames ) == ASE_OK")
              != std::string::npos);

        // Lifetime-independent expected rate bits: published before ASIOCreateBuffers, cleared on close/error,
        // and read in sampleRateChanged without touching non-atomic theAsioStream (and using %f format).
        const size_t createBuffers = patched.find("ASIOCreateBuffers( stream->asioBufferInfos,");
        const size_t captureOpenGen = patched.find("stream->soundorOpenGeneration = SoundorAsioGeneration();");
        const size_t publishRate =
            patched.find("InterlockedExchange64(&soundorAsioExpectedRateBits_, soundorDoubleToBits(sampleRate));");
        CHECK(createBuffers != std::string::npos);
        CHECK(captureOpenGen != std::string::npos);
        CHECK(publishRate != std::string::npos);
        CHECK(captureOpenGen < createBuffers);
        CHECK(publishRate < createBuffers);

        // Validate generated final output-handoff call site immediately after outputBufferConverter.
        const size_t outputConv = patched.find("theAsioStream->outputBufferConverter(");
        const size_t pubGate = patched.find("soundor::vst3host::finalizeDriverOutputPublication(", outputConv);
        CHECK(outputConv != std::string::npos);
        CHECK(pubGate != std::string::npos && pubGate > outputConv);
        if (pubGate != std::string::npos)
        {
            const std::string_view gateCall(patched.data() + pubGate, std::min<size_t>(400, patched.size() - pubGate));
            CHECK(gateCall.find("theAsioStream->soundorOpenGeneration") != std::string_view::npos);
            CHECK(gateCall.find("ZeroOutputBuffers( theAsioStream, index )") != std::string_view::npos);
            CHECK(gateCall.find("ASIOOutputReady()") != std::string_view::npos);
        }

        const size_t rateChangedFn = patched.find("static void sampleRateChanged(ASIOSampleRate sRate)\n{");
        const size_t asioMessagesFn = patched.find("static ASIOInt32 asioMessages(", rateChangedFn);
        CHECK(rateChangedFn != std::string::npos && asioMessagesFn != std::string::npos
              && asioMessagesFn > rateChangedFn);
        if (rateChangedFn != std::string::npos && asioMessagesFn != std::string::npos && asioMessagesFn > rateChangedFn)
        {
            const std::string_view rateBody(patched.data() + rateChangedFn, asioMessagesFn - rateChangedFn);
            CHECK(rateBody.find("theAsioStream") == std::string_view::npos);
            CHECK(rateBody.find("InterlockedCompareExchange64(&soundorAsioExpectedRateBits_, 0, 0)")
                  != std::string_view::npos);
            CHECK(rateBody.find("sampleRateChanged : %f") != std::string_view::npos);
            CHECK(rateBody.find("sampleRateChanged : %d") == std::string_view::npos);
        }
        const std::string clearRate = "InterlockedExchange64(&soundorAsioExpectedRateBits_, 0);";
        size_t clearCount = 0;
        size_t clearPos = 0;
        while ((clearPos = patched.find(clearRate, clearPos)) != std::string::npos)
        {
            ++clearCount;
            clearPos += clearRate.size();
        }
        CHECK(clearCount == 2);

        // Upstream source tree must remain unmodified (safe for external source overrides).
        CHECK(upstream.find("ASIOSetSampleRate(") != std::string::npos);
        CHECK(upstream.find("static void EnsureCallbackHasCompleted( PaAsioStream *stream )") != std::string::npos);
    }
#endif
} // namespace

int main()
{
    try
    {
        testParseAsio();
        testSelectDevice();
        testRestore();
        testOutputSelectors();
        testSettingsFile();
        testRender();
        testMonitor();
        testSessionShutdown();
        testRestart();
        testRecovery();
        testCommit();
        testSettingsDialog();
        testGateDecrementIsFinalAccess();
#if defined(SOUNDOR_PATCHED_PA_ASIO_FILE) && defined(SOUNDOR_UPSTREAM_PA_ASIO_FILE)
        testPortAudioBackendAdaptation();
#endif
        if (failures == 0)
            std::printf("soundor_vst3_host_asio_test: all checks passed\n");
        return failures == 0 ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "soundor_vst3_host_asio_test: uncaught exception: %s\n", error.what());
        return 1;
    }
    catch (...)
    {
        std::fprintf(stderr, "soundor_vst3_host_asio_test: uncaught unknown exception\n");
        return 1;
    }
}
