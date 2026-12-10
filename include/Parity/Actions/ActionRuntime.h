#ifndef PARITY_ACTIONS_ACTION_RUNTIME_H
#define PARITY_ACTIONS_ACTION_RUNTIME_H

#include <Parity/Actions/ActionRegistry.h>
#include <Parity/Actions/InvocationLedger.h>

namespace Parity
{
    namespace Detail
    {
        struct ActionRuntimeObservations;
    }
    struct ActionInvocationResult
    {
        ActionValue value;
        std::optional<std::uint64_t> revision;
        bool changed = false;
    };

    enum class ActionRuntimeMetricKind
    {
        Admission,
        Execution,
        Replay,
        Rejection,
    };

    struct ActionRuntimeMetric
    {
        ActionRuntimeMetricKind kind;
        std::string_view invocationId;
        std::size_t queueDepth;
        std::optional<std::chrono::steady_clock::duration> execution;
        std::optional<ErrorCode> error;
    };

    // One future owns the retained outcome. A caller wait timeout leaves the claim active.
    class ActionRuntimeTicket final
    {
    public:
        [[nodiscard]] bool RequestCancellation() noexcept
        {
            return cancellation_.RequestCancellation();
        }

        [[nodiscard]] std::future<InvocationReplay> TakeFuture() noexcept
        {
            return std::move(future_);
        }

    private:
        friend class ActionRuntime;
        ActionRuntimeTicket(CommandCancellation cancellation,
                            std::future<InvocationReplay> future) noexcept
            : cancellation_(std::move(cancellation)), future_(std::move(future))
        {
        }

        CommandCancellation cancellation_;
        std::future<InvocationReplay> future_;
    };

    using ActionRuntimeSubmission = std::variant<ActionRuntimeTicket, InvocationReplay>;

    // The dispatcher remains owned by the application and outlives this runtime and its jobs.
    // The runtime, its registry and submissions all belong to the dispatcher owner thread.
    class ActionRuntime final
    {
    public:
        using Metrics = Delegate<void(const ActionRuntimeMetric&)>;

        explicit PARITY_ACTIONS_API
        ActionRuntime(CommandDispatcher& dispatcher, ActionPolicy policy, Metrics metrics = {},
                      InvocationLedger::ClockSource clock = &InvocationLedger::Clock::now);
        PARITY_ACTIONS_API ~ActionRuntime();
        ActionRuntime(const ActionRuntime&) = delete;
        ActionRuntime& operator=(const ActionRuntime&) = delete;

        [[nodiscard]] ActionRegistry& Registry() noexcept
        {
            return registry_;
        }

        [[nodiscard]] bool UsesDispatcher(const CommandDispatcher& dispatcher) const noexcept
        {
            return &dispatcher_ == &dispatcher;
        }

        // A returned replay value is an immediate retained result, including a terminal rejection.
        // A Result error is a request rejected outside the replay window's admitted claims.
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionRuntimeSubmission>
        Submit(const ActionId& action, InvocationContext context, ActionValue::Record arguments);

        // Signal after a queued future becomes ready. The future remains its sole result channel.
        // An immediate settlement can invoke the owner-thread hook before submission returns.
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionRuntimeSubmission>
        SubmitWithSignal(const ActionId& action, InvocationContext context,
                         ActionValue::Record arguments, Delegate<void()> signal);

        // Trusted transport admission checks the exact authorized registration before the ledger.
        // The predicate must be pure and must not call back into the registry.
        using DescriptorAdmission = bool (*)(const ActionDescriptor&) noexcept;
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionRuntimeSubmission>
        SubmitFiltered(const ActionId& action, InvocationContext context,
                       ActionValue::Record arguments, Delegate<void()> signal,
                       DescriptorAdmission admit);

    private:
        const std::thread::id owner_ = std::this_thread::get_id();
        CommandDispatcher& dispatcher_;
        ActionRegistry registry_;
        std::shared_ptr<InvocationLedger> ledger_;
        const InvocationLedger::ClockSource clock_;
        std::shared_ptr<Detail::ActionRuntimeObservations> metrics_;
    };

    // Decode in-process canonical outcome bytes for either a first response or a replay.
    [[nodiscard]] PARITY_ACTIONS_API Result<ActionInvocationResult>
    ReadActionInvocation(const InvocationReplay& outcome);
} // namespace Parity

#endif
