#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <variant>

namespace soundor::vst3host
{
    inline constexpr int minAudioChannel = 1;
    inline constexpr int maxAudioChannel = 1024;
    inline constexpr int minAudioFrames = 16;
    inline constexpr int maxAudioFrames = 16384;

    // Shared v1 routing format. The driver field identifies the device on each backend.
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

    struct Missing
    {
    };

    struct Invalid
    {
        std::string error;
    };

    using Saved = std::variant<Missing, Invalid, AudioSettings>;

    bool validAudioDeviceName(std::string_view name) noexcept;
    bool validAudioInput(int first, bool stereo) noexcept;

    Saved readSettings(const std::filesystem::path& path);
    void saveSettings(const std::filesystem::path& path, const AudioSettings& settings);
} // namespace soundor::vst3host
