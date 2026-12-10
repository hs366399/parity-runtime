#include <Parity/Actions/ActionDeclaration.h>
#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Core/Log.h>

#include "Counter.h"
#include "Test.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        if (const auto* error = result.TryError())
        {
            throw std::runtime_error(std::string(error->Reason().value_or(error->Message())));
        }
        return std::move(result).TakeValue();
    }

    template <typename T>
    void ErrorIs(const Result<T>& result, ErrorCode code, std::string_view reason = {})
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code && (reason.empty() || error->Reason() == reason),
                "Unexpected replay error");
    }

    InvocationLedger::Clock::time_point now{};
    InvocationLedger::Clock::time_point ClockSample() noexcept
    {
        return now;
    }

    Result<void> Wake()
    {
        return Result<void>::Success();
    }

    ActionId Id(std::string_view name)
    {
        return Take(ActionId::Parse(name));
    }

    ActionValue::Record Amount(std::int64_t value)
    {
        return {{"amount", ActionValue{value}}};
    }

    InvocationReplay ReadTicket(ActionRuntimeSubmission submitted, CommandDispatcher& dispatcher)
    {
        auto future = std::get<ActionRuntimeTicket>(submitted).TakeFuture();
        Require(Take(dispatcher.Drain()).processed != 0 &&
                    future.wait_for(1s) == std::future_status::ready,
                "No terminal runtime result");
        return future.get();
    }

    void ReplayAndPolicy()
    {
        auto dispatcher = Take(CommandDispatcher::Create(Wake));
        CounterService counter;
        unsigned approvals = 0;
        std::array<std::size_t, 4> metrics{};
        bool measured = false;
        std::string logged;
        const auto binding = Logger::BindCallback(
            [&](LogSeverity, std::string_view message)
            {
                logged.append(message);
            });
        ActionRuntime runtime(
            *dispatcher,
            ActionPolicy{[&](std::string_view principal, const ActionId&, const InvocationContext&)
                         {
                             ++approvals;
                             return principal == "authorized"
                                        ? Wake()
                                        : Result<void>::Failure(
                                              Error::Builtin(ErrorCode::PermissionDenied));
                         }},
            [&](const ActionRuntimeMetric& metric)
            {
                ++metrics[static_cast<std::size_t>(metric.kind)];
                measured |= metric.kind == ActionRuntimeMetricKind::Execution &&
                            metric.execution.has_value();
            },
            ClockSample);
        auto scope = Take(BindCounter(runtime.Registry(), counter));
        auto& authority = *runtime.Registry().Authority();
        InvocationContext context;
        context.principal = Take(authority.Issue(
            "authorized", {.read = true, .mutateReversible = true, .mutateDestructive = true}));
        context.invocationId = "request.reset";
        context.expectedRevision = 0;
        const auto reset = Id(CounterReset);
        auto queued = Take(runtime.Submit(reset, context, {}));
        ErrorIs(runtime.Submit(reset, context, {}), ErrorCode::Unavailable,
                "invocation_in_progress");
        const auto settled = ReadTicket(std::move(queued), *dispatcher);
        const auto result = Take(ReadActionInvocation(settled));
        Require(result.revision == 0 && !result.changed && approvals == 1,
                "No-op reset advanced state or bypassed approval");

        const auto inc = Id(CounterIncrement);
        auto change = context;
        change.invocationId = "request.increment";
        const auto incremented = Take(ReadActionInvocation(
            ReadTicket(Take(runtime.Submit(inc, change, Amount(4))), *dispatcher)));
        Require(incremented.revision == 1 && incremented.changed &&
                    std::get<std::int64_t>(incremented.value.data) == 4 && counter.Value() == 4,
                "Mutation lost its revision or authoritative value");
        Require(std::get<InvocationReplay>(Take(runtime.Submit(reset, context, {}))) == settled &&
                    approvals == 1 && counter.Value() == 4,
                "Replay issued another approval or reached the handler");
        change.expectedRevision = 1;
        ErrorIs(runtime.Submit(inc, change, Amount(4)), ErrorCode::Conflict, "invocation_mismatch");
        Require(authority.SetGrants(context.principal, {.read = true}),
                "Unable to withdraw grants");
        ErrorIs(runtime.Submit(reset, context, {}), ErrorCode::PermissionDenied, "action_denied");
        Require(measured &&
                    metrics[static_cast<std::size_t>(ActionRuntimeMetricKind::Replay)] == 1 &&
                    metrics[static_cast<std::size_t>(ActionRuntimeMetricKind::Rejection)] >= 3 &&
                    logged.find("request.increment") != std::string::npos &&
                    logged.find("authorized") == std::string::npos,
                "Telemetry lost scope, correlation or redaction");
        const auto audit = Take(runtime.Registry().Audit()->Read());
        Require(audit.records.size() == 6 &&
                    std::string_view(audit.records[0].invocationId.data()) == "request.reset" &&
                    std::string_view(audit.records[0].principalId.data()) == "authorized",
                "Replay and terminal audit records were not correlated once per attempt");
    }

    void CanonicalAndReplacement()
    {
        auto dispatcher = Take(CommandDispatcher::Create(Wake));
        const auto quiet = Logger::BindCallback(
            [](auto, auto)
            {
            });
        ActionRuntime runtime(*dispatcher, {});
        auto scope = Take(runtime.Registry().CreateScope());
        InvocationContext context;
        context.principal = Take(runtime.Registry().Authority()->Issue("person", {.read = true}));
        context.invocationId = "canon.1";
        unsigned calls = 0;
        const std::array parameters{ActionParameter{"left"}, ActionParameter{"right"}};
        const auto included = Take(
            RegisterAction(scope, {"runtime.sum", "Sum two values", ActionRisk::Read, parameters},
                           [&](std::int64_t left, std::int64_t right)
                           {
                               ++calls;
                               return Result<std::int64_t>::Success(left + right);
                           }));
        const auto key = Id("runtime.sum");
        const auto fields = ActionValue::Record{{"left", ActionValue{std::int64_t{1}}},
                                                {"right", ActionValue{std::int64_t{2}}}};
        const auto first = ReadTicket(Take(runtime.Submit(key, context, fields)), *dispatcher);
        Require(!Take(ReadActionInvocation(first)).revision, "Read acquired a mutation revision");
        Require(std::get<InvocationReplay>(
                    Take(runtime.Submit(key, context, {fields[1], fields[0]}))) == first &&
                    calls == 1,
                "Record field order changed replay identity");
        auto differentType = fields;
        differentType[0].value.data = std::uint64_t{1};
        ErrorIs(runtime.Submit(key, context, differentType), ErrorCode::Conflict,
                "invocation_mismatch");
        ErrorIs(runtime.Submit(key, context, {fields[0], fields[0]}), ErrorCode::InvalidArguments,
                "invalid_canonical_input");
        ErrorIs(runtime.Submit(key, context, {{"left", ActionValue{std::string(4096, 'x')}}}),
                ErrorCode::InvalidArguments, "payload_too_large");
        const auto replacement =
            Take(scope.UpdateDescribed<std::int64_t(std::int64_t, std::int64_t)>(
                Take(included.CopyDescriptor()),
                [&](const InvocationContext&, std::stop_token, std::int64_t, std::int64_t)
                {
                    ++calls;
                    return Result<std::int64_t>::Success(42);
                }));
        (void)replacement;
        ErrorIs(runtime.Submit(key, context, fields), ErrorCode::Conflict, "invocation_mismatch");
        Require(calls == 1, "Replacement inherited an invocation or an invalid input executed");
    }

    void TerminalCases()
    {
        auto dispatcher = Take(CommandDispatcher::Create(Wake, 1));
        const auto quiet = Logger::BindCallback(
            [](auto, auto)
            {
            });
        ActionRuntime runtime(*dispatcher, {}, {}, ClockSample);
        auto scope = Take(runtime.Registry().CreateScope());
        InvocationContext context;
        context.principal = Take(runtime.Registry().Authority()->Issue(
            "terminal", {.read = true, .mutateReversible = true}));
        unsigned executions = 0;
        (void)Take(RegisterAction(scope,
                                  {"runtime.large", "Bounded result proof", ActionRisk::Read},
                                  [&]
                                  {
                                      ++executions;
                                      return Result<std::string>::Success(std::string(4096, 'y'));
                                  }));
        (void)Take(RegisterAction(scope, {"runtime.ok", "Small result", ActionRisk::Read}, Wake));
        const auto large = Id("runtime.large");
        const auto small = Id("runtime.ok");
        context.invocationId = "term.large";
        auto pending = Take(runtime.Submit(large, context, {}));
        auto rejected = context;
        rejected.invocationId = "term.rejected";
        const auto full = std::get<InvocationReplay>(Take(runtime.Submit(small, rejected, {})));
        ErrorIs(ReadActionInvocation(full), ErrorCode::Unavailable, "queue_full");
        const auto oversized = ReadTicket(std::move(pending), *dispatcher);
        ErrorIs(ReadActionInvocation(oversized), ErrorCode::Unavailable, "outcome_unavailable");
        Require(std::get<InvocationReplay>(Take(runtime.Submit(large, context, {}))) == oversized &&
                    std::get<InvocationReplay>(Take(runtime.Submit(small, rejected, {}))) == full &&
                    executions == 1,
                "Terminal limits did not retain the first outcome");

        auto cancellation = context;
        cancellation.invocationId = "term.cancel";
        auto cancelled = Take(runtime.Submit(small, cancellation, {}));
        Require(std::get<ActionRuntimeTicket>(cancelled).RequestCancellation(),
                "Could not cancel the queued runtime job");
        const auto terminal = ReadTicket(std::move(cancelled), *dispatcher);
        ErrorIs(ReadActionInvocation(terminal), ErrorCode::Cancelled);
        Require(std::get<InvocationReplay>(Take(runtime.Submit(small, cancellation, {}))) ==
                    terminal,
                "Canceled invocation was not retained once");

        now += InvocationLedger::Retention;
        const auto repeated = ReadTicket(Take(runtime.Submit(large, context, {})), *dispatcher);
        ErrorIs(ReadActionInvocation(repeated), ErrorCode::Unavailable, "outcome_unavailable");
        Require(executions == 2, "The retention window did not expire");
        int effects = 0;
        (void)Take(RegisterAction(
            scope,
            {"runtime.metadata", "Revision fails after an effect", ActionRisk::MutateReversible},
            [&]
            {
                ++effects;
                return Result<std::int64_t>::Success(1);
            },
            {}, {},
            [&]
            {
                return effects == 0
                           ? Result<std::uint64_t>::Success(0)
                           : Result<std::uint64_t>::Failure(Error::Builtin(ErrorCode::Unavailable));
            }));
        const auto mutation = Id("runtime.metadata");
        auto metadata = context;
        metadata.invocationId = "term.metadata";
        const auto postEffect =
            ReadTicket(Take(runtime.Submit(mutation, metadata, {})), *dispatcher);
        ErrorIs(ReadActionInvocation(postEffect), ErrorCode::Unavailable, "outcome_unavailable");
        Require(std::get<InvocationReplay>(Take(runtime.Submit(mutation, metadata, {}))) ==
                        postEffect &&
                    effects == 1,
                "Missing revision metadata retried the mutation");
        cancellation.invocationId = "term.shutdown";
        auto shutDown = Take(runtime.Submit(small, cancellation, {}));
        Require(dispatcher->Shutdown().HasValue(), "Could not shut down runtime dispatcher");
        ErrorIs(ReadActionInvocation(std::get<ActionRuntimeTicket>(shutDown).TakeFuture().get()),
                ErrorCode::Cancelled);
    }

    void RuntimeLifetime()
    {
        auto dispatcher = Take(CommandDispatcher::Create(Wake));
        const auto quiet = Logger::BindCallback(
            [](auto, auto)
            {
            });
        int observations = 0;
        std::future<InvocationReplay> receipt;
        {
            ActionRuntime runtime(*dispatcher, {},
                                  [&](const ActionRuntimeMetric&)
                                  {
                                      ++observations;
                                  });
            auto scope = Take(runtime.Registry().CreateScope());
            const auto action = Id("lifetime.read");
            (void)Take(RegisterAction(
                scope, {action.Text(), "Retire before dispatch", ActionRisk::Read}, Wake));
            InvocationContext request;
            request.invocationId = "lifetime.1";
            request.principal =
                Take(runtime.Registry().Authority()->Issue("caller", {.read = true}));
            auto pending = Take(runtime.Submit(action, request, {}));
            receipt = std::get<ActionRuntimeTicket>(pending).TakeFuture();
        }
        Require(Take(dispatcher->Drain()).processed == 1, "Retired runtime lost its accepted job");
        ErrorIs(ReadActionInvocation(receipt.get()), ErrorCode::NotFound);
        Require(observations == 1, "A queued metrics callback ran after runtime destruction");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify policy, canonical, or terminal");
        const std::string_view test(argv[1]);
        if (test == "policy")
        {
            ReplayAndPolicy();
        }
        else if (test == "canonical")
        {
            CanonicalAndReplacement();
        }
        else
        {
            Require(test == "terminal", "Unknown replay test");
            TerminalCases();
            RuntimeLifetime();
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
