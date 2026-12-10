#include <Parity/Actions/ActionDeclaration.h>
#include <Parity/Core/Log.h>

#include "Counter.h"
#include "Test.h"
#include <array>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> outcome)
    {
        if (const auto* error = outcome.TryError())
        {
            throw std::runtime_error(std::string(error->Reason().value_or("")) + " " +
                                     std::string(error->Message()));
        }
        return std::move(outcome).TakeValue();
    }

    template <typename T>
    void ErrorIs(const Result<T>& result, ErrorCode code, std::string_view reason = {})
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code && (reason.empty() || error->Reason() == reason),
                "Unexpected action outcome");
    }

    Result<void> Wake()
    {
        return Result<void>::Success();
    }

    ActionId Id(std::string_view name)
    {
        return Take(ActionId::Parse(name));
    }

    void Policy()
    {
        ActionRegistry foreign(ActionPolicy{});
        int approvals = 0;
        InvocationContext* callerContext = nullptr;
        ActionRegistry registry(
            ActionPolicy{[&](std::string_view principal, const ActionId& action,
                             const InvocationContext& context)
                         {
                             Require(principal == "local" && action.Text() == CounterReset &&
                                         context.invocationId == "request.reset",
                                     "Approval broker received the wrong identity or invocation");
                             ++approvals;
                             if (callerContext)
                             {
                                 callerContext->invocationId = "different.request";
                                 callerContext->principal = {};
                             }
                             return Result<void>::Success();
                         }});
        auto dispatcher = Take(CommandDispatcher::Create(Wake));
        CounterService service;
        auto scope = Take(BindCounter(registry, service));
        auto typed = Take(registry.Find<CounterMutation>(Id(CounterIncrement)));
        auto named = Take(registry.FindNamed(Id(CounterIncrement)));
        auto reset = Take(registry.FindNamed(Id(CounterReset)));
        auto local = Take(registry.Authority()->Issue("local", {true, true, true, false}));
        InvocationContext context;
        context.principalId = "local";
        context.origin = InvocationOrigin::Agent;
        context.principal = Take(foreign.Authority()->Issue("local", {true, true, true, true}));
        ErrorIs(named.Invoke(*dispatcher, context, {}), ErrorCode::PermissionDenied,
                "action_denied");
        context.principal = {};
        ErrorIs(typed.Invoke(*dispatcher, context, 1), ErrorCode::PermissionDenied,
                "action_denied");

        context.principal = local;
        context.expectedRevision = service.Revision();
        ErrorIs(named.Invoke(*dispatcher, context, {}), ErrorCode::InvalidArguments,
                "missing_field");
        ErrorIs(named.Invoke(*dispatcher, context, {{"secret-key", ActionValue{std::int64_t{1}}}}),
                ErrorCode::InvalidArguments, "unknown_field");
        ErrorIs(named.Invoke(*dispatcher, context, {{"amount", ActionValue{std::int64_t{-1}}}}),
                ErrorCode::InvalidArguments, "argument_out_of_range");
        Require(Take(typed.Invoke(*dispatcher, context, 2)) == 2, "Typed mutation failed");
        ErrorIs(named.Invoke(*dispatcher, context, {{"amount", ActionValue{std::int64_t{3}}}}),
                ErrorCode::Conflict, "stale_revision");

        context.expectedRevision = service.Revision();
        auto result =
            Take(named.Invoke(*dispatcher, context, {{"amount", ActionValue{std::int64_t{3}}}}));
        Require(Take(DecodeActionValue<std::int64_t>(result)) == 5 && service.Revision() == 2,
                "Named mutation missed the existing domain operation");
        context.expectedRevision.reset();
        ErrorIs(reset.Invoke(*dispatcher, context, {}), ErrorCode::PermissionDenied,
                "approval_required");
        context.invocationId = "request.reset";
        callerContext = &context;
        Require(Take(DecodeActionValue<std::int64_t>(
                    Take(reset.Invoke(*dispatcher, context, {})))) == 0 &&
                    approvals == 1 && service.Value() == 0,
                "Approval did not bind to one reset");
        callerContext = nullptr;
        context.principal = local;

        auto pending =
            Take(named.Submit(*dispatcher, context, {{"amount", ActionValue{std::int64_t{3}}}}));
        Require(registry.Authority()->Revoke(local), "Could not revoke the queued principal");
        context.principal = Take(registry.Authority()->Issue("local", {true, true, false, false}));
        Require(Take(dispatcher->Drain()).processed == 1, "Expected one pending command");
        ErrorIs(pending.TakeFuture().get(), ErrorCode::PermissionDenied, "action_denied");
        Require(service.Value() == 0 && service.Revision() == 3, "Revoked work mutated state");

        constexpr std::array params{ActionParameter{"payload"}};
        const auto checkList = Take(RegisterAction(
            scope, {"example.list", "Validate nested input", ActionRisk::Read, params},
            [](std::vector<std::optional<bool>>)
            {
                return Result<void>::Success();
            }));
        const auto nested = Take(registry.FindNamed(Id("example.list")));
        auto invalid = nested.Invoke(
            *dispatcher, context,
            {{"payload",
              ActionValue{ActionValue::List{ActionValue{std::string("sensitive-value")}}}}});
        ErrorIs(invalid, ErrorCode::InvalidArguments, "incompatible_value_type");
        const auto details = invalid.TryError()->Details().value_or("");
        Require(details.find("payload[0]") != std::string_view::npos &&
                    details.find("expected=bool") != std::string_view::npos &&
                    details.find("actual=utf8_string") != std::string_view::npos &&
                    details.find("sensitive-value") == std::string_view::npos,
                "Nested error did not report a safe typed path");
        context.expectedRevision = 1;
        ErrorIs(checkList.Invoke(*dispatcher, context, {}), ErrorCode::Conflict,
                "revision_unavailable");

        context.expectedRevision.reset();
        int effects = 0;
        (void)Take(RegisterAction(
            scope, {"example.result", "Return an invalid result", ActionRisk::MutateReversible},
            [&]
            {
                ++effects;
                return Result<std::string>::Success(std::string("\xFF"));
            }));
        const auto namedResult = Take(registry.FindNamed(Id("example.result")));
        ErrorIs(namedResult.Invoke(*dispatcher, context, {}), ErrorCode::InternalError,
                "invalid_action_result");
        Require(effects == 1, "Result encoding retried or erased the handler effect");
        const auto typedText = Take(
            RegisterAction(scope, {"example.text", "Read bounded text", ActionRisk::Read, params},
                           [](std::vector<std::string>)
                           {
                               return Result<void>::Success();
                           }));
        ErrorIs(typedText.Invoke(*dispatcher, context, {std::string("\xFF")}),
                ErrorCode::InvalidArguments, "codec_text");

        bool checkedRevision = false;
        auto revocable = Take(RegisterAction(
            scope, {"example.revoke", "Recheck the current grant", ActionRisk::Read}, Wake, {},
            [&](const InvocationContext&)
            {
                Require(registry.Authority()->SetGrants(context.principal, {}),
                        "Could not revoke the grant between dispatch phases");
                return Result<void>::Success();
            },
            [&]
            {
                checkedRevision = true;
                return Result<std::uint64_t>::Success(1);
            }));
        context.expectedRevision = 1;
        ErrorIs(revocable.Invoke(*dispatcher, context), ErrorCode::PermissionDenied,
                "action_denied");
        Require(!checkedRevision, "Continued service checks after privilege withdrawal");
    }

    void Jobs()
    {
        ActionRegistry registry(ActionPolicy{});
        auto queue = Take(CommandDispatcher::Create(Wake));
        auto scope = Take(registry.CreateScope());
        auto principal =
            Take(registry.Authority()->Issue("verified-user", {true, false, false, false}));
        const auto owner = std::this_thread::get_id();
        ActionProgress leaked;
        int calls = 0;
        auto action = Take(RegisterContextAction<void()>(
            scope, {"jobs.run", "Run a bounded job", ActionRisk::Read},
            [&](const InvocationContext& context, std::stop_token)
            {
                ++calls;
                leaked = context.progress;
                if (context.progress.Observed())
                {
                    Require(context.progress.Report(0, 2) && !context.progress.Report(0, 2),
                            "Initial progress or duplicate check failed");
                    Require(!context.progress.Report(1, 3) && context.progress.Report(2, 2),
                            "Progress totals changed or final progress was lost");
                }
                return Result<void>::Success();
            }));
        InvocationContext request{"job.done", InvocationOrigin::Human, {}, {}};
        request.principal = principal;
        request.principalId = "spoofed";
        std::vector<std::uint64_t> progress;
        bool progressOnOwner = true;
        request.progress = ActionProgress(
            [&](const ActionProgressUpdate& update)
            {
                progressOnOwner &=
                    std::this_thread::get_id() == owner && update.invocationId == "job.done";
                progress.push_back(update.completed);
                if (update.completed == 0)
                {
                    throw std::runtime_error("progress throws");
                }
            });
        int completions = 0;
        bool completionAfterAudit = false;
        auto finished = Take(action.SubmitWithCompletion(
            *queue, request,
            [&](CommandOutcome<void>& outcome)
            {
                ++completions;
                const auto snapshot = registry.Audit()->Read();
                completionAfterAudit = outcome.View().HasValue() && snapshot.HasValue() &&
                                       snapshot.Value().records.size() == 1;
                throw std::runtime_error("completion throws");
            }));
        (void)finished;
        request.progress = {};
        request.invocationId = "job.cancel";
        auto cancelled = Take(action.Submit(*queue, request));
        Require(cancelled.RequestCancellation(), "Could not cancel queued job");
        request.invocationId = "job.expired";
        request.deadline = std::chrono::steady_clock::now() - 1s;
        auto expired = Take(action.Submit(*queue, request));
        Require(Take(queue->Drain()).processed == 3, "Unexpected job count");
        ErrorIs(cancelled.TakeFuture().get(), ErrorCode::Cancelled);
        ErrorIs(expired.TakeFuture().get(), ErrorCode::Timeout);
        Require(calls == 1 && completions == 1 && progress == std::vector<std::uint64_t>{0, 2} &&
                    progressOnOwner && completionAfterAudit && !leaked.Report(3, 3),
                "Progress or completion leaked, repeated, or changed the result");

        request.deadline.reset();
        request.invocationId = "job.shutdown";
        auto pending = Take(action.Submit(*queue, request));
        Require(queue->Shutdown().HasValue(), "Shutdown failed");
        ErrorIs(pending.TakeFuture().get(), ErrorCode::Cancelled);
        const auto audit = Take(registry.Audit()->Read());
        Require(audit.records.size() == 4 && audit.overwritten == 0 &&
                    std::string_view(audit.records[0].principalId.data()) == "verified-user" &&
                    std::string_view(audit.records[3].invocationId.data()) == "job.shutdown" &&
                    audit.records[0].error == std::nullopt &&
                    audit.records[1].error == ErrorCode::Cancelled &&
                    audit.records[2].error == ErrorCode::Timeout &&
                    audit.records[3].error == ErrorCode::Cancelled,
                "Audit lost identity, ordering, or a terminal outcome");

        auto fresh = Take(CommandDispatcher::Create(Wake));
        request.invocationId = "C:/private/file.wav";
        Require(action.Invoke(*fresh, request).HasValue(),
                "Path-shaped identity changed execution");
        Require(Take(registry.Audit()->Read()).records.back().invocationId.front() == '\0',
                "Audit recorded a path-shaped correlation ID");
        int warnings = 0;
        const auto binding = Logger::BindCallback(
            [&](auto level, auto)
            {
                warnings += level == LogSeverity::Warning ? 1 : 0;
            });
        request.invocationId = "job.fill";
        for (std::size_t i = 0; i < ActionAudit::Capacity; ++i)
        {
            Require(action.Invoke(*fresh, request).HasValue(), "Direct job failed");
        }
        const auto filled = Take(registry.Audit()->Read());
        Require(filled.records.size() == ActionAudit::Capacity && filled.overwritten == 5 &&
                    warnings == 1 &&
                    std::string_view(filled.records.front().invocationId.data()) == "job.fill",
                "Audit rollover was unbounded or silent");
    }

    void HeadlessAcceptance()
    {
        ActionRegistry registry(ActionPolicy{});
        auto queue = Take(CommandDispatcher::Create(Wake));
        auto scope = Take(registry.CreateScope());
        auto other = Take(registry.CreateScope());
        auto principal = Take(registry.Authority()->Issue("worker", {true, false, false, false}));
        int count = 0;
        const ActionDeclaration definition{"jobs.verify", "One headless operation",
                                           ActionRisk::Read};
        const auto action =
            Take(RegisterAction(scope, definition,
                                [&]() -> Result<void>
                                {
                                    ++count;
                                    throw std::runtime_error("private domain detail");
                                }));
        ErrorIs(RegisterAction(other, definition, Wake), ErrorCode::Conflict);
        InvocationContext context{"same.id", InvocationOrigin::Agent, {}, {}};
        context.principal = principal;
        auto producer = std::async(std::launch::async,
                                   [&]
                                   {
                                       return action.Submit(*queue, context);
                                   });
        auto accepted = Take(producer.get());
        Require(Take(queue->Drain()).processed == 1, "Accepted job was not executed");
        ErrorIs(accepted.TakeFuture().get(), ErrorCode::InternalError);
        Require(Take(queue->Drain()).processed == 0 && count == 1, "A failed job was retried");

        auto stale = Take(action.Submit(*queue, context));
        Require(scope.Close().HasValue(), "Could not retire service");
        const auto replacement = Take(RegisterAction(other, definition, Wake));
        (void)replacement;
        Require(Take(queue->Drain()).processed == 1, "Retired job vanished");
        ErrorIs(stale.TakeFuture().get(), ErrorCode::NotFound);
        Require(count == 1, "Retired job reached the old handler");
        const auto audit = Take(registry.Audit()->Read());
        Require(audit.records.size() == 2 && audit.records[0].error == ErrorCode::InternalError &&
                    audit.records[1].error == ErrorCode::NotFound,
                "Async error or service retirement did not produce a terminal audit");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify policy, jobs, or headless");
        const std::string_view test(argv[1]);
        if (test == "policy")
        {
            Policy();
        }
        else if (test == "jobs")
        {
            Jobs();
        }
        else
        {
            Require(test == "headless", "Unknown Action Runtime test");
            HeadlessAcceptance();
        }
        return EXIT_SUCCESS;
    }
    catch (const Parity::Testing::CheckFailure& failure)
    {
        std::cerr << failure.Location().line() << ' ' << failure.what() << '\n';
    }
    catch (const std::exception& failure)
    {
        std::cerr << failure.what() << '\n';
    }
    return EXIT_FAILURE;
}
