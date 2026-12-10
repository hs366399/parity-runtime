#ifndef PARITY_CORE_RESULT_H
#define PARITY_CORE_RESULT_H

#include <Parity/Core/Export.h>

#include <concepts>
#include <cstddef>
#include <memory>
#include <new>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

namespace Parity
{
    enum class ErrorCode
    {
        InvalidArguments = 1,
        NotFound = 2,
        Unavailable = 3,
        PermissionDenied = 4,
        Conflict = 5,
        Cancelled = 6,
        Timeout = 7,
        InternalError = 8,
        IoError = 9,
    };

    enum class ErrorReason
    {
        None,
        QueueFull,
        DispatcherClosed,
        InvalidInvocationKey,
        PayloadTooLarge,
        LedgerClosed,
        InvocationMismatch,
        InvocationInProgress,
        DedupCapacity,
        OutcomeUnavailable,
        WrongThread,
        Busy,
        NestedCall,
        InvalidActionId,
        OutOfMemory,
        TypeAllocationFailed,
        TypeCapacityExceeded,
        StartupAllocationFailed,
        StartupThrew,
        LoopAllocationFailed,
        LoopThrew,
        InitialCapacityExceeded,
        CommandCapacityExceeded,
        EventDispatchThrew,
        ObjectDispatchThrew,
        ObjectCreationThrew,
    };

    class Error
    {
    public:
        Error() noexcept = default;
        // Copy caller text into immutable owning storage. Empty diagnostics allocate nothing.
        PARITY_CORE_API Error(ErrorCode code, std::string_view message,
                              std::optional<std::string_view> details = {},
                              std::optional<std::string_view> reason = {});

        [[nodiscard]] static Error Builtin(ErrorCode code,
                                           ErrorReason reason = ErrorReason::None) noexcept
        {
            Error error;
            error.code_ = code;
            error.reason_ = reason;
            return error;
        }

        [[nodiscard]] ErrorCode Code() const noexcept
        {
            return code_;
        }

        [[nodiscard]] PARITY_CORE_API std::string_view Message() const& noexcept;
        [[nodiscard]] PARITY_CORE_API std::optional<std::string_view> Details() const& noexcept;
        [[nodiscard]] PARITY_CORE_API std::optional<std::string_view> Reason() const& noexcept;
        std::string_view Message() const&& = delete;
        std::optional<std::string_view> Details() const&& = delete;
        std::optional<std::string_view> Reason() const&& = delete;

    private:
        struct Diagnostics;
        ErrorCode code_ = ErrorCode::InternalError;
        ErrorReason reason_ = ErrorReason::None;
        std::shared_ptr<const Diagnostics> diagnostics_;
    };

    template <typename T> class [[nodiscard]] Result
    {
    public:
        template <typename... Args>
            requires std::constructible_from<T, Args...>
        static Result Success(Args&&... args)
        {
            return Result(std::in_place_index<0>, std::forward<Args>(args)...);
        }

        static Result Failure(Error error)
        {
            return Result(std::in_place_index<1>, std::move(error));
        }

        Result(const Result&) = default;
        Result(Result&&) = default;

        // Keep the active alternative fixed so a throwing value construction cannot invalidate it.
        Result& operator=(const Result&) = delete;
        Result& operator=(Result&&) = delete;

        [[nodiscard]] bool HasValue() const noexcept
        {
            return value_.index() == 0;
        }

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return HasValue();
        }

        [[nodiscard]] T& Value() &
        {
            return std::get<0>(value_);
        }

        [[nodiscard]] const T& Value() const&
        {
            return std::get<0>(value_);
        }

        const T& Value() const&& = delete;

        [[nodiscard]] T TakeValue() &&
        {
            return std::get<0>(std::move(value_));
        }

        [[nodiscard]] T& operator*() &
        {
            return Value();
        }

        [[nodiscard]] const T& operator*() const&
        {
            return Value();
        }

        const T& operator*() const&& = delete;

        [[nodiscard]] T* operator->() &
        {
            return std::addressof(Value());
        }

        [[nodiscard]] const T* operator->() const&
        {
            return std::addressof(Value());
        }

        const T* operator->() const&& = delete;

        [[nodiscard]] const Error& GetError() const&
        {
            return std::get<1>(value_);
        }

        const Error& GetError() const&& = delete;

        [[nodiscard]] T* TryValue() & noexcept
        {
            return std::get_if<0>(&value_);
        }

        [[nodiscard]] const T* TryValue() const& noexcept
        {
            return std::get_if<0>(&value_);
        }

        const T* TryValue() const&& = delete;

        [[nodiscard]] const Error* TryError() const& noexcept
        {
            return std::get_if<1>(&value_);
        }

        const Error* TryError() const&& = delete;

    private:
        template <std::size_t Index, typename... Args>
        explicit Result(std::in_place_index_t<Index> index, Args&&... args)
            : value_(index, std::forward<Args>(args)...)
        {
        }

        std::variant<T, Error> value_;
    };

    template <> class [[nodiscard]] Result<void>
    {
    public:
        static Result Success() noexcept
        {
            return Result(std::nullopt);
        }

        static Result Failure(Error error)
        {
            return Result(std::move(error));
        }

        Result(const Result&) = default;
        Result(Result&&) = default;
        Result& operator=(const Result&) = delete;
        Result& operator=(Result&&) = delete;

        [[nodiscard]] bool HasValue() const noexcept
        {
            return !error_.has_value();
        }

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return HasValue();
        }

        void Value() const
        {
            if (error_)
            {
                throw std::bad_variant_access();
            }
        }

        [[nodiscard]] const Error& GetError() const&
        {
            if (!error_)
            {
                throw std::bad_variant_access();
            }
            return *error_;
        }

        const Error& GetError() const&& = delete;

        [[nodiscard]] const Error* TryError() const& noexcept
        {
            return error_ ? &*error_ : nullptr;
        }

        const Error* TryError() const&& = delete;

    private:
        explicit Result(std::optional<Error> error) noexcept : error_(std::move(error))
        {
        }

        std::optional<Error> error_;
    };

    namespace Detail
    {
        // Adapt exception-based operations at a framework boundary. A throwing result move
        // after this call remains the responsibility of the caller or its completion channel.
        template <typename F>
        auto GuardResult(F&& callback) -> decltype(std::forward<F>(callback)())
        {
            using Out = decltype(std::forward<F>(callback)());
            try
            {
                return std::forward<F>(callback)();
            }
            catch (const std::bad_alloc&)
            {
                return Out::Failure(Error::Builtin(ErrorCode::Unavailable));
            }
            catch (...)
            {
                return Out::Failure(Error::Builtin(ErrorCode::InternalError));
            }
        }
    } // namespace Detail
} // namespace Parity

#endif
