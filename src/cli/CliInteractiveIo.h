#ifndef PARITY_CLI_INTERACTIVE_IO_DETAIL_H
#define PARITY_CLI_INTERACTIVE_IO_DETAIL_H

#include <array>
#include <cstddef>
#include <span>
#include <stop_token>
#include <string_view>
#include <thread>

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace Parity::Cli::Detail
{
    class InteractiveIo
    {
    public:
        static constexpr std::size_t ReadSize = 2048;

        InteractiveIo() = default;
        InteractiveIo(const InteractiveIo&) = delete;
        InteractiveIo& operator=(const InteractiveIo&) = delete;
        ~InteractiveIo();

        [[nodiscard]] bool Open() noexcept;
        [[nodiscard]] bool HasPrompt() const noexcept
        {
            return console_[0] && console_[1];
        }
        [[nodiscard]] bool ConsoleEof(std::string_view line) const noexcept;
        [[nodiscard]] bool Read(std::span<char, ReadSize> bytes, std::size_t& size,
                                std::stop_token stop) noexcept;
        [[nodiscard]] bool Write(std::string_view bytes, bool diagnostic, std::stop_token stop);
        // Both worker stop tokens and queue waiters must already be signaled.
        void Join(std::jthread& reader, std::jthread& writer) noexcept;

    private:
        std::array<bool, 3> console_{};
#if defined(_WIN32)
        std::array<HANDLE, 3> handles_{};
        wchar_t highSurrogate_ = 0;
#elif defined(__linux__)
        [[nodiscard]] bool WaitReady(int fd, short events, std::stop_token stop) const noexcept;
        std::array<int, 3> flags_{-1, -1, -1};
        std::array<int, 2> interrupt_{-1, -1};
#endif
    };
} // namespace Parity::Cli::Detail

#endif
