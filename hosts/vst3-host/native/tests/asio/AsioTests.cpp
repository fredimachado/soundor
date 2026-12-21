// Hardware-free unit tests for ASIO argument parsing, device selection,
// callback rendering, and lifecycle teardown.
#include "AsioCore.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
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
        // Valid --asio-list
        {
            const std::array<std::string_view, 1> args { "--asio-list" };
            const Request req = parseAsio(args);
            CHECK(std::holds_alternative<List>(req));
        }

        // Valid --asio
        {
            const std::array<std::string_view, 5> args { "--asio", "D:/code/Centish/.soundor/dist/vst3/Centish.vst3",
                                                         "AXE IO ASIO", "2", "128" };
            const Request req = parseAsio(args);
            CHECK(std::holds_alternative<Play>(req));
            if (const auto* play = std::get_if<Play>(&req))
            {
                CHECK(play->bundle == "D:/code/Centish/.soundor/dist/vst3/Centish.vst3");
                CHECK(play->driver == "AXE IO ASIO");
                CHECK(play->input == 2);
                CHECK(play->frames == 128);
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
              .name = "AXE IO ASIO",
              .isAsio = false,
              .maxInputChannels = 4,
              .maxOutputChannels = 4 }, // Wrong backend (e.g. WASAPI) with same name
            { .index = 1,
              .name = "AXE IO ASIO",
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
            const auto selected = selectAsioDevice(devices, "AXE IO ASIO", 2);
            CHECK(selected.index == 1);
            CHECK(selected.name == "AXE IO ASIO");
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
            const auto selected = selectAsioDevice(devices, "Quad ASIO", 3);
            CHECK(selected.index == 7);
            CHECK(selected.inputChannelCount == 3);
            CHECK(selected.outputChannelCount == 2);
            CHECK(selected.inputChannelIndex == 2);
        }

        // Reject out-of-bounds input channel (input=2 on 1-input device, input=0)
        CHECK(throws<std::runtime_error>([&] { (void)selectAsioDevice(devices, "MonoIn ASIO", 2); }));
        CHECK(throws<std::invalid_argument>([&] { (void)selectAsioDevice(devices, "AXE IO ASIO", 0); }));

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
            const std::array<std::string_view, 2> args { "--asio-settings", "D:/Centish.vst3" };
            const Request req = parseAsio(args);
            CHECK(std::holds_alternative<Restore>(req));
            if (const auto* restore = std::get_if<Restore>(&req))
            {
                CHECK(restore->bundle == "D:/Centish.vst3");
                CHECK(! restore->driver.has_value());
                CHECK(! restore->input.has_value());
                CHECK(! restore->frames.has_value());
            }
        }

        // Full overrides in arbitrary order
        {
            const std::array<std::string_view, 8> args { "--asio-settings", "D:/Centish.vst3", "--frames", "128",
                                                         "--driver",        "AXE IO ASIO",     "--input",  "1" };
            const auto restore = std::get<Restore>(parseAsio(args));
            CHECK(restore.bundle == "D:/Centish.vst3");
            CHECK(restore.driver == std::optional<std::string>("AXE IO ASIO"));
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
                const std::array<std::string_view, 4> args { "--asio-settings", "a.vst3", "--Driver", "AXE" };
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

        // Resolve precedence: explicit overrides > saved settings > defaults (AXE IO ASIO, 2, 1, 128)
        {
            const Restore bare {
                .bundle = "a.vst3", .driver = std::nullopt, .input = std::nullopt, .frames = std::nullopt
            };
            const AudioSettings fromMissing = resolve(bare, Missing {});
            CHECK(fromMissing.driver == "AXE IO ASIO");
            CHECK(fromMissing.input == 2);
            CHECK(fromMissing.firstOutput == 1);
            CHECK(fromMissing.frames == 128);

            const AudioSettings saved { .driver = "Focusrite ASIO", .input = 1, .firstOutput = 3, .frames = 64 };
            const AudioSettings fromSaved = resolve(bare, Saved { saved });
            CHECK(fromSaved.driver == "Focusrite ASIO");
            CHECK(fromSaved.input == 1);
            CHECK(fromSaved.firstOutput == 3);
            CHECK(fromSaved.frames == 64);

            // --frames 128 must override saved 64 while keeping saved driver/input/firstOutput
            const Restore framesOverride {
                .bundle = "a.vst3", .driver = std::nullopt, .input = std::nullopt, .frames = 128
            };
            const AudioSettings overridden = resolve(framesOverride, Saved { saved });
            CHECK(overridden.driver == "Focusrite ASIO");
            CHECK(overridden.input == 1);
            CHECK(overridden.firstOutput == 3);
            CHECK(overridden.frames == 128);

            // Independent driver/input overrides over saved
            const Restore driverInput {
                .bundle = "a.vst3", .driver = "AXE IO ASIO", .input = 2, .frames = std::nullopt
            };
            const AudioSettings partial = resolve(driverInput, Saved { saved });
            CHECK(partial.driver == "AXE IO ASIO");
            CHECK(partial.input == 2);
            CHECK(partial.firstOutput == 3);
            CHECK(partial.frames == 64);

            // Invalid saved falls back to defaults plus explicit overrides
            const AudioSettings fromInvalid = resolve(framesOverride, Invalid { .error = "corrupt" });
            CHECK(fromInvalid.driver == "AXE IO ASIO");
            CHECK(fromInvalid.input == 2);
            CHECK(fromInvalid.firstOutput == 1);
            CHECK(fromInvalid.frames == 128);
        }
    }

    void testOutputSelectors()
    {
        const AsioDeviceDescriptor sixOut {
            .index = 0, .name = "AXE IO ASIO", .isAsio = true, .maxInputChannels = 2, .maxOutputChannels = 6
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

    void testSettingsFile()
    {
        const auto root = std::filesystem::temp_directory_path() / "soundor-vst3-host-asio-settings-test";
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root, ec);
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

        const auto file = root / "Centish" / "asio-v1.json";

        // Missing file returns Missing
        CHECK(std::holds_alternative<Missing>(readSettings(file)));

        // Roundtrip save & load (including UTF-8 driver name)
        const AudioSettings first { .driver = "AXE IO ASIO", .input = 2, .firstOutput = 3, .frames = 64 };
        saveSettings(file, first);
        {
            const Saved loaded = readSettings(file);
            CHECK(std::holds_alternative<AudioSettings>(loaded));
            if (const auto* s = std::get_if<AudioSettings>(&loaded))
            {
                CHECK(s->driver == "AXE IO ASIO");
                CHECK(s->input == 2);
                CHECK(s->firstOutput == 3);
                CHECK(s->frames == 64);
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
            R"({"version":1,"driver":"A","input":2,"firstOutput":1})",
            R"({"version":1,"driver":"A","input":2,"firstOutput":1,"frames":128,"extra":true})",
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

            // Pre-sized planar buffer (capacity * 2 floats) filled with stale garbage in the tail.
            std::vector<uint8_t> planar(capacity * 2 * sizeof(float), 0x7F);

            auto fakeProcess = [&](std::span<const float> monoIn, std::span<float> left, std::span<float> right)
            {
                CHECK(monoIn.size() == shortFrames);
                // Confirm selected input is channel 2 (0.4F), NOT channel 1 (0.9F).
                for (float s : monoIn)
                    CHECK(approx(s, 0.4F));
                // Write planar stereo indexed by actual frames (shortFrames), matching Plugin.cpp:1265.
                auto* dst = reinterpret_cast<float*>(planar.data());
                for (size_t i = 0; i < monoIn.size(); ++i)
                {
                    dst[i] = monoIn[i] * 1.0F;                // L = +0.4
                    dst[shortFrames + i] = monoIn[i] * -0.5F; // R = -0.2
                }
                CHECK(extractPlanarStereo(planar, shortFrames, left, right));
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
                             [](std::span<const float> mono, std::span<float> l, std::span<float> r)
                             {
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
                         [](std::span<const float>, std::span<float> l, std::span<float> r)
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
                           [&](std::span<const float>, std::span<float>, std::span<float>)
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
            auto noop = [&](std::span<const float>, std::span<float>, std::span<float>)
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
                         [](std::span<const float>, std::span<float> l, std::span<float> r)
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
                           [](std::span<const float>, std::span<float> l, std::span<float> r)
                           {
                               l[0] = 0.9F;
                               r[0] = -0.9F;
                               return ProcessStatus::failed;
                           }));
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);

            state.gain = asioMonitorTargetGain;
            CHECK(! render(state, ins, 0, outs, 4,
                           [](std::span<const float>, std::span<float> l, std::span<float> r) -> ProcessStatus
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
                [](std::span<const float>, std::span<float> l, std::span<float> r) -> ProcessStatus
                {
                    l[0] = 0.9F;
                    r[0] = 0.9F;
                    throw 42; // NOLINT(bugprone-std-exception-baseclass) -- verify catch(...) on non-std throws
                }));
            CHECK(state.gain == 0.0F);
            CHECK(out0[0] == 0.0F && out1[0] == 0.0F);
        }

        // 7. extractPlanarStereo rejects undersized byte buffers.
        {
            std::vector<uint8_t> undersized(10, 0);
            std::array<float, 4> l {};
            std::array<float, 4> r {};
            CHECK(! extractPlanarStereo(undersized, 4, l, r));
        }
    }

    void testLifetimeActiveCallbackThroughStop()
    {
        AsioCallbackGate gate;
        AsioStats stats;
        std::atomic<bool> callbackEntered { false };
        std::atomic<bool> closeCalled { false };
        std::atomic<bool> allowCallbackExit { false };
        std::atomic<bool> uiDone { false };
        std::atomic<bool> stateDestroyed { false };
        std::atomic<bool> pluginDestroyed { false };
        std::atomic<bool> destroyedWhileCallbackActive { false };
        std::atomic<bool> callbackObservedDestroyed { false };
        std::vector<std::string> order;
        std::thread callbackThread;

        AsioSessionHooks hooks;
        hooks.gate = &gate;
        hooks.stats = &stats;
        hooks.initAudioBackend = [&](std::string&) { return true; };
        hooks.openStream = [&](std::string&) { return true; };
        hooks.loadPlugin = [&](std::string&) { return true; };
        hooks.openEditor = [&](const std::function<void()>& onClosed, std::string&)
        {
            // Close will be requested inside runLoop.
            (void)onClosed;
            return true;
        };
        hooks.startStream = [&](std::string&)
        {
            callbackThread = std::thread(
                [&]
                {
                    const AsioCallbackGate::Scope scope(gate);
                    stats.recordCallbackFrames(128, 128);
                    callbackEntered.store(true, std::memory_order_seq_cst);
                    callbackEntered.notify_all();
                    allowCallbackExit.wait(false, std::memory_order_seq_cst);
                    if (stateDestroyed.load(std::memory_order_seq_cst)
                        || pluginDestroyed.load(std::memory_order_seq_cst))
                    {
                        callbackObservedDestroyed.store(true, std::memory_order_seq_cst);
                    }
                });
            callbackEntered.wait(false, std::memory_order_seq_cst);
            return true;
        };
        hooks.startTimer = [&](const std::function<void()>&) {};
        hooks.cancelTimer = [&] { order.emplace_back("cancelTimer"); };
        hooks.invalidateQueuedWork = [&] { order.emplace_back("invalidateQueuedWork"); };
        hooks.elapsedMsSinceStart = [] { return uint64_t { 10 }; };
        hooks.runLoop = [&] { order.emplace_back("runLoop"); };
        hooks.quitLoop = [&] {};
        hooks.closeEditor = [&] { order.emplace_back("closeEditor"); };
        hooks.stopStream = [&]
        {
            order.emplace_back("stopStream");
            return true;
        };
        hooks.closeStream = [&]
        {
            order.emplace_back("closeStream");
            closeCalled.store(true, std::memory_order_release);
            closeCalled.notify_all();
            return true;
        };
        hooks.destroyCallbackState = [&]
        {
            order.emplace_back("destroyCallbackState");
            if (gate.activeCount() > 0)
                destroyedWhileCallbackActive.store(true, std::memory_order_seq_cst);
            stateDestroyed.store(true, std::memory_order_seq_cst);
        };
        hooks.destroyPlugin = [&]
        {
            order.emplace_back("destroyPlugin");
            if (gate.activeCount() > 0)
                destroyedWhileCallbackActive.store(true, std::memory_order_seq_cst);
            pluginDestroyed.store(true, std::memory_order_seq_cst);
        };
        hooks.terminateAudioBackend = [&] { order.emplace_back("terminateAudioBackend"); };
        hooks.uninitOle = [&] { order.emplace_back("uninitOle"); };

        AsioSessionController controller(std::move(hooks));
        AsioSessionResult result;
        std::thread uiThread(
            [&]
            {
                result = controller.run();
                uiDone.store(true, std::memory_order_seq_cst);
            });

        // Wait until closeStream() has returned on the UI thread, then yield so
        // a faulty mutation that skips waitForCallbacksToFinish() would destroy
        // state before the callback is allowed to exit.
        closeCalled.wait(false, std::memory_order_acquire);
        for (int i = 0; i < 64 && ! uiDone.load(std::memory_order_seq_cst); ++i)
            std::this_thread::yield();

        CHECK(! uiDone.load(std::memory_order_seq_cst));
        CHECK(! stateDestroyed.load(std::memory_order_seq_cst));
        CHECK(! pluginDestroyed.load(std::memory_order_seq_cst));

        allowCallbackExit.store(true, std::memory_order_seq_cst);
        allowCallbackExit.notify_all();

        if (callbackThread.joinable())
            callbackThread.join();
        uiThread.join();

        CHECK(result.exitCode == 0);
        CHECK(! result.preservedCallbackResources);
        CHECK(! destroyedWhileCallbackActive.load());
        CHECK(! callbackObservedDestroyed.load());
        const std::vector<std::string> expected {
            "runLoop",
            "cancelTimer",
            "invalidateQueuedWork",
            "stopStream",
            "closeStream",
            "closeEditor",
            "destroyCallbackState",
            "destroyPlugin",
            "terminateAudioBackend",
            "uninitOle",
        };
        CHECK(order == expected);
    }

    void testLifetimeStartupFailures()
    {
        for (int failStage = 0; failStage < 5; ++failStage)
        {
            AsioCallbackGate gate;
            AsioStats stats;
            bool audioAcquired = false;
            bool streamAcquired = false;
            bool pluginAcquired = false;
            bool runLoopCalled = false;
            bool startStreamCalled = false;
            int closeStreamCalls = 0;
            int destroyStateCalls = 0;
            int destroyPluginCalls = 0;
            int terminateAudioCalls = 0;
            int uninitOleCalls = 0;

            AsioSessionHooks hooks;
            hooks.gate = &gate;
            hooks.stats = &stats;
            hooks.initAudioBackend = [&](std::string& err)
            {
                if (failStage == 0)
                {
                    err = "init failed";
                    return false;
                }
                audioAcquired = true;
                return true;
            };
            hooks.openStream = [&](std::string& err)
            {
                if (failStage == 1)
                {
                    err = "open failed";
                    return false;
                }
                streamAcquired = true;
                return true;
            };
            hooks.loadPlugin = [&](std::string& err)
            {
                if (failStage == 2)
                {
                    err = "load failed";
                    return false;
                }
                pluginAcquired = true;
                return true;
            };
            hooks.openEditor = [&](const std::function<void()>&, std::string& err)
            {
                if (failStage == 3)
                {
                    err = "editor failed";
                    return false;
                }
                return true;
            };
            hooks.startStream = [&](std::string& err)
            {
                startStreamCalled = true;
                if (failStage == 4)
                {
                    err = "start failed";
                    return false;
                }
                return true;
            };
            hooks.startTimer = [](const std::function<void()>&) {};
            hooks.cancelTimer = [] {};
            hooks.runLoop = [&] { runLoopCalled = true; };
            hooks.quitLoop = [] {};
            hooks.closeEditor = [] {};
            hooks.stopStream = [] { return true; };
            hooks.closeStream = [&]
            {
                if (streamAcquired)
                {
                    ++closeStreamCalls;
                    streamAcquired = false;
                }
                return true;
            };
            hooks.destroyCallbackState = [&]
            {
                if (streamAcquired || closeStreamCalls > 0)
                    ++destroyStateCalls;
            };
            hooks.destroyPlugin = [&]
            {
                if (pluginAcquired)
                {
                    ++destroyPluginCalls;
                    pluginAcquired = false;
                }
            };
            hooks.terminateAudioBackend = [&]
            {
                if (audioAcquired)
                {
                    ++terminateAudioCalls;
                    audioAcquired = false;
                }
            };
            hooks.uninitOle = [&] { ++uninitOleCalls; };

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();
            CHECK(result.exitCode != 0);
            CHECK(! result.error.empty());
            CHECK(! runLoopCalled);
            CHECK(startStreamCalled == (failStage == 4));
            CHECK(closeStreamCalls == (failStage >= 2 ? 1 : 0));
            CHECK(destroyPluginCalls == (failStage >= 3 ? 1 : 0));
            CHECK(destroyStateCalls == (failStage >= 2 ? 1 : 0));
            CHECK(terminateAudioCalls == (failStage >= 1 ? 1 : 0));
            CHECK(uninitOleCalls == 1);
        }
    }

    void testLifetimeEditorCloseBeforeLoop()
    {
        AsioCallbackGate gate;
        AsioStats stats;
        bool runLoopCalled = false;
        bool startStreamCalled = false;
        int quitCalls = 0;
        int closeStreamCalls = 0;

        AsioSessionHooks hooks;
        hooks.gate = &gate;
        hooks.stats = &stats;
        hooks.initAudioBackend = [](std::string&) { return true; };
        hooks.openStream = [](std::string&) { return true; };
        hooks.loadPlugin = [](std::string&) { return true; };
        hooks.openEditor = [&](const std::function<void()>& onClosed, std::string&)
        {
            // Simulate editor closed before EventLoop::run() starts.
            onClosed();
            return true;
        };
        hooks.startStream = [&](std::string&)
        {
            startStreamCalled = true;
            return true;
        };
        hooks.runLoop = [&] { runLoopCalled = true; };
        hooks.quitLoop = [&] { ++quitCalls; };
        hooks.closeEditor = [] {};
        hooks.stopStream = [] { return true; };
        hooks.closeStream = [&]
        {
            ++closeStreamCalls;
            return true;
        };
        hooks.destroyCallbackState = [] {};
        hooks.destroyPlugin = [] {};
        hooks.terminateAudioBackend = [] {};
        hooks.uninitOle = [] {};

        AsioSessionController controller(std::move(hooks));
        const AsioSessionResult result = controller.run();
        CHECK(result.exitCode == 0);
        CHECK(! runLoopCalled);
        CHECK(! startStreamCalled);
        CHECK(quitCalls == 1);
        CHECK(closeStreamCalls == 1);
    }

    void testLifetimeRepeatedClose()
    {
        AsioCallbackGate gate;
        AsioStats stats;
        std::function<void()> savedOnClosed;
        int quitCalls = 0;
        int stopCalls = 0;
        int closeCalls = 0;
        int destroyStateCalls = 0;
        int destroyPluginCalls = 0;
        int terminateCalls = 0;
        int uninitOleCalls = 0;

        AsioSessionHooks hooks;
        hooks.gate = &gate;
        hooks.stats = &stats;
        hooks.initAudioBackend = [](std::string&) { return true; };
        hooks.openStream = [](std::string&) { return true; };
        hooks.loadPlugin = [](std::string&) { return true; };
        hooks.openEditor = [&](std::function<void()> onClosed, std::string&)
        {
            savedOnClosed = std::move(onClosed);
            return true;
        };
        hooks.startStream = [](std::string&) { return true; };
        hooks.startTimer = [](const std::function<void()>&) {};
        hooks.cancelTimer = [] {};
        hooks.runLoop = [&]
        {
            savedOnClosed();
            savedOnClosed();
        };
        hooks.quitLoop = [&] { ++quitCalls; };
        hooks.closeEditor = [] {};
        hooks.stopStream = [&]
        {
            ++stopCalls;
            return true;
        };
        hooks.closeStream = [&]
        {
            ++closeCalls;
            return true;
        };
        hooks.destroyCallbackState = [&] { ++destroyStateCalls; };
        hooks.destroyPlugin = [&] { ++destroyPluginCalls; };
        hooks.terminateAudioBackend = [&] { ++terminateCalls; };
        hooks.uninitOle = [&] { ++uninitOleCalls; };

        AsioSessionController controller(std::move(hooks));
        const AsioSessionResult result = controller.run();
        // Repeated manual shutdown and late editorClosed call must be no-ops.
        controller.shutdown();
        if (savedOnClosed)
            savedOnClosed();

        CHECK(result.exitCode == 0);
        CHECK(quitCalls == 1);
        CHECK(stopCalls == 1);
        CHECK(closeCalls == 1);
        CHECK(destroyStateCalls == 1);
        CHECK(destroyPluginCalls == 1);
        CHECK(terminateCalls == 1);
        CHECK(uninitOleCalls == 1);
    }

    void testLifetimeCloseFailurePreservesResources()
    {
        AsioCallbackGate gate;
        AsioStats stats;
        std::atomic<bool> callbackEntered { false };
        std::atomic<bool> allowCallbackExit { false };
        std::atomic<bool> stateDestroyed { false };
        std::atomic<bool> pluginDestroyed { false };
        std::atomic<bool> audioTerminated { false };
        std::atomic<bool> oleUninited { false };
        bool timerCancelled = false;
        bool queuedInvalidated = false;
        std::thread callbackThread;

        AsioSessionHooks hooks;
        hooks.gate = &gate;
        hooks.stats = &stats;
        hooks.initAudioBackend = [](std::string&) { return true; };
        hooks.openStream = [](std::string&) { return true; };
        hooks.loadPlugin = [](std::string&) { return true; };
        hooks.openEditor = [](const std::function<void()>&, std::string&) { return true; };
        hooks.startStream = [&](std::string&)
        {
            callbackThread = std::thread(
                [&]
                {
                    const AsioCallbackGate::Scope scope(gate);
                    callbackEntered.store(true, std::memory_order_seq_cst);
                    callbackEntered.notify_all();
                    allowCallbackExit.wait(false, std::memory_order_seq_cst);
                    // Must still be alive after failed close returned!
                    CHECK(! stateDestroyed.load(std::memory_order_seq_cst));
                    CHECK(! pluginDestroyed.load(std::memory_order_seq_cst));
                });
            callbackEntered.wait(false, std::memory_order_seq_cst);
            return true;
        };
        hooks.startTimer = [](const std::function<void()>&) {};
        hooks.cancelTimer = [&] { timerCancelled = true; };
        hooks.invalidateQueuedWork = [&] { queuedInvalidated = true; };
        hooks.runLoop = [] {};
        hooks.quitLoop = [] {};
        hooks.closeEditor = [] {};
        hooks.stopStream = [] { return true; };
        hooks.closeStream = [] { return false; }; // Close fails while callback is active!
        hooks.destroyCallbackState = [&] { stateDestroyed.store(true, std::memory_order_seq_cst); };
        hooks.destroyPlugin = [&] { pluginDestroyed.store(true, std::memory_order_seq_cst); };
        hooks.terminateAudioBackend = [&] { audioTerminated.store(true, std::memory_order_seq_cst); };
        hooks.uninitOle = [&] { oleUninited.store(true, std::memory_order_seq_cst); };

        AsioSessionController controller(std::move(hooks));
        const AsioSessionResult result = controller.run();

        // Must return without hanging AND preserve callback-owned resources.
        CHECK(result.exitCode != 0);
        CHECK(result.preservedCallbackResources);
        CHECK(timerCancelled);
        CHECK(queuedInvalidated);
        CHECK(gate.shuttingDown());
        CHECK(! stateDestroyed.load());
        CHECK(! pluginDestroyed.load());
        CHECK(! audioTerminated.load());
        CHECK(! oleUninited.load());

        allowCallbackExit.store(true, std::memory_order_seq_cst);
        allowCallbackExit.notify_all();
        if (callbackThread.joinable())
            callbackThread.join();
    }

    void testLifetimeWatchdogTimeoutAndFatalCallback()
    {
        // 1. Missing first callback after 5000ms exits with timeout error.
        {
            AsioCallbackGate gate;
            AsioStats stats;
            std::function<void()> tick;
            uint64_t nowMs = 0;
            int quitCalls = 0;

            AsioSessionHooks hooks;
            hooks.gate = &gate;
            hooks.stats = &stats;
            hooks.initAudioBackend = [](std::string&) { return true; };
            hooks.openStream = [](std::string&) { return true; };
            hooks.loadPlugin = [](std::string&) { return true; };
            hooks.openEditor = [](const std::function<void()>&, std::string&) { return true; };
            hooks.startStream = [](std::string&) { return true; };
            hooks.startTimer = [&](std::function<void()> onTick) { tick = std::move(onTick); };
            hooks.cancelTimer = [] {};
            hooks.elapsedMsSinceStart = [&] { return nowMs; };
            hooks.firstCallbackTimeoutMs = 5000;
            hooks.runLoop = [&]
            {
                nowMs = 4999;
                tick();
                CHECK(quitCalls == 0);
                nowMs = 5000;
                tick();
                CHECK(quitCalls == 1);
            };
            hooks.quitLoop = [&] { ++quitCalls; };
            hooks.closeEditor = [] {};
            hooks.stopStream = [] { return true; };
            hooks.closeStream = [] { return true; };
            hooks.destroyCallbackState = [] {};
            hooks.destroyPlugin = [] {};
            hooks.terminateAudioBackend = [] {};
            hooks.uninitOle = [] {};

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();
            CHECK(result.exitCode != 0);
            CHECK(result.timedOutWaitingForCallback);
            CHECK(! result.callbackFailed);
        }

        // 2. Callback arrived before 5000ms, then fatalError triggers exit.
        {
            AsioCallbackGate gate;
            AsioStats stats;
            std::function<void()> tick;
            uint64_t nowMs = 0;
            int quitCalls = 0;

            AsioSessionHooks hooks;
            hooks.gate = &gate;
            hooks.stats = &stats;
            hooks.initAudioBackend = [](std::string&) { return true; };
            hooks.openStream = [](std::string&) { return true; };
            hooks.loadPlugin = [](std::string&) { return true; };
            hooks.openEditor = [](const std::function<void()>&, std::string&) { return true; };
            hooks.startStream = [](std::string&) { return true; };
            hooks.startTimer = [&](std::function<void()> onTick) { tick = std::move(onTick); };
            hooks.cancelTimer = [] {};
            hooks.elapsedMsSinceStart = [&] { return nowMs; };
            hooks.firstCallbackTimeoutMs = 5000;
            hooks.runLoop = [&]
            {
                stats.recordCallbackFrames(128, 128);
                nowMs = 6000;
                tick();
                CHECK(quitCalls == 0);
                stats.fatalError.store(true, std::memory_order_release);
                tick();
                CHECK(quitCalls == 1);
            };
            hooks.quitLoop = [&] { ++quitCalls; };
            hooks.closeEditor = [] {};
            hooks.stopStream = [] { return true; };
            hooks.closeStream = [] { return true; };
            hooks.destroyCallbackState = [] {};
            hooks.destroyPlugin = [] {};
            hooks.terminateAudioBackend = [] {};
            hooks.uninitOle = [] {};

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();
            CHECK(result.exitCode != 0);
            CHECK(! result.timedOutWaitingForCallback);
            CHECK(result.callbackFailed);
        }
    }

    void testLifetimeStopTimeoutPreservesResources()
    {
        AsioCallbackGate gate;
        AsioStats stats;
        std::atomic<bool> callbackEntered { false };
        std::atomic<bool> allowCallbackExit { false };
        std::atomic<bool> stateDestroyed { false };
        std::atomic<bool> pluginDestroyed { false };
        int stopCalls = 0;
        int closeCalls = 0;
        int terminateCalls = 0;
        int uninitOleCalls = 0;
        std::thread callbackThread;

        AsioSessionHooks hooks;
        hooks.gate = &gate;
        hooks.stats = &stats;
        hooks.initAudioBackend = [](std::string&) { return true; };
        hooks.openStream = [](std::string&) { return true; };
        hooks.loadPlugin = [](std::string&) { return true; };
        hooks.openEditor = [](const std::function<void()>&, std::string&) { return true; };
        hooks.startStream = [&](std::string&)
        {
            callbackThread = std::thread(
                [&]
                {
                    const AsioCallbackGate::Scope scope(gate);
                    callbackEntered.store(true, std::memory_order_seq_cst);
                    callbackEntered.notify_all();
                    allowCallbackExit.wait(false, std::memory_order_seq_cst);
                    CHECK(! stateDestroyed.load(std::memory_order_seq_cst));
                    CHECK(! pluginDestroyed.load(std::memory_order_seq_cst));
                });
            callbackEntered.wait(false, std::memory_order_seq_cst);
            return true;
        };
        hooks.startTimer = [](const std::function<void()>&) {};
        hooks.cancelTimer = [] {};
        hooks.invalidateQueuedWork = [] {};
        hooks.runLoop = [] {};
        hooks.quitLoop = [] {};
        hooks.closeEditor = [] {};
        hooks.stopStream = [&]
        {
            ++stopCalls;
            // Simulates Pa_StopStream returning paTimedOut while callback is still in-flight.
            return false;
        };
        hooks.closeStream = [&]
        {
            ++closeCalls;
            return true;
        };
        hooks.destroyCallbackState = [&] { stateDestroyed.store(true, std::memory_order_seq_cst); };
        hooks.destroyPlugin = [&] { pluginDestroyed.store(true, std::memory_order_seq_cst); };
        hooks.terminateAudioBackend = [&] { ++terminateCalls; };
        hooks.uninitOle = [&] { ++uninitOleCalls; };

        AsioSessionController controller(std::move(hooks));
        const AsioSessionResult result = controller.run();

        CHECK(result.exitCode != 0);
        CHECK(result.preservedCallbackResources);
        CHECK(stopCalls == 1);
        CHECK(closeCalls == 0);
        CHECK(! stateDestroyed.load());
        CHECK(! pluginDestroyed.load());
        CHECK(terminateCalls == 0);
        CHECK(uninitOleCalls == 0);

        allowCallbackExit.store(true, std::memory_order_seq_cst);
        allowCallbackExit.notify_all();
        if (callbackThread.joinable())
            callbackThread.join();
    }

    void testLifetimePartialStartupCleanup()
    {
        // Case A: initAudioBackend acquires PortAudio then fails on driver selection/rate query.
        {
            bool paInitialized = false;
            std::vector<std::string> order;
            AsioSessionHooks hooks;
            hooks.initAudioBackend = [&](std::string& err)
            {
                paInitialized = true;
                err = "selection failed after Pa_Initialize";
                return false;
            };
            hooks.terminateAudioBackend = [&]
            {
                if (paInitialized)
                {
                    order.emplace_back("terminateAudioBackend");
                    paInitialized = false;
                }
            };
            hooks.uninitOle = [&] { order.emplace_back("uninitOle"); };

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();
            CHECK(result.exitCode != 0);
            CHECK(! paInitialized);
            const std::vector<std::string> expected { "terminateAudioBackend", "uninitOle" };
            CHECK(order == expected);
        }

        // Case B: openStream opens PortAudio stream then fails on reported rate verification.
        {
            bool paInitialized = false;
            bool streamOpen = false;
            bool stateAlive = true;
            std::vector<std::string> order;
            AsioSessionHooks hooks;
            hooks.initAudioBackend = [&](std::string&)
            {
                paInitialized = true;
                return true;
            };
            hooks.openStream = [&](std::string& err)
            {
                streamOpen = true;
                err = "reported stream rate mismatch";
                return false;
            };
            hooks.closeStream = [&]
            {
                if (streamOpen)
                {
                    order.emplace_back("closeStream");
                    streamOpen = false;
                }
                return true;
            };
            hooks.destroyCallbackState = [&]
            {
                if (stateAlive)
                {
                    order.emplace_back("destroyCallbackState");
                    stateAlive = false;
                }
            };
            hooks.terminateAudioBackend = [&]
            {
                if (paInitialized)
                {
                    order.emplace_back("terminateAudioBackend");
                    paInitialized = false;
                }
            };
            hooks.uninitOle = [&] { order.emplace_back("uninitOle"); };

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();
            CHECK(result.exitCode != 0);
            CHECK(! streamOpen);
            CHECK(! stateAlive);
            CHECK(! paInitialized);
            const std::vector<std::string> expected { "closeStream", "destroyCallbackState", "terminateAudioBackend",
                                                      "uninitOle" };
            CHECK(order == expected);
        }

        // Case C: loadPlugin loads VST3 plugin then fails on mono-to-stereo layout check.
        // Plugin MUST be destroyed before uninitOle.
        {
            bool paInitialized = false;
            bool streamOpen = false;
            bool stateAlive = true;
            bool pluginAlive = false;
            std::vector<std::string> order;
            AsioSessionHooks hooks;
            hooks.initAudioBackend = [&](std::string&)
            {
                paInitialized = true;
                return true;
            };
            hooks.openStream = [&](std::string&)
            {
                streamOpen = true;
                return true;
            };
            hooks.loadPlugin = [&](std::string& err)
            {
                pluginAlive = true;
                err = "unsupported channel layout";
                return false;
            };
            hooks.closeStream = [&]
            {
                if (streamOpen)
                {
                    order.emplace_back("closeStream");
                    streamOpen = false;
                }
                return true;
            };
            hooks.destroyCallbackState = [&]
            {
                if (stateAlive)
                {
                    order.emplace_back("destroyCallbackState");
                    stateAlive = false;
                }
            };
            hooks.destroyPlugin = [&]
            {
                if (pluginAlive)
                {
                    order.emplace_back("destroyPlugin");
                    pluginAlive = false;
                }
            };
            hooks.terminateAudioBackend = [&]
            {
                if (paInitialized)
                {
                    order.emplace_back("terminateAudioBackend");
                    paInitialized = false;
                }
            };
            hooks.uninitOle = [&] { order.emplace_back("uninitOle"); };

            AsioSessionController controller(std::move(hooks));
            const AsioSessionResult result = controller.run();
            CHECK(result.exitCode != 0);
            CHECK(! pluginAlive);
            CHECK(! streamOpen);
            CHECK(! paInitialized);
            const std::vector<std::string> expected { "closeStream", "destroyCallbackState", "destroyPlugin",
                                                      "terminateAudioBackend", "uninitOle" };
            CHECK(order == expected);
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
        testLifetimeActiveCallbackThroughStop();
        testLifetimeStartupFailures();
        testLifetimeEditorCloseBeforeLoop();
        testLifetimeRepeatedClose();
        testLifetimeCloseFailurePreservesResources();
        testLifetimeWatchdogTimeoutAndFatalCallback();
        testLifetimeStopTimeoutPreservesResources();
        testLifetimePartialStartupCleanup();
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
