#include "CliInteractiveIo.h"

#include <algorithm>
#include <cstdint>
#include <string>

#if defined(__linux__)
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Parity::Cli::Detail
{
#if defined(_WIN32)
    namespace
    {
        void AppendUtf8(char*& out, std::uint32_t scalar) noexcept
        {
            if (scalar >= 0x10000)
            {
                *out++ = static_cast<char>(0xf0U | (scalar >> 18));
                *out++ = static_cast<char>(0x80U | ((scalar >> 12) & 0x3fU));
            }
            else if (scalar >= 0x800)
            {
                *out++ = static_cast<char>(0xe0U | (scalar >> 12));
            }
            else if (scalar < 0x80)
            {
                *out++ = static_cast<char>(scalar);
                return;
            }
            *out++ = static_cast<char>((scalar >= 0x800 ? 0x80U : 0xc0U) | ((scalar >> 6) & 0x3fU));
            *out++ = static_cast<char>(0x80U | (scalar & 0x3fU));
        }
    } // namespace

    InteractiveIo::~InteractiveIo() = default;

    bool InteractiveIo::Open() noexcept
    {
        constexpr std::array<std::uint32_t, 3> streams{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE,
                                                       STD_ERROR_HANDLE};
        for (std::size_t i = 0; i < streams.size(); ++i)
        {
            const auto handle = GetStdHandle(streams[i]);
            if (!handle || handle == INVALID_HANDLE_VALUE)
            {
                return false;
            }
            DWORD mode = 0;
            console_[i] = GetConsoleMode(handle, &mode) != 0;
            if (!console_[i])
            {
                DWORD pipe = 0;
                if (GetFileType(handle) != FILE_TYPE_PIPE ||
                    !GetNamedPipeInfo(handle, &pipe, nullptr, nullptr, nullptr) ||
                    (pipe & PIPE_TYPE_MESSAGE) != 0)
                {
                    return false;
                }
            }
            handles_[i] = handle;
        }
        return true;
    }

    bool InteractiveIo::ConsoleEof(std::string_view line) const noexcept
    {
        return console_[0] && line == "\x1a";
    }

    bool InteractiveIo::Read(std::span<char, ReadSize> bytes, std::size_t& size,
                             std::stop_token stop) noexcept
    {
        while (!stop.stop_requested())
        {
            DWORD count = 0;
            if (!console_[0])
            {
                if (!ReadFile(handles_[0], bytes.data(), static_cast<DWORD>(bytes.size()), &count,
                              nullptr) &&
                    GetLastError() != ERROR_BROKEN_PIPE)
                {
                    return false;
                }
                size = count;
                return true;
            }
            // Conversion can emit one NUL for a pending invalid surrogate and three bytes per
            // input unit. A pending valid pair occupies at most four bytes in total.
            std::array<wchar_t, ReadSize / 4> input;
            SetLastError(ERROR_SUCCESS);
            const auto read = ReadConsoleW(handles_[0], input.data(),
                                           static_cast<DWORD>(input.size()), &count, nullptr);
            // A console interrupt can report an aborted read with a successful zero count.
            if ((!read || count == 0) && GetLastError() == ERROR_OPERATION_ABORTED)
            {
                continue;
            }
            if (!read)
            {
                return false;
            }
            char* out = bytes.data();
            for (const auto ch : std::span(input).first(count))
            {
                if (highSurrogate_ != 0)
                {
                    const auto high = static_cast<std::uint32_t>(highSurrogate_);
                    highSurrogate_ = 0;
                    if (ch >= 0xdc00 && ch <= 0xdfff)
                    {
                        AppendUtf8(out, 0x10000U + ((high - 0xd800U) << 10) +
                                            (static_cast<std::uint32_t>(ch) - 0xdc00U));
                        continue;
                    }
                    *out++ = '\0';
                }
                if (ch >= 0xd800 && ch <= 0xdbff)
                {
                    highSurrogate_ = ch;
                }
                else
                {
                    AppendUtf8(out, ch >= 0xdc00 && ch <= 0xdfff ? 0U : ch);
                }
            }
            if (count == 0 && highSurrogate_ != 0)
            {
                highSurrogate_ = 0;
                *out++ = '\0';
            }
            size = static_cast<std::size_t>(out - bytes.data());
            if (size != 0 || count == 0)
            {
                return true;
            }
        }
        return false;
    }

    bool InteractiveIo::Write(std::string_view bytes, bool diagnostic, std::stop_token stop)
    {
        if (bytes.empty())
        {
            return true;
        }
        const auto index = diagnostic ? 2U : 1U;
        if (console_[index])
        {
            const auto length = static_cast<int>(bytes.size());
            const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                                  length, nullptr, 0);
            if (count <= 0)
            {
                return false;
            }
            std::wstring text(static_cast<std::size_t>(count), L'\0');
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), length,
                                    text.data(), count) != count)
            {
                return false;
            }
            std::wstring_view pending(text);
            while (!pending.empty())
            {
                auto countToWrite = std::min<std::size_t>(pending.size(), 4096);
                if (countToWrite < pending.size() && pending[countToWrite] >= 0xdc00 &&
                    pending[countToWrite] <= 0xdfff)
                {
                    --countToWrite;
                }
                DWORD written = 0;
                if (stop.stop_requested() ||
                    !WriteConsoleW(handles_[index], pending.data(),
                                   static_cast<DWORD>(countToWrite), &written, nullptr) ||
                    written == 0)
                {
                    return false;
                }
                pending.remove_prefix(written);
            }
            return true;
        }
        while (!bytes.empty())
        {
            DWORD written = 0;
            const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), 4096));
            if (stop.stop_requested() ||
                !WriteFile(handles_[index], bytes.data(), count, &written, nullptr) || written == 0)
            {
                return false;
            }
            bytes.remove_prefix(written);
        }
        return true;
    }

    void InteractiveIo::Join(std::jthread& reader, std::jthread& writer) noexcept
    {
        // A worker can pass its stop check just before an I/O call. Keep cancelling until both
        // actual thread handles signal. Dedicated workers never submit unrelated synchronous I/O.
        for (auto* worker : {&reader, &writer})
        {
            if (worker->joinable())
            {
                (void)CancelSynchronousIo(worker->native_handle());
            }
        }
        for (auto* worker : {&reader, &writer})
        {
            if (worker->joinable())
            {
                const auto handle = worker->native_handle();
                while (WaitForSingleObject(handle, 10) == WAIT_TIMEOUT)
                {
                    (void)CancelSynchronousIo(handle);
                }
                worker->join();
            }
        }
    }
#elif defined(__linux__)
    InteractiveIo::~InteractiveIo()
    {
        for (int i = 2; i >= 0; --i)
        {
            const auto original = flags_[static_cast<std::size_t>(i)];
            if (original != -1)
            {
                (void)fcntl(i, F_SETFL, original);
            }
        }
        for (int fd : interrupt_)
        {
            if (fd != -1)
            {
                (void)close(fd);
            }
        }
    }

    bool InteractiveIo::Open() noexcept
    {
        for (int fd = 0; fd < 3; ++fd)
        {
            const auto index = static_cast<std::size_t>(fd);
            struct stat info{};
            console_[index] = isatty(fd) != 0;
            if (!console_[index] && (fstat(fd, &info) != 0 || !S_ISFIFO(info.st_mode)))
            {
                return false;
            }
            const int original = fcntl(fd, F_GETFL);
            if (original == -1 || fcntl(fd, F_SETFL, original | O_NONBLOCK) == -1)
            {
                return false;
            }
            flags_[index] = original;
        }
        return pipe2(interrupt_.data(), O_NONBLOCK | O_CLOEXEC) == 0;
    }

    bool InteractiveIo::ConsoleEof(std::string_view) const noexcept
    {
        return false;
    }

    bool InteractiveIo::WaitReady(int fd, short events, std::stop_token stop) const noexcept
    {
        std::array<pollfd, 2> descriptors{{{interrupt_[0], POLLIN, 0}, {fd, events, 0}}};
        while (!stop.stop_requested())
        {
            if (poll(descriptors.data(), descriptors.size(), -1) < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                return false;
            }
            return descriptors[0].revents == 0 && !stop.stop_requested() &&
                   (descriptors[1].revents & POLLNVAL) == 0;
        }
        return false;
    }

    bool InteractiveIo::Read(std::span<char, ReadSize> bytes, std::size_t& size,
                             std::stop_token stop) noexcept
    {
        while (WaitReady(STDIN_FILENO, POLLIN, stop))
        {
            const auto count = read(STDIN_FILENO, bytes.data(), bytes.size());
            if (count >= 0)
            {
                size = static_cast<std::size_t>(count);
                return true;
            }
            if (errno != EINTR && errno != EAGAIN)
            {
                return false;
            }
        }
        return false;
    }

    bool InteractiveIo::Write(std::string_view bytes, bool diagnostic, std::stop_token stop)
    {
        // The dedicated writer exits with this mask. A pipe error must not signal the process.
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGPIPE);
        if (pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0)
        {
            return false;
        }
        const int fd = diagnostic ? STDERR_FILENO : STDOUT_FILENO;
        while (!bytes.empty() && WaitReady(fd, POLLOUT, stop))
        {
            const auto count = write(fd, bytes.data(), bytes.size());
            if (count > 0)
            {
                bytes.remove_prefix(static_cast<std::size_t>(count));
            }
            else if (count == 0 || (errno != EINTR && errno != EAGAIN))
            {
                return false;
            }
        }
        return bytes.empty();
    }

    void InteractiveIo::Join(std::jthread& reader, std::jthread& writer) noexcept
    {
        if (interrupt_[1] != -1)
        {
            ssize_t count;
            do
            {
                count = write(interrupt_[1], "x", 1);
            } while (count < 0 && errno == EINTR);
        }
        if (reader.joinable())
        {
            reader.join();
        }
        if (writer.joinable())
        {
            writer.join();
        }
    }
#else
    InteractiveIo::~InteractiveIo() = default;
    bool InteractiveIo::Open() noexcept
    {
        return false;
    }
    bool InteractiveIo::ConsoleEof(std::string_view) const noexcept
    {
        return false;
    }
    bool InteractiveIo::Read(std::span<char, ReadSize>, std::size_t&, std::stop_token) noexcept
    {
        return false;
    }
    bool InteractiveIo::Write(std::string_view, bool, std::stop_token)
    {
        return false;
    }
    void InteractiveIo::Join(std::jthread&, std::jthread&) noexcept
    {
    }
#endif
} // namespace Parity::Cli::Detail
