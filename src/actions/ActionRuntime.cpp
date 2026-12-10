#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/Core/Log.h>

#include "ActionRuntimeCodec.h"
#include <algorithm>
#include <array>

namespace Parity
{
    struct Detail::ActionRuntimeObservations
    {
        const ActionRuntime::Metrics metrics;
        bool reporting = false;
    };

    namespace
    {
        using Submission = Result<ActionRuntimeSubmission>;

        struct Observations
        {
            CommandDispatcher& dispatcher;
            const std::weak_ptr<Detail::ActionRuntimeObservations> observations;

            void Report(ActionRuntimeMetricKind kind, const InvocationContext& context,
                        std::optional<ErrorCode> error = std::nullopt,
                        std::optional<std::chrono::steady_clock::duration> elapsed =
                            std::nullopt) const noexcept
            {
                const std::string_view id = Detail::IsSafeActionIdentity(context.invocationId)
                                                ? std::string_view(context.invocationId)
                                                : std::string_view{};
                if (!id.empty() && Logger::IsEnabled(LogSeverity::Debug))
                {
                    constexpr std::string_view prefix = "Action invocation ";
                    std::array<char, prefix.size() + InvocationLedger::IdentifierBytes> message;
                    std::ranges::copy(prefix, message.begin());
                    std::ranges::copy(id, message.begin() + prefix.size());
                    PR_LOG_DEBUG((std::string_view(message.data(), prefix.size() + id.size())));
                }
                const auto state = observations.lock();
                if (!state || state->reporting)
                {
                    return;
                }
                state->reporting = true;
                try
                {
                    state->metrics({kind, id, dispatcher.PendingCount(), elapsed, error});
                }
                catch (...)
                {
                    // Observability cannot alter a retained result.
                }
                state->reporting = false;
            }
        };

        struct PendingInvocation
        {
            PendingInvocation(const InvocationContext& request, Observations observations,
                              std::shared_ptr<const Detail::ActionAuditTag> tag,
                              Delegate<void()> wake)
                : context(request), observer(std::move(observations)), audit(std::move(tag)),
                  signal(std::move(wake))
            {
            }

            InvocationReplay Settle(const InvocationOutcome& outcome) noexcept
            {
                auto result = claim->Complete(outcome);
                claim.reset();
                const auto* error = result->TryError();
                const auto code = error ? std::optional(error->Code()) : std::nullopt;
                if (audit)
                {
                    audit->Record(context, code);
                }
                observer.Report(error ? ActionRuntimeMetricKind::Rejection
                                      : ActionRuntimeMetricKind::Execution,
                                context, code, execution);
                completion.set_value(result);
                if (signal)
                {
                    try
                    {
                        signal();
                    }
                    catch (...)
                    {
                    }
                }
                return result;
            }

            const InvocationContext context;
            const Observations observer;
            const std::shared_ptr<const Detail::ActionAuditTag> audit;
            const Delegate<void()> signal;
            std::optional<InvocationClaim> claim;
            std::promise<InvocationReplay> completion;
            std::optional<std::chrono::steady_clock::duration> execution;
        };

        Error MissingRetainedOutcome() noexcept
        {
            return Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutcomeUnavailable);
        }

        InvocationOutcome EncodeTerminal(const Result<ActionInvocationResult>& result)
        {
            if (const auto* error = result.TryError())
            {
                return InvocationOutcome::Failure(*error);
            }
            try
            {
                return Detail::EncodeInvocationOutcome(*result.TryValue());
            }
            catch (...)
            {
                return InvocationOutcome::Failure(MissingRetainedOutcome());
            }
        }

        Result<ActionInvocationResult> Execute(const std::weak_ptr<Detail::ActionRecord>& reference,
                                               const InvocationContext& context,
                                               std::stop_token stop,
                                               const ActionValue::Record& arguments)
        {
            using Out = Result<ActionInvocationResult>;
            const auto record = reference.lock();
            if (!record)
            {
                return Out::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            Detail::ActionRevisionStamp revision;
            auto result = record->DispatchNamed(context, std::move(stop), arguments, &revision);
            if (const auto* error = result.TryError())
            {
                if (revision.current || error->Reason() == "invalid_action_result")
                {
                    return Out::Failure(MissingRetainedOutcome());
                }
                return Out::Failure(*error);
            }
            return Out::Success(ActionInvocationResult{std::move(result).TakeValue(),
                                                       revision.current,
                                                       revision.current != revision.previous});
        }
    } // namespace

    ActionRuntime::ActionRuntime(CommandDispatcher& dispatcher, ActionPolicy policy,
                                 Metrics metrics, InvocationLedger::ClockSource clock)
        : dispatcher_(dispatcher), registry_(std::move(policy)), clock_(clock)
    {
        if (metrics)
        {
            metrics_ = std::make_shared<Detail::ActionRuntimeObservations>(std::move(metrics));
        }
    }

    ActionRuntime::~ActionRuntime()
    {
        PARITY_ASSERT(std::this_thread::get_id() == owner_);
        if (ledger_)
        {
            ledger_->Close();
        }
    }

    Result<ActionRuntimeSubmission> ActionRuntime::Submit(const ActionId& action,
                                                          InvocationContext context,
                                                          ActionValue::Record arguments)
    {
        return SubmitWithSignal(action, std::move(context), std::move(arguments), {});
    }

    Result<ActionRuntimeSubmission> ActionRuntime::SubmitWithSignal(const ActionId& action,
                                                                    InvocationContext context,
                                                                    ActionValue::Record arguments,
                                                                    Delegate<void()> signal)
    {
        return SubmitFiltered(action, std::move(context), std::move(arguments), std::move(signal),
                              nullptr);
    }

    Result<ActionRuntimeSubmission> ActionRuntime::SubmitFiltered(const ActionId& action,
                                                                  InvocationContext context,
                                                                  ActionValue::Record arguments,
                                                                  Delegate<void()> signal,
                                                                  DescriptorAdmission admit)
    {
        if (!Detail::CheckOwnerThread(owner_))
        {
            return Submission::Failure(
                Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        const Observations observer{dispatcher_, metrics_};
        std::shared_ptr<const Detail::ActionAuditTag> audit;
        const auto reject = [&](const Error& error)
        {
            if (audit)
            {
                audit->Record(context, error.Code());
            }
            observer.Report(ActionRuntimeMetricKind::Rejection, context, error.Code());
            return Submission::Failure(error);
        };
        return Detail::GuardResult(
            [&]() -> Submission
            {
                const auto found = registry_.FindNamed(action);
                if (const auto* error = found.TryError())
                {
                    return reject(*error);
                }
                const auto& ref = found.Value();
                const auto record = ref.record_.lock();
                audit = ref.audit_;
                if (const auto error = ref.CheckDispatcher(dispatcher_))
                {
                    return reject(*error);
                }
                const auto permitted = record->CheckDispatch(context, {});
                if (const auto* error = permitted.TryError())
                {
                    return reject(*error);
                }
                if (admit && !admit(*record->Metadata()))
                {
                    return reject(Error::Builtin(ErrorCode::PermissionDenied));
                }
                if (!Detail::IsSafeActionIdentity(context.invocationId))
                {
                    return reject(Error::Builtin(ErrorCode::InvalidArguments,
                                                 ErrorReason::InvalidInvocationKey));
                }
                Detail::CanonicalArguments bytes;
                const auto encoded = Detail::EncodeInvocationArguments(
                    record->incarnation, context.expectedRevision, arguments, bytes);
                if (const auto* error = encoded.TryError())
                {
                    return reject(*error);
                }

                if (!ledger_)
                {
                    ledger_ = std::make_shared<InvocationLedger>(clock_);
                }
                const auto ledger = ledger_;
                auto admitted = ledger->Admit(record->authority->VerifiedId(context.principal),
                                              context.invocationId, record->Id(), bytes.View());
                const auto current = record->CheckDispatch(context, {});
                if (const auto* error = current.TryError())
                {
                    if (auto* entry = admitted.TryValue())
                    {
                        if (auto* claim = std::get_if<InvocationClaim>(entry))
                        {
                            (void)claim->Complete(InvocationOutcome::Failure(*error));
                        }
                    }
                    return reject(*error);
                }
                if (const auto* error = admitted.TryError())
                {
                    return reject(*error);
                }
                auto& entry = admitted.Value();
                if (const auto* replay = std::get_if<InvocationReplay>(&entry))
                {
                    const auto* error = (*replay)->TryError();
                    const auto code = error ? std::optional(error->Code()) : std::nullopt;
                    audit->Record(context, code);
                    observer.Report(ActionRuntimeMetricKind::Replay, context, code);
                    return Submission::Success(ActionRuntimeSubmission(*replay));
                }

                std::shared_ptr<PendingInvocation> pending;
                std::future<InvocationReplay> future;
                try
                {
                    pending = std::make_shared<PendingInvocation>(context, observer, audit,
                                                                  std::move(signal));
                    future = pending->completion.get_future();
                }
                catch (...)
                {
                    auto retained = std::get<InvocationClaim>(entry).Complete(
                        InvocationOutcome::Failure(MissingRetainedOutcome()));
                    audit->Record(context, ErrorCode::Unavailable);
                    observer.Report(ActionRuntimeMetricKind::Rejection, context,
                                    ErrorCode::Unavailable);
                    return Submission::Success(ActionRuntimeSubmission(std::move(retained)));
                }
                pending->claim.emplace(std::move(std::get<InvocationClaim>(entry)));
                auto scheduled = observer.dispatcher.SubmitWithCompletion<ActionInvocationResult>(
                    std::move(context),
                    [weak = ref.record_, arguments = std::move(arguments),
                     pending](const InvocationContext& request, std::stop_token stop)
                    {
                        const auto before = std::chrono::steady_clock::now();
                        auto result = Detail::GuardResult(
                            [&]
                            {
                                return Execute(weak, request, std::move(stop), arguments);
                            });
                        pending->execution = std::chrono::steady_clock::now() - before;
                        return result;
                    },
                    [pending](CommandOutcome<ActionInvocationResult>& outcome)
                    {
                        const auto encoded = EncodeTerminal(outcome.View());
                        (void)pending->Settle(encoded);
                    });
                if (const auto* error = scheduled.TryError())
                {
                    return Submission::Success(ActionRuntimeSubmission(
                        pending->Settle(InvocationOutcome::Failure(*error))));
                }
                observer.Report(ActionRuntimeMetricKind::Admission, pending->context);
                return Submission::Success(ActionRuntimeSubmission(
                    ActionRuntimeTicket(std::move(scheduled).TakeValue(), std::move(future))));
            });
    }
} // namespace Parity
