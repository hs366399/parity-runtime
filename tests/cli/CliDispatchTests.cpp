#include <Parity/Application/ManagedApplication.h>

#include "CliFixture.h"
#include "CounterActions.h"
#include "RevisionFixture.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <memory>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using namespace Parity::Testing::CliFixture;
    using Parity::Testing::Require;

    struct Fixture
    {
        explicit Fixture(ActionPolicy policy = {},
                         std::size_t capacity = CommandDispatcher::DefaultCapacity)
            : dispatcher(MakeDispatcher(capacity)), runtime(*dispatcher, std::move(policy)),
              scope(Take(BindCounter(runtime.Registry(), service))),
              caller{Take(runtime.Registry().Authority()->Issue("console", {true, true, true})),
                     "cli.counter"}
        {
        }

        Result<ActionValue> Invoke(std::initializer_list<std::string_view> tokens)
        {
            return Parity::Testing::CliFixture::Invoke(runtime, *dispatcher, caller, tokens);
        }

        Result<CommandTicket<ActionValue>> Submit(std::initializer_list<std::string_view> tokens)
        {
            return Parity::Testing::CliFixture::Submit(runtime, *dispatcher, caller, tokens);
        }

        std::unique_ptr<CommandDispatcher> dispatcher;
        ActionRuntime runtime;
        CounterService service;
        ActionScope scope;
        Cli::Caller caller;
    };

    void RequiredRevision()
    {
        Fixture fixture;
        Parity::Testing::RevisionFixture revision;
        auto& registry = fixture.runtime.Registry();
        const auto scope =
            Take(RegisterActionBindings(registry, revision, Testing::revisionBindings));
        const auto native = Take(
            registry.Find<Testing::AdvanceRevision>(Take(ActionId::Parse("revision.advance"))));
        const InvocationContext caller{"native.revision",       InvocationOrigin::Human, {}, {}, {},
                                       fixture.caller.principal};
        for (const auto* bad : {"", "00", "+1", "-1", "1x", "18446744073709551616"})
        {
            const auto result = native.Invoke(*fixture.dispatcher, caller, bad);
            Require(!result && result.GetError().Code() == ErrorCode::InvalidArguments,
                    "Native revision validator accepted malformed text");
        }
        const auto fresh = Take(native.Invoke(*fixture.dispatcher, caller, "9007199254740993"));
        Require(fresh.value == 1 && fresh.revision == "9007199254740994", "Fresh write failed");
        const auto stale =
            fixture.Invoke({"revision", "advance", "--expectedRevision", "9007199254740993"});
        Require(!stale && stale.GetError().Code() == ErrorCode::Conflict &&
                    stale.GetError().Reason() == "stale_revision" && revision.Read().value == 1,
                "Stale CLI invocation changed the native fixture");
        const auto next =
            fixture.Invoke({"revision", "advance", "--expectedRevision", "9007199254740994"});
        Require(next.HasValue() && revision.Read().value == 2, "Fresh CLI invocation failed");
    }

    void Policy()
    {
        int approvals = 0;
        bool approved = false;
        Fixture fixture{ActionPolicy{
            [&](std::string_view principal, const ActionId& action,
                const InvocationContext& context)
            {
                Require(principal == "console" && action.Text() == CounterReset &&
                            context.origin == InvocationOrigin::Human,
                        "CLI replaced the verified identity or invocation origin");
                ++approvals;
                return approved
                           ? Result<void>::Success()
                           : Result<void>::Failure(Error::Builtin(ErrorCode::PermissionDenied));
            }}};
        auto& registry = fixture.runtime.Registry();
        const auto native =
            Take(registry.Find<CounterMutation>(Take(ActionId::Parse(CounterIncrement))));
        const InvocationContext nativeCaller{
            "native.counter", InvocationOrigin::Human, {}, 0, {}, fixture.caller.principal};
        Require(Take(native.Invoke(*fixture.dispatcher, nativeCaller, 3)) == 3,
                "native fixture failed");
        const auto cli = Take(
            fixture.Invoke({"counter", "increment", "--amount", "3", "--parity-if-revision", "1"}));
        Require(std::get<CounterValue>(cli.data) == 6 && fixture.service.Value() == 6 &&
                    fixture.service.Revision() == 2,
                "CLI did not reach the same business receiver with the revision guard");
        ErrorIs(fixture.Invoke({"counter", "increment", "--amount", "1", "--parity-if-revision=1"}),
                ErrorCode::Conflict, "stale_revision");
        const InvocationContext sameRevision{
            "native.counter.invalid", InvocationOrigin::Human, {}, 2, {}, fixture.caller.principal};
        const auto invalidNative = native.Invoke(*fixture.dispatcher, sameRevision, 0);
        const auto invalidCli = fixture.Invoke({"counter", "increment", "--", "0"});
        Require(!invalidNative && !invalidCli &&
                    invalidNative.GetError().Code() == invalidCli.GetError().Code() &&
                    invalidNative.GetError().Reason() == invalidCli.GetError().Reason() &&
                    fixture.service.Value() == 6,
                "CLI and native validation differed");
        const auto read = Cli::Caller{Take(registry.Authority()->Issue("reader", {.read = true})),
                                      "denied.counter"};
        const auto denied =
            Parity::Testing::CliFixture::Invoke(fixture.runtime, *fixture.dispatcher, read,
                                                {"counter", "increment", "--amount", "secret"});
        ErrorIs(denied, ErrorCode::PermissionDenied);
        Require(!denied.GetError().Details() && approvals == 0,
                "lookup exposed metadata or ran approval");
        Fixture foreign;
        ErrorIs(Parity::Testing::CliFixture::Invoke(fixture.runtime, *fixture.dispatcher,
                                                    foreign.caller, {"counter", "query"}),
                ErrorCode::PermissionDenied);
        ErrorIs(Parity::Testing::CliFixture::Invoke(fixture.runtime, *foreign.dispatcher,
                                                    fixture.caller, {"counter", "query"}),
                ErrorCode::Conflict, "cli_wrong_dispatcher");

        std::stop_source stopped;
        stopped.request_stop();
        constexpr std::array<std::string_view, 2> resetCommand{"counter", "reset"};
        ErrorIs(Cli::Invoke(fixture.runtime, *fixture.dispatcher, resetCommand, fixture.caller,
                            stopped.get_token()),
                ErrorCode::Cancelled);
        Require(approvals == 0 && fixture.service.Value() == 6,
                "a pre-cancelled CLI invocation ran the broker or changed the counter");

        ErrorIs(fixture.Invoke({"counter", "reset"}), ErrorCode::PermissionDenied);
        Require(approvals == 1 && fixture.service.Value() == 6,
                "destructive action escaped its broker");
        approved = true;
        const auto reset = Take(fixture.Invoke({"counter", "reset"}));
        Require(approvals == 2 && std::get<CounterValue>(reset.data) == 0,
                "approved reset did not commit");

        constexpr ActionDefinition<void()> paused{"counter.paused", "Verify availability",
                                                  ActionRisk::Read};
        int checkCount = 0;
        int invoked = 0;
        (void)Take(RegisterAction(
            fixture.scope, paused,
            [&]
            {
                ++invoked;
                return Result<void>::Success();
            },
            {},
            [&](const InvocationContext&)
            {
                ++checkCount;
                return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
            }));
        auto unavailable = Take(fixture.Submit({"counter", "paused"})).TakeFuture();
        Require(checkCount == 0, "CLI ran availability before the registered command executed");
        (void)Take(fixture.dispatcher->Drain());
        ErrorIs(unavailable.get(), ErrorCode::Unavailable);
        Require(checkCount != 0 && invoked == 0, "CLI bypassed native availability");

        const auto audit = Take(registry.Audit()->Read());
        const auto& audited = audit.records.back();
        Require(audited.origin == InvocationOrigin::Human &&
                    std::string_view(audited.principalId.data()) == "console" &&
                    std::string_view(audited.actionId.data()) == "counter.paused" &&
                    audited.error == ErrorCode::Unavailable,
                "CLI work did not inherit native audit");
    }

    void Queue()
    {
        Fixture fixture{{}, 1};
        auto& authority = *fixture.runtime.Registry().Authority();
        std::string number = "5";
        std::string correlation = "cli.owned";
        const std::array<std::string_view, 4> tokens{"counter", "increment", "--amount", number};
        auto pending = Take(Cli::Submit(fixture.runtime, *fixture.dispatcher, tokens,
                                        {fixture.caller.principal, correlation}))
                           .TakeFuture();
        number[0] = '9';
        correlation[0] = 'x';
        ErrorIs(fixture.Submit({"counter", "query"}), ErrorCode::Unavailable, "queue_full");
        ErrorIs(fixture.Invoke({"counter", "query"}), ErrorCode::Conflict, "busy");
        Require(Take(fixture.dispatcher->Drain()).processed == 1 &&
                    std::get<CounterValue>(Take(pending.get()).data) == 5,
                "queued CLI did not own its parsed input");
        const auto audit = Take(fixture.runtime.Registry().Audit()->Read());
        Require(std::string_view(audit.records.back().invocationId.data()) == "cli.owned",
                "queued CLI borrowed caller storage");

        auto cancelled = Take(fixture.Submit({"counter", "increment", "--", "2"}));
        Require(cancelled.RequestCancellation(), "queue cancellation was refused");
        (void)Take(fixture.dispatcher->Drain());
        ErrorIs(cancelled.TakeFuture().get(), ErrorCode::Cancelled);
        Require(fixture.service.Value() == 5, "cancelled CLI action committed");

        auto revoked = Take(fixture.Submit({"counter", "increment", "--", "2"})).TakeFuture();
        Require(authority.SetGrants(fixture.caller.principal, {.read = true}),
                "grant update failed");
        (void)Take(fixture.dispatcher->Drain());
        ErrorIs(revoked.get(), ErrorCode::PermissionDenied);
        Require(fixture.service.Value() == 5, "queued work ignored current grants");
        Require(authority.SetGrants(fixture.caller.principal, {true, true}),
                "grant restoration failed");

        auto expired = Take(fixture.Submit({"counter", "increment", "--", "2"})).TakeFuture();
        Require(fixture.scope.Close().HasValue(), "old registrations did not retire");
        CounterService other;
        auto replacement = Take(BindCounter(fixture.runtime.Registry(), other));
        (void)Take(fixture.dispatcher->Drain());
        ErrorIs(expired.get(), ErrorCode::NotFound);
        Require(fixture.service.Value() == 5 && other.Value() == 0,
                "queued CLI redirected to a replacement registration");
    }

    class ManagedCounter final : public ManagedApplicationModule
    {
    public:
        ManagedCounter() : ManagedApplicationModule({ActionPolicy{}, std::nullopt})
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
            return context.BindActions(counter_, CounterActionDetails::bindings);
        }

        Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
        {
            Cli::Caller caller{Take(context.Actions()->Registry().Authority()->Issue(
                                   "managed_console", {.mutateReversible = true})),
                               "cli.managed"};
            const auto value = Take(
                Parity::Testing::CliFixture::Invoke(*context.Actions(), *context.Commands(), caller,
                                                    {"counter", "increment", "--", "7"}));
            Require(std::get<CounterValue>(value.data) == 7 && counter_.Value() == 7,
                    "managed session did not dispatch the CLI action");
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }

        CounterService counter_;
    };

    Result<ApplicationDefinition> Create()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Managed CLI test"}, std::make_unique<ManagedCounter>()});
    }

    void Managed()
    {
        const auto result = RunApplication(Create, ApplicationLaunchMode::Headless, {});
        Require(result.HasValue(), "headless managed CLI session failed");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Expected policy, queue, or managed");
        const std::string_view test(argv[1]);
        if (test == "policy")
        {
            Policy();
        }
        else if (test == "queue")
        {
            Queue();
        }
        else if (test == "revision")
        {
            RequiredRevision();
        }
        else
        {
            Require(test == "managed", "Unknown CLI dispatch test");
            Managed();
        }
        return EXIT_SUCCESS;
    }
    catch (const Parity::Testing::CheckFailure& error)
    {
        std::cerr << error.Location().line() << ' ' << error.what() << '\n';
        return EXIT_FAILURE;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
