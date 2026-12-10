#ifndef PARITY_CORE_LOG_H
#define PARITY_CORE_LOG_H

#include <Parity/Core/Export.h>

#include <functional>
#include <string_view>

namespace Parity
{
    enum class LogSeverity
    {
        Debug,
        Info,
        Warning,
        Error,
        Trace,
        Critical,
    };

    namespace Detail
    {
        // For macro calls that already tested the framework threshold.
        PARITY_CORE_API void WriteEnabledLogMessage(LogSeverity severity,
                                                    std::string_view message) noexcept;
    } // namespace Detail

    class ILogSink
    {
    public:
        virtual ~ILogSink() = default;
        virtual void Write(LogSeverity severity, std::string_view message) noexcept = 0;
    };

    using LogCallback = std::function<void(LogSeverity, std::string_view)>;

    class LogCallbackBinding
    {
    public:
        PARITY_CORE_API ~LogCallbackBinding() noexcept;
        LogCallbackBinding(const LogCallbackBinding&) = delete;
        LogCallbackBinding(LogCallbackBinding&&) = delete;
        LogCallbackBinding& operator=(const LogCallbackBinding&) = delete;
        LogCallbackBinding& operator=(LogCallbackBinding&&) = delete;

    private:
        friend class Logger;
        friend void Detail::WriteEnabledLogMessage(LogSeverity, std::string_view) noexcept;

        explicit LogCallbackBinding(LogCallback callback) noexcept;

        LogCallback callback_;
        LogCallbackBinding* previous_;
    };

    class PARITY_CORE_API Logger
    {
    public:
        // The caller owns the sink and keeps it alive for the logger's lifetime.
        explicit Logger(ILogSink& sink) noexcept;

        // Writes synchronously. The sink may use the message view during the call.
        void Log(LogSeverity severity, std::string_view message) const noexcept;

        // The returned binding owns the callback and must be destroyed on the binding thread.
        // An empty callback selects console output for the lifetime of the binding.
        [[nodiscard]] static LogCallbackBinding BindCallback(LogCallback callback) noexcept;

        // Process-wide threshold for the default logger. Trace enables all levels.
        static LogSeverity SetMinimumSeverity(LogSeverity minimum) noexcept;
        [[nodiscard]] static bool IsEnabled(LogSeverity severity) noexcept;

        // Writes enabled messages to the calling thread's callback or the console sink.
        static void LogMessage(LogSeverity severity, std::string_view message) noexcept;

    private:
        ILogSink& sink_;
    };
} // namespace Parity

#define PR_DETAIL_LOG(level, message)                                                              \
    (::Parity::Logger::IsEnabled(::Parity::LogSeverity::level)                                     \
         ? ::Parity::Detail::WriteEnabledLogMessage(::Parity::LogSeverity::level, (message))       \
         : static_cast<void>(0))
#define PR_LOG_TRACE(message) PR_DETAIL_LOG(Trace, (message))
#define PR_LOG_DEBUG(message) PR_DETAIL_LOG(Debug, (message))
#define PR_LOG_INFO(message) PR_DETAIL_LOG(Info, (message))
#define PR_LOG_WARN(message) PR_DETAIL_LOG(Warning, (message))
#define PR_LOG_ERROR(message) PR_DETAIL_LOG(Error, (message))
#define PR_LOG_CRITICAL(message) PR_DETAIL_LOG(Critical, (message))

#endif
