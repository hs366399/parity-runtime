#ifndef PARITY_STATE_TELEMETRY_MAILBOX_H
#define PARITY_STATE_TELEMETRY_MAILBOX_H

#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/Core/Result.h>
#include <Parity/State/Property.h>

#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace Parity
{
    template <typename T> struct TelemetrySample
    {
        std::shared_ptr<const T> value;
        StateClock::time_point timestamp;
    };

    // Ordinary workers can publish while the owner drives State. Join all callers before
    // destruction.
    template <typename T> class TelemetryMailbox final
    {
    public:
        TelemetryMailbox() noexcept = default;
        TelemetryMailbox(const TelemetryMailbox&) = delete;
        TelemetryMailbox& operator=(const TelemetryMailbox&) = delete;
        ~TelemetryMailbox()
        {
            // Producers have joined. Release the payload with a closed, empty mailbox.
            std::optional<TelemetrySample<T>> discarded;
            closed_ = true;
            pending_.swap(discarded);
        }

        // Payloads must remain immutable. Newer timestamps replace the pending value.
        // At equal timestamps, the last admitted sample wins.
        [[nodiscard]] Result<bool> Publish(std::shared_ptr<const T> value,
                                           StateClock::time_point timestamp)
        {
            using Out = Result<bool>;
            if (!value)
            {
                return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
            }
            return Detail::GuardResult(
                [&]
                {
                    std::optional<TelemetrySample<T>> incoming(std::in_place, std::move(value),
                                                               timestamp);
                    {
                        const std::lock_guard lock(mutex_);
                        if (closed_)
                        {
                            return Out::Failure(Error::Builtin(ErrorCode::Unavailable));
                        }
                        if (lastTimestamp_ && timestamp < *lastTimestamp_)
                        {
                            return Out::Success(false);
                        }
                        lastTimestamp_ = timestamp;
                        pending_.swap(incoming);
                    }
                    return Out::Success(true);
                });
        }

        // The owner takes at most one sample and applies it to its telemetry property before Flush.
        [[nodiscard]] Result<std::optional<TelemetrySample<T>>> TryTake()
        {
            using Out = Result<std::optional<TelemetrySample<T>>>;
            if (!Detail::CheckOwnerThread(owner_))
            {
                return Out::Failure(Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
            }
            return Detail::GuardResult(
                [&]
                {
                    std::optional<TelemetrySample<T>> sample;
                    {
                        const std::lock_guard lock(mutex_);
                        pending_.swap(sample);
                    }
                    return Out::Success(std::move(sample));
                });
        }

        [[nodiscard]] Result<void> Close()
        {
            using Out = Result<void>;
            if (!Detail::CheckOwnerThread(owner_))
            {
                return Out::Failure(Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
            }
            return Detail::GuardResult(
                [&]
                {
                    std::optional<TelemetrySample<T>> discarded;
                    {
                        const std::lock_guard lock(mutex_);
                        closed_ = true;
                        pending_.swap(discarded);
                    }
                    return Out::Success();
                });
        }

    private:
        const std::thread::id owner_ = std::this_thread::get_id();
        std::mutex mutex_;
        std::optional<TelemetrySample<T>> pending_;
        std::optional<StateClock::time_point> lastTimestamp_;
        bool closed_ = false;
    };
} // namespace Parity

#endif
