#include <Parity/Core/Result.h>

#include <string>

namespace Parity
{
    struct Error::Diagnostics
    {
        std::string message;
        std::optional<std::string> details;
        std::optional<std::string> reason;
    };

    namespace
    {
        struct BuiltinDiagnostic
        {
            std::string_view reason;
            std::string_view message;
        };

        constexpr BuiltinDiagnostic GetBuiltinDiagnostic(ErrorReason reason) noexcept
        {
            switch (reason)
            {
            case ErrorReason::QueueFull:
                return {"queue_full", "Command queue is full"};
            case ErrorReason::DispatcherClosed:
                return {"dispatcher_closed", "Command dispatcher is closed"};
            case ErrorReason::InvalidInvocationKey:
                return {"invalid_invocation_key", "Invalid invocation identity"};
            case ErrorReason::PayloadTooLarge:
                return {"payload_too_large", "The payload exceeds the supported limit"};
            case ErrorReason::LedgerClosed:
                return {"ledger_closed", "Invocation ledger is closed"};
            case ErrorReason::InvocationMismatch:
                return {"invocation_mismatch", "Invocation identity has different input"};
            case ErrorReason::InvocationInProgress:
                return {"invocation_in_progress", "Invocation is already in progress"};
            case ErrorReason::DedupCapacity:
                return {"dedup_capacity", "Invocation ledger is full"};
            case ErrorReason::OutcomeUnavailable:
                return {"outcome_unavailable", "Invocation outcome could not be retained"};
            case ErrorReason::WrongThread:
                return {"wrong_thread", "Operation must run on the owner thread"};
            case ErrorReason::Busy:
                return {"busy", "The operation cannot proceed while work is pending"};
            case ErrorReason::NestedCall:
                return {"nested_call", "Command execution is already active"};
            case ErrorReason::InvalidActionId:
                return {{}, "Invalid ID"};
            case ErrorReason::OutOfMemory:
                return {{}, "Out of memory"};
            case ErrorReason::TypeAllocationFailed:
                return {{}, "Could not allocate a type descriptor"};
            case ErrorReason::TypeCapacityExceeded:
                return {{}, "Type registry capacity exceeded"};
            case ErrorReason::StartupAllocationFailed:
                return {{}, "Out of memory during application startup"};
            case ErrorReason::StartupThrew:
                return {{}, "Application startup threw an exception"};
            case ErrorReason::LoopAllocationFailed:
                return {{}, "Out of memory during application loop"};
            case ErrorReason::LoopThrew:
                return {{}, "Application loop threw an exception"};
            case ErrorReason::InitialCapacityExceeded:
                return {{}, "Initial capacity exceeds the slot storage limit"};
            case ErrorReason::CommandCapacityExceeded:
                return {{}, "Command capacity is too large"};
            case ErrorReason::EventDispatchThrew:
                return {{}, "Event dispatch threw an exception"};
            case ErrorReason::ObjectDispatchThrew:
                return {{}, "Dispatch threw an exception"};
            case ErrorReason::ObjectCreationThrew:
                return {{}, "Object creation threw an exception"};
            case ErrorReason::None:
                return {};
            }
            return {};
        }
    } // namespace

    Error::Error(ErrorCode code, std::string_view message, std::optional<std::string_view> details,
                 std::optional<std::string_view> reason)
        : code_(code)
    {
        if (!message.empty() || details || reason)
        {
            diagnostics_ = std::make_shared<const Diagnostics>(
                Diagnostics{std::string(message), std::optional<std::string>(details),
                            std::optional<std::string>(reason)});
        }
    }

    std::string_view Error::Message() const& noexcept
    {
        return diagnostics_ ? std::string_view(diagnostics_->message)
                            : GetBuiltinDiagnostic(reason_).message;
    }

    std::optional<std::string_view> Error::Details() const& noexcept
    {
        return diagnostics_ ? std::optional<std::string_view>(diagnostics_->details) : std::nullopt;
    }

    std::optional<std::string_view> Error::Reason() const& noexcept
    {
        if (diagnostics_)
        {
            return std::optional<std::string_view>(diagnostics_->reason);
        }
        const auto reason = GetBuiltinDiagnostic(reason_).reason;
        return reason.empty() ? std::nullopt : std::optional{reason};
    }
} // namespace Parity
