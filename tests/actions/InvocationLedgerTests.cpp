#include <Parity/Actions/InvocationLedger.h>

#include "Counter.h"
#include "Test.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <latch>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    using Clock = InvocationLedger::Clock;
    const Clock::time_point Epoch{};
    std::atomic<Clock::rep> ticks;

    Clock::time_point Now() noexcept
    {
        return Clock::time_point(Clock::duration(ticks.load(std::memory_order_relaxed)));
    }

    void SetTime(Clock::time_point now) noexcept
    {
        ticks.store(now.time_since_epoch().count(), std::memory_order_relaxed);
    }

    struct ClockPause
    {
        std::latch sampled{1};
        std::latch resume{1};
    };

    thread_local ClockPause* pauseClock = nullptr;

    Clock::time_point PausableNow() noexcept
    {
        const auto sampled = Now();
        if (pauseClock)
        {
            pauseClock->sampled.count_down();
            pauseClock->resume.wait();
        }
        return sampled;
    }

    template <typename T> T Take(Result<T> result)
    {
        Require(result.HasValue(), "expected a successful ledger result");
        return std::move(*result.TryValue());
    }

    template <typename T>
    void ExpectError(const Result<T>& result, ErrorCode code, std::string_view reason)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code && error->Reason() == reason,
                "unexpected ledger error");
    }

    InvocationClaim Claim(Result<InvocationAdmission> admission)
    {
        auto value = Take(std::move(admission));
        Require(std::holds_alternative<InvocationClaim>(value), "expected a new ledger claim");
        return std::get<InvocationClaim>(std::move(value));
    }

    InvocationReplay Replay(Result<InvocationAdmission> admission)
    {
        auto value = Take(std::move(admission));
        const auto* replay = std::get_if<InvocationReplay>(&value);
        Require(replay && *replay, "expected a replayed outcome");
        return *replay;
    }

    void IdentityAndExpiry()
    {
        SetTime(Epoch);
        InvocationLedger ledger(Now);
        const auto action = Take(ActionId::Parse(CounterIncrement));
        const auto different = Take(ActionId::Parse(CounterDecrement));
        auto active = Claim(ledger.Admit("alice", "req", action, "7"));

        ExpectError(ledger.Admit("alice", "req", action, "7"), ErrorCode::Unavailable,
                    "invocation_in_progress");
        ExpectError(ledger.Admit("alice", "req", different, "7"), ErrorCode::Conflict,
                    "invocation_mismatch");
        ExpectError(ledger.Admit("alice", "req", action, "8"), ErrorCode::Conflict,
                    "invocation_mismatch");
        auto separate = Claim(ledger.Admit("bob", "req", different, "8"));
        Require(separate.Complete(InvocationOutcome::Success("bob"))->HasValue(),
                "different principal could not complete");
        SetTime(Epoch + 100s);
        ExpectError(ledger.Admit("alice", "req", action, "7"), ErrorCode::Unavailable,
                    "invocation_in_progress");
        auto moved = std::move(active);
        Require(!active.Complete(InvocationOutcome::Success("wrong owner")),
                "moved-from claim completed a slot");
        const auto retained = moved.Complete(InvocationOutcome::Success("alice"));
        Require(retained && *retained->TryValue() == "alice", "completion failed");
        Require(!moved.Complete(InvocationOutcome::Success("duplicate")), "claim completed twice");
        SetTime(Epoch + 159s + 999ms);
        const auto replay = Replay(ledger.Admit("alice", "req", action, "7"));
        Require(replay == retained && *replay->TryValue() == "alice", "retained outcome changed");
        ExpectError(ledger.Admit("alice", "req", action, "8"), ErrorCode::Conflict,
                    "invocation_mismatch");
        SetTime(Epoch + 160s);
        auto reused = Claim(ledger.Admit("alice", "req", different, "8"));
        Require(*replay->TryValue() == "alice", "an owned replay changed after slot reuse");

        SetTime(Clock::time_point::max() - 1s);
        auto nearLimit = Claim(ledger.Admit("alice", "near-limit", action, {}));
        const auto nearLimitResult = nearLimit.Complete(InvocationOutcome::Success("last"));
        SetTime(Clock::time_point::max());
        Require(Replay(ledger.Admit("alice", "near-limit", action, {})) == nearLimitResult,
                "an unrepresentable expiration discarded a retained outcome");
    }

    void BoundsAndFallbacks()
    {
        SetTime(Epoch);
        InvocationLedger ledger(Now);
        const auto action = Take(ActionId::Parse(CounterIncrement));
        std::string principal("mutable");
        std::string invocation("key");
        std::string bytes("a\0b", 3);
        auto owned = Claim(ledger.Admit(principal, invocation, action, bytes));
        principal.clear();
        invocation.clear();
        bytes.clear();
        auto supplied = InvocationOutcome::Success("original");
        const auto ownedOutcome = owned.Complete(supplied);
        *supplied.TryValue() = "changed";
        Require(Replay(ledger.Admit("mutable", "key", action, std::string_view("a\0b", 3))) ==
                        ownedOutcome &&
                    *ownedOutcome->TryValue() == "original",
                "ledger retained a borrow from the caller");
        const std::string identity(InvocationLedger::IdentifierBytes, 'a');
        const std::string arguments(InvocationLedger::ArgumentBytes, 'a');
        ExpectError(ledger.Admit({}, "req", action, {}), ErrorCode::InvalidArguments,
                    "invalid_invocation_key");
        ExpectError(ledger.Admit("alice", {}, action, {}), ErrorCode::InvalidArguments,
                    "invalid_invocation_key");
        ExpectError(ledger.Admit(identity + 'a', "req", action, {}), ErrorCode::InvalidArguments,
                    "invalid_invocation_key");
        ExpectError(ledger.Admit("alice", identity + 'a', action, {}), ErrorCode::InvalidArguments,
                    "invalid_invocation_key");
        ExpectError(ledger.Admit("alice", "req", action, arguments + 'a'),
                    ErrorCode::InvalidArguments, "payload_too_large");

        auto exact = Claim(ledger.Admit(identity, identity, action, arguments));
        const std::string maxOutcome(InvocationLedger::OutcomeBytes, 'a');
        const auto saved = exact.Complete(InvocationOutcome::Success(maxOutcome));
        Require(saved && saved->TryValue() && *saved->TryValue() == maxOutcome &&
                    Replay(ledger.Admit(identity, identity, action, arguments)) == saved,
                "exact byte limits were not accepted");

        {
            auto abandoned = Claim(ledger.Admit("alice", "abandoned", action, {}));
        }
        ExpectError(*Replay(ledger.Admit("alice", "abandoned", action, {})), ErrorCode::Unavailable,
                    "outcome_unavailable");
        auto large = Claim(ledger.Admit("alice", "large", action, {}));
        ExpectError(*large.Complete(InvocationOutcome::Success(maxOutcome + 'a')),
                    ErrorCode::Unavailable, "outcome_unavailable");
        ExpectError(*Replay(ledger.Admit("alice", "large", action, {})), ErrorCode::Unavailable,
                    "outcome_unavailable");
        auto largeError = Claim(ledger.Admit("alice", "large-error", action, {}));
        ExpectError(*largeError.Complete(InvocationOutcome::Failure(
                        {ErrorCode::InternalError, maxOutcome, "details", "fixture"})),
                    ErrorCode::Unavailable, "outcome_unavailable");
        SetTime(Epoch + InvocationLedger::Retention);
        auto afterAbandonment = Claim(ledger.Admit("alice", "abandoned", action, {}));
        Require(afterAbandonment.Complete(InvocationOutcome::Success("new"))->HasValue(),
                "abandoned entry did not expire");
    }

    void CapacityAndClose()
    {
        SetTime(Epoch);
        auto ledger = std::make_unique<InvocationLedger>(Now);
        const auto action = Take(ActionId::Parse(CounterIncrement));
        std::vector<InvocationClaim> outstanding;
        outstanding.reserve(InvocationLedger::Capacity);
        for (std::size_t i = 0; i < InvocationLedger::Capacity; ++i)
        {
            outstanding.push_back(Claim(ledger->Admit("alice", std::to_string(i), action, {})));
        }
        ExpectError(ledger->Admit("alice", "over", action, {}), ErrorCode::Unavailable,
                    "dedup_capacity");
        const auto failure = outstanding.front().Complete(
            InvocationOutcome::Failure({ErrorCode::Cancelled, "Cancelled", {}, "test_cancel"}));
        ExpectError(*failure, ErrorCode::Cancelled, "test_cancel");
        Require(Replay(ledger->Admit("alice", "0", action, {})) == failure,
                "a terminal failure was lost at capacity");
        ExpectError(ledger->Admit("alice", "over", action, {}), ErrorCode::Unavailable,
                    "dedup_capacity");
        SetTime(Epoch + InvocationLedger::Retention);
        auto replacement = Claim(ledger->Admit("alice", "replacement", action, {}));
        ExpectError(ledger->Admit("alice", "over", action, {}), ErrorCode::Unavailable,
                    "dedup_capacity");
        const auto completed = replacement.Complete(InvocationOutcome::Success("done"));
        ledger->Close();
        ExpectError(ledger->Admit("alice", "replacement", action, {}), ErrorCode::Unavailable,
                    "ledger_closed");
        ExpectError(ledger->Admit("alice", "new", action, {}), ErrorCode::Unavailable,
                    "ledger_closed");
        ledger.reset();
        Require(*completed->TryValue() == "done",
                "replay lost completed outcome after ledger destruction");
        const auto late = outstanding.back().Complete(InvocationOutcome::Failure(
            {ErrorCode::Timeout, "Command expired", {}, "test_timeout"}));
        ExpectError(*late, ErrorCode::Timeout, "test_timeout");
    }

    void ConcurrentAdmission()
    {
        SetTime(Epoch);
        InvocationLedger ledger(Now);
        const auto action = Take(ActionId::Parse(CounterIncrement));
        std::latch release(1);
        std::array<std::future<Result<InvocationAdmission>>, 4> callers;
        for (auto& caller : callers)
        {
            caller = std::async(std::launch::async,
                                [&]
                                {
                                    release.wait();
                                    return ledger.Admit("alice", "same", action, "4");
                                });
        }
        release.count_down();
        std::optional<InvocationClaim> winner;
        for (auto& caller : callers)
        {
            auto result = caller.get();
            if (auto* admission = result.TryValue())
            {
                auto* claim = std::get_if<InvocationClaim>(admission);
                Require(claim && !winner, "concurrent duplicate acquired a second claim");
                winner.emplace(std::move(*claim));
            }
            else
            {
                ExpectError(result, ErrorCode::Unavailable, "invocation_in_progress");
            }
        }
        Require(winner.has_value(), "no claimant admitted");
        const auto saved = winner->Complete(InvocationOutcome::Success("4"));
        Require(Replay(ledger.Admit("alice", "same", action, "4")) == saved,
                "concurrent request result was not retained");
    }

    void DelayedClockSample()
    {
        SetTime(Epoch);
        InvocationLedger ledger(PausableNow);
        const auto action = Take(ActionId::Parse(CounterIncrement));
        auto active = Claim(ledger.Admit("alice", "slow", action, "4"));
        ClockPause pause;
        auto completed = std::async(std::launch::async,
                                    [claim = std::move(active), &pause]() mutable
                                    {
                                        pauseClock = &pause;
                                        return claim.Complete(InvocationOutcome::Success("4"));
                                    });
        pause.sampled.wait();
        SetTime(Epoch + 100s);
        auto beforeFinalization = ledger.Admit("alice", "slow", action, "4");
        pause.resume.count_down();
        const auto retained = completed.get();
        Require(Replay(std::move(beforeFinalization)) == retained,
                "published outcome was not replayable during a delayed sample");
        SetTime(Epoch + 159s);
        Require(Replay(ledger.Admit("alice", "slow", action, "4")) == retained,
                "an older sample expired a newly published outcome");
    }

    void CounterDispatch()
    {
        SetTime(Epoch);
        InvocationLedger ledger(Now);
        CounterService counter;
        ActionRegistry registry;
        auto scope = Take(BindCounter(registry, counter));
        const auto action = Take(ActionId::Parse(CounterIncrement));
        const auto increment = Take(registry.Find<CounterMutation>(action));
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            },
            1));
        auto once = Claim(ledger.Admit("alice", "once", action, "4"));
        auto ticket = Take(increment.Submit(*dispatcher, {}, 4));
        ExpectError(ledger.Admit("alice", "once", action, "4"), ErrorCode::Unavailable,
                    "invocation_in_progress");

        auto rejected = Claim(ledger.Admit("alice", "rejected", action, "50"));
        const auto full = increment.Submit(*dispatcher, {}, 50);
        ExpectError(full, ErrorCode::Unavailable, "queue_full");
        ExpectError(*rejected.Complete(InvocationOutcome::Failure(*full.TryError())),
                    ErrorCode::Unavailable, "queue_full");
        Require(Take(dispatcher->Drain()).processed == 1, "Counter should execute once");
        const auto value = Take(ticket.TakeFuture().get());
        Require(value == 4 && counter.Value() == 4, "Counter did not commit once");
        const auto saved = once.Complete(InvocationOutcome::Success(std::to_string(value)));
        Require(Replay(ledger.Admit("alice", "once", action, "4")) == saved &&
                    *saved->TryValue() == "4" && counter.Value() == 4,
                "replay changed Counter state");
        ExpectError(*Replay(ledger.Admit("alice", "rejected", action, "50")),
                    ErrorCode::Unavailable, "queue_full");

        for (const bool cancel : {false, true})
        {
            const std::string_view id = cancel ? "cancelled" : "expired";
            auto claim = Claim(ledger.Admit("alice", id, action, "20"));
            InvocationContext context;
            if (!cancel)
            {
                context.deadline = Clock::time_point::min();
            }
            auto skipped = Take(increment.Submit(*dispatcher, std::move(context), 20));
            if (cancel)
            {
                Require(skipped.RequestCancellation(), "could not cancel Counter request");
            }
            Require(Take(dispatcher->Drain()).processed == 1, "expected one skipped request");
            const auto outcome = skipped.TakeFuture().get();
            const auto code = cancel ? ErrorCode::Cancelled : ErrorCode::Timeout;
            Require(outcome.TryError() && outcome.TryError()->Code() == code,
                    "wrong Counter failure");
            const auto recorded = claim.Complete(InvocationOutcome::Failure(*outcome.TryError()));
            Require(recorded == Replay(ledger.Admit("alice", id, action, "20")) &&
                        recorded->TryError()->Code() == code && counter.Value() == 4,
                    "terminal replay changed the Counter value or failure");
        }
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    const std::array<std::pair<std::string_view, void (*)()>, 6> cases{{
        {"identity", IdentityAndExpiry},
        {"bounds", BoundsAndFallbacks},
        {"capacity", CapacityAndClose},
        {"concurrency", ConcurrentAdmission},
        {"publication", DelayedClockSample},
        {"counter", CounterDispatch},
    }};
    try
    {
        for (const auto& [name, run] : cases)
        {
            if (name == argv[1])
            {
                run();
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
