#include "SessionStorage.h"

#include <atomic>
#include <fstream>
#include <stdexcept>
#include <utility>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#else
    #include <fcntl.h>
    #include <unistd.h>

    #include <cerrno>
#endif

namespace soundor::vst3host
{
    namespace
    {
        // Magic/version, canonical VST3 class ID, component byte count, then
        // checksum of the split and both opaque streams. Integers are little-endian.
        constexpr std::string_view magic = "SNDVST3\x01";
        constexpr size_t idLength = 32;
        constexpr size_t headerSize = magic.size() + idLength + 8;
        constexpr size_t maxStateSize = size_t { 16 } * 1024 * 1024;

        uint32_t checksum(uint32_t split, std::span<const uint8_t> bytes)
        {
            // FNV-1a detects accidental corruption before handing bytes to a plugin.
            uint32_t value = 2166136261U;
            for (unsigned int shift = 0; shift < 32; shift += 8)
                value = (value ^ ((split >> shift) & 255U)) * 16777619U;
            for (const auto byte : bytes)
                value = (value ^ byte) * 16777619U;
            return value;
        }

        void appendWord(std::string& out, uint32_t value)
        {
            for (unsigned int shift = 0; shift < 32; shift += 8)
                out.push_back(static_cast<char>((value >> shift) & 255U));
        }

        uint32_t readWord(std::string_view bytes)
        {
            uint32_t result = 0;
            for (unsigned int i = 0; i < 4; ++i)
                result |= static_cast<uint32_t>(static_cast<unsigned char>(bytes[i])) << (8U * i);
            return result;
        }
    } // namespace

    PluginSession::PluginSession(const std::filesystem::path& directory, std::string classId)
        : classId_(std::move(classId))
    {
        if (directory.empty() || classId_.size() != idLength
            || classId_.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
            throw std::invalid_argument("invalid session directory or VST3 class ID");
        path_ = directory / (classId_ + ".v1");
    }

    std::vector<uint8_t> PluginSession::read(size_t& split)
    {
        policy_ = WritePolicy::keepOriginal;
        if (! std::filesystem::exists(path_))
        {
            policy_ = WritePolicy::replace;
            return {};
        }
        if (! std::filesystem::is_regular_file(path_))
            throw std::runtime_error("plugin session is not a regular file");
        std::ifstream input(path_, std::ios::binary);
        input.seekg(0, std::ios::end);
        const std::streamoff end = input.tellg();
        if (end < 0)
            throw std::runtime_error("could not determine plugin session length");
        const auto length = static_cast<uintmax_t>(end);
        if (length > maxStateSize + headerSize)
            throw std::runtime_error("plugin session exceeds the 16 MiB limit");
        input.seekg(0);
        std::string header(headerSize, '\0');
        if (! input || (length >= headerSize && ! input.read(header.data(), static_cast<std::streamsize>(headerSize))))
            throw std::runtime_error("could not read plugin session header");

        policy_ = WritePolicy::backupFirst;
        if (length < headerSize || ! header.starts_with(magic) || header.compare(magic.size(), idLength, classId_) != 0)
            throw std::runtime_error("invalid session header or different plugin class");

        const auto fields = std::string_view(header).substr(magic.size() + idLength);
        const auto componentSize = readWord(fields);
        const size_t size = static_cast<size_t>(length) - headerSize;
        if (size == 0 || componentSize > size)
            throw std::runtime_error("invalid plugin session size");
        std::vector<uint8_t> bytes(size);
        if (! input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))
            || input.peek() != std::char_traits<char>::eof()
            || checksum(componentSize, bytes) != readWord(fields.substr(4)))
            throw std::runtime_error("damaged plugin session");
        split = componentSize;
        return bytes;
    }

    void PluginSession::write(std::span<const uint8_t> bytes, size_t split)
    {
        if (policy_ == WritePolicy::keepOriginal)
            throw std::runtime_error("leaving unreadable plugin session untouched");
        if (bytes.empty() || bytes.size() > maxStateSize || split > bytes.size())
            throw std::runtime_error("empty, invalid or oversized plugin state");

        std::string payload(magic);
        payload.reserve(headerSize + bytes.size());
        payload += classId_;
        const auto componentSize = static_cast<uint32_t>(split);
        appendWord(payload, componentSize);
        appendWord(payload, checksum(componentSize, bytes));
        payload.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());

        if (policy_ == WritePolicy::backupFirst)
        {
            auto backup = path_;
            backup += ".rejected";
            std::filesystem::copy_file(path_, backup);
            policy_ = WritePolicy::replace;
        }
        writeFileAtomically(path_, payload);
    }

    void writeFileAtomically(const std::filesystem::path& path, std::string_view payload)
    {
        const auto parent = path.parent_path();
        if (! parent.empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(parent, ec);
            if (ec)
                throw std::runtime_error("could not create settings directory: " + ec.message());
        }

        static std::atomic<uint64_t> tempCounter { 0 };
#if defined(_WIN32)
        const DWORD pid = GetCurrentProcessId();
        HANDLE handle = INVALID_HANDLE_VALUE;
        std::filesystem::path tempPath;
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t seq = tempCounter.fetch_add(1, std::memory_order_relaxed);
            tempPath =
                parent / (path.filename().wstring() + L".tmp." + std::to_wstring(pid) + L"." + std::to_wstring(seq));
            handle =
                CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle != INVALID_HANDLE_VALUE)
                break;
            if (GetLastError() != ERROR_FILE_EXISTS)
                throw std::runtime_error("could not create temporary settings file (Win32 error "
                                         + std::to_string(GetLastError()) + ')');
        }
        if (handle == INVALID_HANDLE_VALUE)
            throw std::runtime_error("could not allocate a unique temporary settings file");

        struct TempFileGuard
        {
            HANDLE fileHandle = INVALID_HANDLE_VALUE;
            std::filesystem::path filePath;
            bool committed = false;

            void close() noexcept
            {
                if (fileHandle != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(fileHandle);
                    fileHandle = INVALID_HANDLE_VALUE;
                }
            }

            ~TempFileGuard() noexcept
            {
                close();
                if (! committed && ! filePath.empty())
                    DeleteFileW(filePath.c_str());
            }
        } guard { .fileHandle = handle, .filePath = tempPath, .committed = false };

        size_t totalWritten = 0;
        while (totalWritten < payload.size())
        {
            DWORD chunkWritten = 0;
            const auto remaining = static_cast<DWORD>(payload.size() - totalWritten);
            if (WriteFile(guard.fileHandle, payload.data() + totalWritten, remaining, &chunkWritten, nullptr) == 0
                || chunkWritten == 0)
            {
                throw std::runtime_error("failed writing temporary settings file (Win32 error "
                                         + std::to_string(GetLastError()) + ')');
            }
            totalWritten += chunkWritten;
        }
        if (FlushFileBuffers(guard.fileHandle) == 0)
            throw std::runtime_error("failed flushing temporary settings file (Win32 error "
                                     + std::to_string(GetLastError()) + ')');
        guard.close();

        if (MoveFileExW(guard.filePath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0)
            throw std::runtime_error("failed replacing settings file (Win32 error " + std::to_string(GetLastError())
                                     + ')');
        guard.committed = true;
#else
        const auto pid = static_cast<long long>(getpid());
        int fd = -1;
        std::filesystem::path tempPath;
        for (int attempt = 0; attempt < 64; ++attempt)
        {
            const uint64_t seq = tempCounter.fetch_add(1, std::memory_order_relaxed);
            tempPath = parent / (path.filename().string() + ".tmp." + std::to_string(pid) + "." + std::to_string(seq));
            fd = ::open(tempPath.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0)
                break;
            if (errno != EEXIST)
                throw std::runtime_error("could not create temporary settings file");
        }
        if (fd < 0)
            throw std::runtime_error("could not allocate a unique temporary settings file");

        struct PosixTempGuard
        {
            int fileFd = -1;
            std::filesystem::path filePath;
            bool committed = false;

            void close() noexcept
            {
                if (fileFd >= 0)
                {
                    ::close(fileFd);
                    fileFd = -1;
                }
            }

            ~PosixTempGuard() noexcept
            {
                close();
                if (! committed && ! filePath.empty())
                    ::unlink(filePath.c_str());
            }
        } guard { .fileFd = fd, .filePath = tempPath, .committed = false };

        size_t totalWritten = 0;
        while (totalWritten < payload.size())
        {
            const ssize_t n = ::write(guard.fileFd, payload.data() + totalWritten, payload.size() - totalWritten);
            if (n <= 0)
            {
                if (n < 0 && errno == EINTR)
                    continue;
                throw std::runtime_error("failed writing temporary settings file");
            }
            totalWritten += static_cast<size_t>(n);
        }
        if (::fsync(guard.fileFd) != 0)
            throw std::runtime_error("failed flushing temporary settings file");
        guard.close();

        std::error_code ec;
        std::filesystem::rename(guard.filePath, path, ec);
        if (ec)
            throw std::runtime_error("failed replacing settings file: " + ec.message());
        guard.committed = true;
#endif
    }
} // namespace soundor::vst3host
