// Pure, backend-independent ASIO CLI parsing, device selection, callback
// rendering, and lifecycle coordination. Built and tested even when
// SOUNDOR_VST3_HOST_ASIO is OFF.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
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
} // namespace soundor::vst3host
