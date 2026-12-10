#include "Counter.h"
#include "Test.h"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        auto* value = result.TryValue();
        Require(value != nullptr, "expected a successful Counter result");
        return std::move(*value);
    }

    template <typename T> void ExpectError(const Result<T>& result, ErrorCode code)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "unexpected Counter error");
    }

    Result<CounterValue> Complete(CommandTicket<CounterValue>& ticket)
    {
        auto future = ticket.TakeFuture();
        Require(future.wait_for(5s) == std::future_status::ready, "Counter ticket was not ready");
        return future.get();
    }

    Result<void> Wake()
    {
        return Result<void>::Success();
    }

    template <typename Signature>
    ActionRef<Signature> Find(ActionRegistry& registry, std::string_view id)
    {
        return Take(registry.Find<Signature>(Take(ActionId::Parse(id))));
    }

    struct Fixture
    {
        explicit Fixture(std::size_t capacity = 2, CommandDispatcher::WakeHook wake = Wake)
            : scope(Take(BindCounter(registry, service))),
              dispatcher(Take(CommandDispatcher::Create(std::move(wake), capacity)))
        {
        }

        CounterService service;
        ActionRegistry registry;
        ActionScope scope;
        std::unique_ptr<CommandDispatcher> dispatcher;
    };

    void SharedCallers()
    {
        const auto owner = std::this_thread::get_id();
        int wakes = 0;
        Fixture fixture(2,
                        [&]
                        {
                            Require(std::this_thread::get_id() != owner,
                                    "worker submission did not wake from its thread");
                            ++wakes;
                            return Wake();
                        });
        auto& dispatcher = *fixture.dispatcher;
        const auto ownerAction = Find<CounterMutation>(fixture.registry, CounterIncrement);
        const auto workerAction = Find<CounterMutation>(fixture.registry, CounterIncrement);
        const auto query = Find<CounterNoArgumentAction>(fixture.registry, CounterQuery);
        const InvocationContext direct{"counter.direct", InvocationOrigin::Human, {}, {}, "owner"};
        Require(fixture.service.Value() == 0, "Counter did not start at zero");
        Require(Take(ownerAction.Invoke(dispatcher, direct, 4)) == 4 &&
                    fixture.service.Value() == 4,
                "owner increment did not update the service");
        std::promise<bool> admission;
        auto admitted = admission.get_future();
        auto caller = std::async(
            std::launch::async,
            [&, workerAction]
            {
                Require(std::this_thread::get_id() != owner, "queued caller was not independent");
                InvocationContext queued{
                    "counter.queued", InvocationOrigin::Programmatic, {}, {}, "worker"};
                auto ticket = workerAction.Submit(dispatcher, std::move(queued), 3);
                admission.set_value(ticket.HasValue());
                if (const auto* error = ticket.TryError())
                {
                    return Result<CounterValue>::Failure(*error);
                }
                return Complete(*ticket.TryValue());
            });
        Require(admitted.wait_for(5s) == std::future_status::ready && admitted.get(),
                "worker did not submit its increment");
        Require(wakes == 1 && fixture.service.Value() == 4,
                "waiting admission changed Counter state or skipped wake");
        const auto drained = Take(dispatcher.Drain());
        Require(drained.processed == 1 && !drained.workRemaining, "unexpected drain report");
        Require(Take(caller.get()) == 7 && fixture.service.Value() == 7,
                "queued increment did not observe and update the same Counter");
        Require(Take(ownerAction.Invoke(dispatcher, direct, 2)) == 9 &&
                    Take(query.Invoke(dispatcher, direct)) == 9 && fixture.service.Value() == 9,
                "owner did not observe the worker's committed value");
    }

    void Contract()
    {
        Fixture fixture;
        auto& dispatcher = *fixture.dispatcher;
        const auto increment = Find<CounterMutation>(fixture.registry, CounterIncrement);
        const auto decrement = Find<CounterMutation>(fixture.registry, CounterDecrement);
        const auto reset = Find<CounterNoArgumentAction>(fixture.registry, CounterReset);
        const auto query = Find<CounterNoArgumentAction>(fixture.registry, CounterQuery);
        constexpr auto Max = (std::numeric_limits<CounterValue>::max)();
        constexpr auto Min = (std::numeric_limits<CounterValue>::min)();
        for (const CounterValue invalid : {CounterValue{0}, CounterValue{-1}, Min})
        {
            ExpectError(increment.Invoke(dispatcher, {}, invalid), ErrorCode::InvalidArguments);
            ExpectError(decrement.Invoke(dispatcher, {}, invalid), ErrorCode::InvalidArguments);
        }
        auto invalid = Take(increment.Submit(dispatcher, {}, -5));
        Require(Take(dispatcher.Drain()).processed == 1, "invalid action was not drained");
        ExpectError(Complete(invalid), ErrorCode::InvalidArguments);
        Require(fixture.service.Value() == 0, "an invalid amount mutated the service");

        Require(Take(increment.Invoke(dispatcher, {}, Max)) == Max, "maximum value was rejected");
        auto overflow = Take(increment.Submit(dispatcher, {}, 1));
        Require(Take(dispatcher.Drain()).processed == 1, "overflow action was not drained");
        ExpectError(Complete(overflow), ErrorCode::Conflict);
        Require(fixture.service.Value() == Max && Take(query.Invoke(dispatcher, {})) == Max,
                "overflow changed the Counter");
        Require(Take(reset.Invoke(dispatcher, {})) == 0 && fixture.service.Value() == 0,
                "reset failed");
        Require(Take(decrement.Invoke(dispatcher, {}, Max)) == -Max &&
                    Take(decrement.Invoke(dispatcher, {}, 1)) == Min,
                "minimum value was rejected");
        ExpectError(decrement.Invoke(dispatcher, {}, 1), ErrorCode::Conflict);
        Require(fixture.service.Value() == Min, "underflow changed the Counter");
        auto queuedReset = Take(reset.Submit(dispatcher, {}));
        auto queuedQuery = Take(query.Submit(dispatcher, {}));
        Require(Take(dispatcher.Drain()).processed == 2, "reset and query were not drained");
        Require(Take(Complete(queuedReset)) == 0 && Take(Complete(queuedQuery)) == 0 &&
                    fixture.service.Value() == 0,
                "queued query did not observe the reset");

        CounterService otherService;
        ActionRegistry otherRegistry;
        auto taken = Take(otherRegistry.CreateScope());
        const auto reserved = Take(ActionId::Parse(CounterDecrement));
        Require(taken
                    .Register<CounterMutation>(
                        reserved,
                        [](const InvocationContext&, std::stop_token, CounterValue)
                        {
                            return Result<CounterValue>::Success(9);
                        })
                    .HasValue(),
                "could not register collision fixture");
        ExpectError(BindCounter(otherRegistry, otherService), ErrorCode::Conflict);
        ExpectError(otherRegistry.Find<CounterMutation>(Take(ActionId::Parse(CounterIncrement))),
                    ErrorCode::NotFound);
        auto existing = Take(otherRegistry.Find<CounterMutation>(reserved));
        Require(Take(existing.Invoke(dispatcher, {}, 1)) == 9,
                "partial binding rollback removed a previously registered action");
    }

    void QueueAndReentry()
    {
        Fixture fixture;
        auto& dispatcher = *fixture.dispatcher;
        const auto increment = Find<CounterMutation>(fixture.registry, CounterIncrement);
        auto cancelled = Take(increment.Submit(dispatcher, {}, 99));
        auto first = Take(increment.Submit(dispatcher, {}, 2));
        ExpectError(increment.Submit(dispatcher, {}, 100), ErrorCode::Unavailable);
        Require(cancelled.RequestCancellation(), "could not cancel queued increment");
        const auto partial = Take(dispatcher.Drain(1));
        Require(partial.processed == 1 && partial.workRemaining && fixture.service.Value() == 0,
                "cancelled or rejected work changed Counter state");
        ExpectError(Complete(cancelled), ErrorCode::Cancelled);
        auto second = Take(increment.Submit(dispatcher, {}, 3));
        Require(Take(dispatcher.Drain()).processed == 2, "queued mutations were not drained");
        Require(Take(Complete(first)) == 2 && Take(Complete(second)) == 5 &&
                    fixture.service.Value() == 5,
                "accepted mutations ran out of FIFO order");

        std::optional<CommandTicket<CounterValue>> deferred;
        auto control = Take(fixture.registry.CreateScope());
        const auto reentrant = Take(control.Register<CounterNoArgumentAction>(
            Take(ActionId::Parse("fixture.reentrant")),
            [&](const InvocationContext& context, std::stop_token)
            {
                ExpectError(increment.Invoke(dispatcher, context, 500), ErrorCode::Conflict);
                deferred.emplace(Take(increment.Submit(dispatcher, context, 4)));
                return Result<CounterValue>::Success(fixture.service.Value());
            }));
        Require(Take(reentrant.Invoke(dispatcher, {})) == 5 && deferred.has_value(),
                "reentrant control command failed");
        Require(fixture.service.Value() == 5 && Take(dispatcher.Drain()).processed == 1,
                "deferred increment ran before the reentrant caller returned");
        Require(Take(Complete(*deferred)) == 9 && fixture.service.Value() == 9,
                "deferred increment did not run");
    }

    void Teardown()
    {
        Fixture fixture;
        auto& dispatcher = *fixture.dispatcher;
        const auto increment = Find<CounterMutation>(fixture.registry, CounterIncrement);
        Require(Take(increment.Invoke(dispatcher, {}, 8)) == 8, "initial mutation failed");
        auto revoked = Take(increment.Submit(dispatcher, {}, 30));
        Require(fixture.scope.Close().HasValue(), "could not close Counter scope");
        Require(Take(dispatcher.Drain()).processed == 1, "revoked command was not drained");
        ExpectError(Complete(revoked), ErrorCode::NotFound);
        Require(fixture.service.Value() == 8, "revoked command changed the service");

        auto rebound = Take(BindCounter(fixture.registry, fixture.service));
        auto control = Take(fixture.registry.CreateScope());
        const auto newIncrement = Find<CounterMutation>(fixture.registry, CounterIncrement);
        const auto shutdown = Take(control.Register<CounterNoArgumentAction>(
            Take(ActionId::Parse("fixture.shutdown")),
            [&](const InvocationContext&, std::stop_token)
            {
                Require(dispatcher.Shutdown().HasValue(),
                        "active command could not close admission");
                return Result<CounterValue>::Success(fixture.service.Value());
            }));
        auto running = Take(shutdown.Submit(dispatcher, {}));
        auto pending = Take(newIncrement.Submit(dispatcher, {}, 40));
        const auto report = Take(dispatcher.Drain());
        Require(report.processed == 1 && !report.workRemaining,
                "drain proceeded past the shutdown command");
        Require(Take(Complete(running)) == 8, "shutdown overrode the active command's result");
        ExpectError(Complete(pending), ErrorCode::Cancelled);
        ExpectError(newIncrement.Submit(dispatcher, {}, 1), ErrorCode::Unavailable);
        Require(rebound.Close().HasValue() && fixture.service.Value() == 8,
                "shutdown executed a pending Counter mutation");
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    const std::array<std::pair<std::string_view, void (*)()>, 4> cases{{{"callers", SharedCallers},
                                                                        {"contract", Contract},
                                                                        {"queue", QueueAndReentry},
                                                                        {"teardown", Teardown}}};
    try
    {
        for (const auto& [name, test] : cases)
        {
            if (name == argv[1])
            {
                test();
                return EXIT_SUCCESS;
            }
        }
    }
    catch (const Testing::CheckFailure& failure)
    {
        const auto location = failure.Location();
        std::cerr << location.file_name() << ':' << location.line() << ": " << failure.what()
                  << '\n';
    }
    catch (const std::exception& failure)
    {
        std::cerr << failure.what() << '\n';
    }
    return EXIT_FAILURE;
}
