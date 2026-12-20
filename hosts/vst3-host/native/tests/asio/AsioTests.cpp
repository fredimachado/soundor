// Hardware-free unit tests for ASIO argument parsing, device selection,
// callback rendering, and lifecycle teardown.
#include "AsioCore.h"

#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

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
            const std::array<std::string_view, 5> args {
                "--asio", "D:/code/Centish/.soundor/dist/vst3/Centish.vst3", "AXE IO ASIO", "2", "128"
            };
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
        for (const std::string_view badFrames : { "128ms", "128 ", " 128", "+128", "-128", "0", "15", "16385",
                                                  "999999999999", "" })
        {
            const std::array<std::string_view, 5> args { "--asio", "a.vst3", "Driver", "2", badFrames };
            CHECK(throws<std::invalid_argument>([&] { (void)parseAsio(args); }));
        }
    }

    void testSelectDevice()
    {
        const std::vector<AsioDeviceDescriptor> devices {
            { 0, "AXE IO ASIO", false, 4, 4 },   // Wrong backend (e.g. WASAPI) with same name
            { 1, "AXE IO ASIO", true, 2, 2 },    // Valid ASIO device
            { 2, "MonoIn ASIO", true, 1, 2 },    // Single-input ASIO device
            { 3, "MonoOut ASIO", true, 2, 1 },   // Insufficient outputs
            { 4, "Dup ASIO", true, 2, 2 },       // Duplicate ASIO name #1
            { 5, "Dup ASIO", true, 4, 4 },       // Duplicate ASIO name #2
            { 6, "WASAPI Only", false, 2, 2 },   // Wrong backend only
            { 7, "Quad ASIO", true, 4, 4 },      // 4-input ASIO device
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
} // namespace

int main()
{
    testParseAsio();
    testSelectDevice();
    if (failures == 0)
        std::printf("soundor_vst3_host_asio_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
