#include <Parity/Core/Log.h>

#include <atomic>
#include <cstdio>
#include <exception>
#include <memory>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <utility>

namespace Parity
{
    namespace
    {
        constinit std::atomic<LogSeverity> minimumSeverity{LogSeverity::Trace};
        thread_local LogCallbackBinding* boundCallback = nullptr;
        thread_local LogCallbackBinding* activeCallback = nullptr;
        thread_local bool consoleDestroyed = false;

        struct Console
        {
            Console()
            {
                logger.set_level(spdlog::level::trace);
            }

            ~Console() noexcept
            {
                consoleDestroyed = true;
            }

            spdlog::logger logger{"Parity",
                                  std::make_shared<spdlog::sinks::stderr_color_sink_mt>()};
        };

        spdlog::level::level_enum ToSpdlogLevel(LogSeverity severity) noexcept
        {
            switch (severity)
            {
            case LogSeverity::Trace:
                return spdlog::level::trace;
            case LogSeverity::Debug:
                return spdlog::level::debug;
            case LogSeverity::Info:
                return spdlog::level::info;
            case LogSeverity::Warning:
                return spdlog::level::warn;
            case LogSeverity::Error:
                return spdlog::level::err;
            case LogSeverity::Critical:
                return spdlog::level::critical;
            }
            return spdlog::level::info;
        }

        void WriteConsole(LogSeverity severity, std::string_view message) noexcept
        {
            // Static object teardown can log after this thread's console has been destroyed.
            if (consoleDestroyed)
            {
                std::fputs("Parity: ", stderr);
                if (!message.empty())
                {
                    std::fwrite(message.data(), sizeof(char), message.size(), stderr);
                }
                std::fputc('\n', stderr);
                return;
            }

            try
            {
                thread_local Console console;
                const char* data = message.empty() ? "" : message.data();
                console.logger.log(ToSpdlogLevel(severity),
                                   spdlog::string_view_t(data, message.size()));
            }
            catch (...)
            {
                std::fputs("Parity console logging failed\n", stderr);
            }
        }
    } // namespace

    LogCallbackBinding::LogCallbackBinding(LogCallback callback) noexcept
        : callback_(std::move(callback)), previous_(boundCallback)
    {
        boundCallback = this;
    }

    LogCallbackBinding::~LogCallbackBinding() noexcept
    {
        if (activeCallback == this)
        {
            std::terminate();
        }

        auto** link = &boundCallback;
        while (*link != this)
        {
            if (*link == nullptr)
            {
                std::terminate();
            }
            link = &(*link)->previous_;
        }
        *link = previous_;
    }

    Logger::Logger(ILogSink& sink) noexcept : sink_(sink)
    {
    }

    void Logger::Log(LogSeverity severity, std::string_view message) const noexcept
    {
        sink_.Write(severity, message);
    }

    LogCallbackBinding Logger::BindCallback(LogCallback callback) noexcept
    {
        return LogCallbackBinding(std::move(callback));
    }

    LogSeverity Logger::SetMinimumSeverity(LogSeverity minimum) noexcept
    {
        return minimumSeverity.exchange(minimum, std::memory_order_relaxed);
    }

    bool Logger::IsEnabled(LogSeverity severity) noexcept
    {
        return ToSpdlogLevel(severity) >=
               ToSpdlogLevel(minimumSeverity.load(std::memory_order_relaxed));
    }

    void Logger::LogMessage(LogSeverity severity, std::string_view message) noexcept
    {
        if (IsEnabled(severity))
        {
            Detail::WriteEnabledLogMessage(severity, message);
        }
    }

    void Detail::WriteEnabledLogMessage(LogSeverity severity, std::string_view message) noexcept
    {
        if (boundCallback != nullptr && boundCallback->callback_ && activeCallback == nullptr)
        {
            activeCallback = boundCallback;
            try
            {
                activeCallback->callback_(severity, message);
                activeCallback = nullptr;
                return;
            }
            catch (...)
            {
                activeCallback = nullptr;
            }
        }
        WriteConsole(severity, message);
    }
} // namespace Parity
