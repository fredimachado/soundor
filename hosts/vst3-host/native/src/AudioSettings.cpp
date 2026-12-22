#include "AudioSettings.h"

#include "Json.h"
#include "SessionStorage.h"

#include <cmath>
#include <cstdint>
#include <fstream>
#include <stdexcept>

namespace soundor::vst3host
{
    namespace
    {
        constexpr size_t maxSettingsBytes = 16384;

        bool isValidUtf8WithoutNul(std::string_view text) noexcept
        {
            size_t i = 0;
            while (i < text.size())
            {
                const auto b0 = static_cast<unsigned char>(text[i]);
                if (b0 == 0)
                    return false;
                if (b0 < 0x80U)
                {
                    ++i;
                    continue;
                }
                size_t extra = 0;
                uint32_t cp = 0;
                uint32_t minCp = 0;
                if ((b0 & 0xE0U) == 0xC0U)
                {
                    extra = 1;
                    cp = b0 & 0x1FU;
                    minCp = 0x80U;
                }
                else if ((b0 & 0xF0U) == 0xE0U)
                {
                    extra = 2;
                    cp = b0 & 0x0FU;
                    minCp = 0x800U;
                }
                else if ((b0 & 0xF8U) == 0xF0U)
                {
                    extra = 3;
                    cp = b0 & 0x07U;
                    minCp = 0x10000U;
                }
                else
                {
                    return false;
                }
                if (i + extra >= text.size())
                    return false;
                for (size_t j = 1; j <= extra; ++j)
                {
                    const auto cont = static_cast<unsigned char>(text[i + j]);
                    if ((cont & 0xC0U) != 0x80U)
                        return false;
                    cp = (cp << 6U) | (cont & 0x3FU);
                }
                if (cp < minCp || cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU))
                    return false;
                i += extra + 1;
            }
            return true;
        }

        bool extractStrictInt(const Json& value, int minValue, int maxValue, int& out) noexcept
        {
            if (! value.isNumber())
                return false;
            const double num = value.asNumber();
            if (! std::isfinite(num) || std::trunc(num) != num)
                return false;
            if (num < static_cast<double>(minValue) || num > static_cast<double>(maxValue))
                return false;
            out = static_cast<int>(num);
            return true;
        }

        void validateSettingsForSave(const AudioSettings& settings)
        {
            if (! validAudioDeviceName(settings.driver))
                throw std::invalid_argument("Audio device name must be non-empty valid UTF-8 without NUL");
            if (! validAudioInput(settings.input, settings.stereoInput))
                throw std::invalid_argument("input channel is out of range");
            if (settings.firstOutput < 1 || settings.firstOutput > maxAudioChannel - 1
                || (settings.firstOutput % 2) != 1)
                throw std::invalid_argument("firstOutput must be an odd positive stereo pair start");
            if (settings.frames < minAudioFrames || settings.frames > maxAudioFrames)
                throw std::invalid_argument("frames is out of range");
            if (settings.alsaPeriods < 2 || settings.alsaPeriods > 4)
                throw std::invalid_argument("ALSA period count is out of range");
            if (settings.alsaRate != 0 && (settings.alsaRate < 8000 || settings.alsaRate > 384000))
                throw std::invalid_argument("ALSA sample rate is out of range");
        }
    } // namespace

    bool validAudioDeviceName(std::string_view name) noexcept
    {
        return ! name.empty() && isValidUtf8WithoutNul(name);
    }

    bool validAudioInput(int first, bool stereo) noexcept
    {
        return first >= minAudioChannel && first <= maxAudioChannel
               && (! stereo || (first % 2 == 1 && first < maxAudioChannel));
    }

    Saved readSettings(const std::filesystem::path& path)
    {
        if (path.empty())
            return Invalid { .error = "settings path is empty" };

        std::error_code ec;
        const auto fileStatus = std::filesystem::status(path, ec);
        if (ec == std::errc::no_such_file_or_directory || fileStatus.type() == std::filesystem::file_type::not_found)
            return Missing {};
        if (ec)
            return Invalid { .error = "could not inspect settings file: " + ec.message() };
        if (fileStatus.type() != std::filesystem::file_type::regular)
            return Invalid { .error = "settings path is not a regular file" };

        std::ifstream input(path, std::ios::binary);
        if (! input)
            return Invalid { .error = "could not open settings file for reading" };

        std::string bytes(maxSettingsBytes + 1, '\0');
        input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (input.bad())
            return Invalid { .error = "failed while reading settings file" };
        const auto count = static_cast<size_t>(input.gcount());
        if (count > maxSettingsBytes)
            return Invalid { .error = "settings file exceeds 16 KiB limit" };
        bytes.resize(count);

        if (! isValidUtf8WithoutNul(bytes))
            return Invalid { .error = "settings file is not valid UTF-8" };

        Json parsed;
        try
        {
            parsed = Json::parseStrictNumbers(bytes);
        }
        catch (const std::exception& error)
        {
            return Invalid { .error = std::string("malformed settings JSON: ") + error.what() };
        }

        if (! parsed.isObject())
            return Invalid { .error = "settings root must be a JSON object" };

        const auto& obj = parsed.asObject();
        // Existing v1 files contain a single input channel.
        const Json* stereo = parsed.find("stereoInput");
        const Json* periods = parsed.find("alsaPeriods");
        const Json* rate = parsed.find("alsaRate");
        if (obj.size() != 5U + (stereo ? 1U : 0U) + (periods ? 1U : 0U) + (rate ? 1U : 0U)
            || (stereo && ! stereo->isBool()))
            return Invalid { .error = "unexpected settings fields or invalid stereoInput flag" };

        const Json* versionVal = parsed.find("version");
        const Json* driverVal = parsed.find("driver");
        const Json* inputVal = parsed.find("input");
        const Json* firstOutputVal = parsed.find("firstOutput");
        const Json* framesVal = parsed.find("frames");
        if (versionVal == nullptr || driverVal == nullptr || inputVal == nullptr || firstOutputVal == nullptr
            || framesVal == nullptr)
        {
            return Invalid { .error = "settings object is missing required fields or has unexpected keys" };
        }

        int version = 0;
        if (! extractStrictInt(*versionVal, 1, 1, version))
            return Invalid { .error = "settings version must be integer 1" };

        if (! driverVal->isString() || ! validAudioDeviceName(driverVal->asString()))
            return Invalid { .error = "settings driver must be a non-empty valid UTF-8 string without NUL" };

        AudioSettings settings;
        settings.driver = driverVal->asString();
        settings.stereoInput = stereo && stereo->asBool();
        if (periods && ! extractStrictInt(*periods, 2, 4, settings.alsaPeriods))
            return Invalid { .error = "ALSA period count must be an integer between 2 and 4" };
        if (rate && ! extractStrictInt(*rate, 8000, 384000, settings.alsaRate))
            return Invalid { .error = "ALSA sample rate must be an integer between 8000 and 384000" };
        if (! extractStrictInt(*inputVal, minAudioChannel, maxAudioChannel, settings.input))
            return Invalid { .error = "settings input must be an integer between 1 and 1024" };
        if (! validAudioInput(settings.input, settings.stereoInput))
            return Invalid { .error = "stereo input must start on an odd channel" };
        if (! extractStrictInt(*firstOutputVal, 1, maxAudioChannel - 1, settings.firstOutput)
            || (settings.firstOutput % 2) != 1)
            return Invalid { .error = "settings firstOutput must be an odd positive integer" };
        if (! extractStrictInt(*framesVal, minAudioFrames, maxAudioFrames, settings.frames))
            return Invalid { .error = "settings frames must be an integer between 16 and 16384" };

        return settings;
    }

    void saveSettings(const std::filesystem::path& path, const AudioSettings& settings)
    {
        if (path.empty() || ! path.has_filename())
            throw std::invalid_argument("settings path must name a file");
        validateSettingsForSave(settings);

        Json json = Json::object();
        json.set("version", 1);
        json.set("driver", settings.driver);
        json.set("input", settings.input);
        if (settings.stereoInput)
            json.set("stereoInput", true);
        json.set("firstOutput", settings.firstOutput);
        json.set("frames", settings.frames);
        if (settings.alsaPeriods != AudioSettings {}.alsaPeriods)
            json.set("alsaPeriods", settings.alsaPeriods);
        if (settings.alsaRate != 0)
            json.set("alsaRate", settings.alsaRate);
        const std::string payload = json.dump() + '\n';
        if (payload.size() > maxSettingsBytes)
            throw std::runtime_error("serialized settings exceed 16 KiB limit");

        writeFileAtomically(path, payload);
    }

} // namespace soundor::vst3host
