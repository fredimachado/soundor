// UI-thread storage for a standalone VST3 instance. Audio routing is independent.
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace soundor::vst3host
{
    void writeFileAtomically(const std::filesystem::path& path, std::string_view payload);

    class PluginSession
    {
    public:
        PluginSession(const std::filesystem::path& directory, std::string classId);

        [[nodiscard]] std::filesystem::path editorSizePath() const
        {
            return path_.parent_path() / (classId_ + ".zoom");
        }

        // Called once on a fresh instance, before opening its editor or starting audio.
        // A rejected controller can leave a partially restored component. In that case
        // only a fresh instance is safe to play. Failure to recreate must abort startup.
        template <typename Instance>
        std::string restore(Instance& plugin)
        {
            bool applying = false;
            try
            {
                size_t split = 0;
                const auto bytes = read(split);
                if (! bytes.empty())
                {
                    applying = true;
                    plugin.setState(bytes.data(), split, bytes.data() + split, bytes.size() - split);
                    policy_ = WritePolicy::replace;
                }
                return {};
            }
            catch (const std::exception& error)
            {
                if (applying)
                    plugin.recreate();
                return error.what();
            }
            catch (...)
            {
                if (applying)
                    plugin.recreate();
                return "unexpected exception restoring plugin state";
            }
        }

        template <typename Instance>
        void save(Instance& plugin)
        {
            size_t split = 0;
            const auto bytes = plugin.getState(split);
            write(bytes, split);
        }

    private:
        std::vector<uint8_t> read(size_t& split);
        void write(std::span<const uint8_t> bytes, size_t split);

        std::string classId_;
        std::filesystem::path path_;
        enum class WritePolicy
        {
            keepOriginal,
            replace,
            backupFirst
        };
        WritePolicy policy_ = WritePolicy::keepOriginal;
    };
} // namespace soundor::vst3host
