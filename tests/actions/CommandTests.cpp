#include <Parity/Actions/CommandDispatcher.h>

#include "Test.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <latch>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        auto* value = result.TryValue();
        Require(value != nullptr, result.HasValue() ? "" : result.TryError()->Message());
        return std::move(*value);
    }

    template <typename T> void ExpectError(const Result<T>& result, ErrorCode code)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "unexpected command error");
    }

    template <typename T> Result<T> Read(CommandTicket<T>& ticket)
    {
        auto result = ticket.TakeFuture();
        Require(result.wait_for(5s) == std::future_status::ready, "command result was not ready");
        return result.get();
    }

    Result<void> NoWake()
    {
        return Result<void>::Success();
    }

    Result<int> ReadRevision(const InvocationContext& context, std::stop_token)
    {
        Require(context.invocationId == "req.42", "invocation ID was not owned");
        Require(context.origin == InvocationOrigin::Human, "wrong origin");
        return Result<int>::Success(static_cast<int>(context.expectedRevision.value_or(0)));
    }

    struct ThrowingMove
    {
        ThrowingMove() = default;
        ThrowingMove(ThrowingMove&&)
        {
            throw std::runtime_error("result move");
        }
    };

    struct ThrowingCopy
    {
        ThrowingCopy() = default;
        ThrowingCopy(const ThrowingCopy&)
        {
            // Keep the synthetic failure at runtime so optimized MSVC builds still instantiate
            // and check the ordinary callback-construction path.
            static const volatile bool failCopy = true;
            if (failCopy)
            {
                throw std::runtime_error("callback copy");
            }
        }

        Result<int> operator()(const InvocationContext&, std::stop_token) const
        {
            return Result<int>::Success(0);
        }
    };

    void Admission()
    {
        ExpectError(CommandDispatcher::Create({}), ErrorCode::InvalidArguments);
        ExpectError(CommandDispatcher::Create(NoWake, 0), ErrorCode::InvalidArguments);
        ExpectError(CommandDispatcher::Create(NoWake, (std::numeric_limits<std::size_t>::max)()),
                    ErrorCode::InvalidArguments);
        int wakes = 0;
        auto dispatcher = Take(CommandDispatcher::Create(
            [&]
            {
                ++wakes;
                return NoWake();
            },
            3));
        const auto owner = std::this_thread::get_id();
        int executed = 0;
        auto body = [&](const InvocationContext& context, std::stop_token)
        {
            Require(std::this_thread::get_id() == owner, "command ran off the owner thread");
            ++executed;
            return ReadRevision(context, {});
        };
        InvocationContext context{"req.42", InvocationOrigin::Human, {}, 9};
        Require(Take(dispatcher->Invoke<int>(context, body)) == 9, "direct result did not match");

        auto first = Take(dispatcher->Submit<int>(context, body));
        context.invocationId.clear();
        context.expectedRevision = 99;
        auto cancelled = Take(dispatcher->Submit<int>(context, body));
        Require(cancelled.RequestCancellation(), "could not cancel queued command");
        InvocationContext expired;
        expired.deadline = std::chrono::steady_clock::now() - 1s;
        auto timedOut = Take(dispatcher->Submit<int>(expired, body));
        ExpectError(dispatcher->Submit<int>({}, body), ErrorCode::Unavailable);
        const ThrowingCopy needsSpace;
        ExpectError(dispatcher->Submit<int>({}, needsSpace), ErrorCode::Unavailable);
        ExpectError(dispatcher->Invoke<int>(context, body), ErrorCode::Conflict);
        ExpectError(dispatcher->Drain(0), ErrorCode::InvalidArguments);
        Require(wakes == 3, "rejected admission signaled or accepted admission failed to signal");

        const auto one = Take(dispatcher->Drain(1));
        Require(one.processed == 1 && one.workRemaining, "wrong first drain report");
        Require(Take(Read(first)) == 9, "queued context was not a snapshot");
        const auto rest = Take(dispatcher->Drain(2));
        Require(rest.processed == 2 && !rest.workRemaining, "skipped commands did not use budget");
        ExpectError(Read(cancelled), ErrorCode::Cancelled);
        ExpectError(Read(timedOut), ErrorCode::Timeout);
        Require(executed == 2, "a skipped command executed");
        ExpectError(dispatcher->Invoke<int>(expired, body), ErrorCode::Timeout);
        ExpectError(dispatcher->Submit<int>({}, needsSpace), ErrorCode::InternalError);

        auto nested = Take(dispatcher->Submit<void>(
            {},
            [&](const InvocationContext&, std::stop_token)
            {
                ExpectError(dispatcher->Invoke<int>(context, body), ErrorCode::Conflict);
                ExpectError(dispatcher->Drain(), ErrorCode::Conflict);
                auto child = Take(dispatcher->Submit<int>(
                    {"req.42", InvocationOrigin::Human, {}, 3}, ReadRevision));
                return NoWake();
            }));
        Require(Take(dispatcher->Drain(1)).workRemaining, "nested submission was lost");
        Require(Read(nested).HasValue(), "nested call guard failed");
        Require(Take(dispatcher->Drain()).processed == 1, "child did not run after parent");

        auto owned = Take(dispatcher->Submit<std::unique_ptr<int>>(
            {},
            [value = std::make_unique<int>(7)](const InvocationContext&, std::stop_token) mutable
            {
                return Result<std::unique_ptr<int>>::Success(std::move(value));
            }));
        auto moveError =
            Take(dispatcher->Submit<ThrowingMove>({},
                                                  [](const InvocationContext&, std::stop_token)
                                                  {
                                                      return Result<ThrowingMove>::Success();
                                                  }));
        auto exception = Take(
            dispatcher->Submit<int>({},
                                    [](const InvocationContext&, std::stop_token) -> Result<int>
                                    {
                                        throw std::runtime_error("command body");
                                    }));
        Require(Take(dispatcher->Drain()).processed == 3, "drain stopped after one command failed");
        Require(*Take(Read(owned)) == 7, "move-only command result was lost");
        bool sawMoveFailure = false;
        try
        {
            (void)Read(moveError);
        }
        catch (const std::runtime_error& error)
        {
            sawMoveFailure = std::string_view(error.what()) == "result move";
        }
        Require(sawMoveFailure, "ready future did not propagate the payload move exception");
        ExpectError(Read(exception), ErrorCode::InternalError);
        ExpectError(
            dispatcher->Invoke<void>({},
                                     [](const InvocationContext&, std::stop_token) -> Result<void>
                                     {
                                         throw std::bad_alloc();
                                     }),
            ErrorCode::Unavailable);

        auto defaults = Take(CommandDispatcher::Create(NoWake));
        std::vector<CommandTicket<int>> tickets;
        for (std::size_t i = 0; i < 256; ++i)
        {
            tickets.push_back(Take(
                defaults->Submit<int>({"req.42", InvocationOrigin::Human, {}, 1}, ReadRevision)));
        }
        ExpectError(defaults->Submit<int>({}, ReadRevision), ErrorCode::Unavailable);
        const auto batch = Take(defaults->Drain());
        Require(batch.processed == 64 && batch.workRemaining, "wrong default drain budget");
        Require(Take(Read(tickets.front())) == 1, "default batch did not complete its futures");
        Require(defaults->Shutdown().HasValue(), "could not shut down default queue");
        ExpectError(Read(tickets.back()), ErrorCode::Cancelled);

#ifdef NDEBUG
        auto wrong = std::async(std::launch::async,
                                [&]
                                {
                                    ExpectError(dispatcher->Invoke<int>(context, ReadRevision),
                                                ErrorCode::Conflict);
                                    ExpectError(dispatcher->Drain(), ErrorCode::Conflict);
                                    ExpectError(dispatcher->Shutdown(), ErrorCode::Conflict);
                                });
        wrong.get();
#endif
    }

    void Wake()
    {
        int wakes = 0;
        std::latch inWake(1);
        std::latch releaseWake(1);
        auto dispatcher = Take(CommandDispatcher::Create(
            [&]
            {
                if (++wakes == 5)
                {
                    inWake.count_down();
                    releaseWake.wait();
                    return Result<void>::Failure({ErrorCode::IoError, "wake failed", "fixture"});
                }
                return NoWake();
            },
            4));
        std::vector<int> order;
        auto submit = [&](int step)
        {
            return dispatcher->Submit<void>({},
                                            [&, step](const InvocationContext&, std::stop_token)
                                            {
                                                order.push_back(step);
                                                return NoWake();
                                            });
        };
        auto one = Take(submit(1));
        auto two = Take(submit(2));
        auto three = Take(submit(3));
        Require(Take(dispatcher->Drain(2)).workRemaining, "could not advance ring head");
        auto four = Take(submit(4));
        auto failed = std::async(std::launch::async,
                                 [&]
                                 {
                                     return submit(-1);
                                 });
        inWake.wait();
        auto five = submit(5);
        releaseWake.count_down();
        const auto failure = failed.get();
        ExpectError(failure, ErrorCode::IoError);
        Require(failure.TryError()->Details() == "fixture", "wake error details changed");
        auto fiveTicket = Take(std::move(five));
        auto six = Take(submit(6));
        const auto drained = Take(dispatcher->Drain());
        Require(drained.processed == 4 && !drained.workRemaining,
                "withdrawal did not reclaim capacity");
        Require(order == std::vector<int>{1, 2, 3, 4, 5, 6}, "wrapped withdrawal changed FIFO");
        for (auto* ticket : {&one, &two, &three, &four, &fiveTicket, &six})
        {
            Require(Read(*ticket).HasValue(), "withdrawal affected a different ticket");
        }

        auto throws = Take(CommandDispatcher::Create(
            []() -> Result<void>
            {
                throw std::runtime_error("wake");
            }));
        ExpectError(throws->Submit<int>({}, ReadRevision), ErrorCode::InternalError);
        Require(Take(throws->Drain()).processed == 0, "throwing wake left work queued");
    }

    struct ReleaseCapture
    {
        CommandDispatcher& dispatcher;
        bool& released;

        ~ReleaseCapture()
        {
            // Verifies that destroying the queued callable cannot deadlock with admission.
            const auto result = dispatcher.Submit<int>({}, ReadRevision);
            released = result.TryError() && result.TryError()->Code() == ErrorCode::Unavailable;
        }
    };

    struct CheckCaptureThread
    {
        std::thread::id owner;
        std::atomic_bool& releasedOnOwner;

        ~CheckCaptureThread()
        {
            releasedOnOwner.store(std::this_thread::get_id() == owner, std::memory_order_relaxed);
        }
    };

    void WakeRace(bool shutdown)
    {
        std::latch inWake(1);
        std::latch releaseWake(1);
        auto dispatcher = Take(CommandDispatcher::Create(
            [&]
            {
                inWake.count_down();
                releaseWake.wait();
                return Result<void>::Failure({ErrorCode::IoError, "wake after claim", {}});
            },
            1));
        const auto owner = std::this_thread::get_id();
        bool called = false;
        std::atomic_bool releasedOnOwner{false};
        auto producer = std::async(
            std::launch::async,
            [&]
            {
                return dispatcher->Submit<int>(
                    {},
                    [&, capture = std::make_unique<CheckCaptureThread>(owner, releasedOnOwner)](
                        const InvocationContext&, std::stop_token)
                    {
                        called = true;
                        Require(std::this_thread::get_id() == owner, "callback ran on producer");
                        Require(capture != nullptr, "missing capture");
                        return Result<int>::Success(42);
                    });
            });
        inWake.wait();
        const bool claimed =
            shutdown ? dispatcher->Shutdown().HasValue() : dispatcher->Drain().HasValue();
        const bool released = releasedOnOwner.load(std::memory_order_relaxed);
        releaseWake.count_down();
        Require(claimed, "owner did not claim the submission");
        Require(released, "the owner did not release the capture before the wake finished");
        auto accepted = Take(producer.get());
        auto result = Read(accepted);
        if (shutdown)
        {
            ExpectError(result, ErrorCode::Cancelled);
            Require(!called, "shutdown ran a pending callback");
        }
        else
        {
            Require(called && Take(std::move(result)) == 42, "wake failure hid completed work");
        }
    }

    void Shutdown()
    {
        WakeRace(false);
        WakeRace(true);

        auto dispatcher = Take(CommandDispatcher::Create(NoWake));
        auto active =
            Take(dispatcher->Submit<int>({},
                                         [&](const InvocationContext&, std::stop_token)
                                         {
                                             Require(dispatcher->Shutdown().HasValue(),
                                                     "active callback could not shut down");
                                             return Result<int>::Success(55);
                                         }));
        bool captureReleased = false;
        // Direct aggregate emplacement avoids destroying a temporary probe before shutdown.
        auto probe = std::make_unique<ReleaseCapture>(*dispatcher, captureReleased);
        auto pending = Take(dispatcher->Submit<void>(
            {},
            [capture = std::move(probe)](const InvocationContext&, std::stop_token)
            {
                return capture ? NoWake()
                               : Result<void>::Failure({ErrorCode::InternalError, {}, {}});
            }));
        const auto report = Take(dispatcher->Drain());
        Require(report.processed == 1 && !report.workRemaining, "drain continued after shutdown");
        Require(Take(Read(active)) == 55, "shutdown replaced a running result");
        ExpectError(Read(pending), ErrorCode::Cancelled);
        Require(captureReleased && dispatcher->Shutdown().HasValue(), "shutdown cleanup failed");
        ExpectError(dispatcher->Submit<int>({}, ReadRevision), ErrorCode::Unavailable);
        ExpectError(dispatcher->Drain(), ErrorCode::Unavailable);

        auto scoped = Take(CommandDispatcher::Create(NoWake));
        auto abandoned = Take(scoped->Submit<int>({}, ReadRevision));
        scoped.reset();
        ExpectError(Read(abandoned), ErrorCode::Cancelled);
    }

    void ConcurrentProducers()
    {
        auto dispatcher = Take(CommandDispatcher::Create(NoWake, 32));
        std::latch executing(1);
        std::latch cancellation(1);
        auto active = Take(dispatcher->Submit<int>(
            {},
            [&](const InvocationContext&, std::stop_token stop)
            {
                executing.count_down();
                cancellation.wait();
                Require(stop.stop_requested(), "active command could not observe cancellation");
                return Result<int>::Success(77);
            }));
        std::jthread cancel(
            [&]
            {
                executing.wait();
                (void)active.RequestCancellation();
                cancellation.count_down();
            });
        Require(Take(dispatcher->Drain()).processed == 1, "active command was not drained");
        cancel.join();
        Require(Take(Read(active)) == 77, "cooperative cancellation replaced the callback outcome");

        constexpr std::size_t Producers = 4;
        constexpr std::size_t PerProducer = 256;
        std::array<std::size_t, Producers> observed{};
        std::array<std::future<bool>, Producers> producers;
        std::latch begin(Producers + 1);
        for (std::size_t producer = 0; producer < Producers; ++producer)
        {
            producers[producer] = std::async(
                std::launch::async,
                [&, producer]
                {
                    std::vector<CommandTicket<std::size_t>> tickets;
                    tickets.reserve(PerProducer);
                    begin.arrive_and_wait();
                    const auto deadline = std::chrono::steady_clock::now() + 8s;
                    for (std::size_t sequence = 0; sequence < PerProducer; ++sequence)
                    {
                        for (;;)
                        {
                            auto result = dispatcher->Submit<std::size_t>(
                                {},
                                [&, producer, sequence](const InvocationContext&, std::stop_token)
                                {
                                    if (observed[producer]++ != sequence)
                                    {
                                        return Result<std::size_t>::Failure(
                                            {ErrorCode::Conflict, "producer order changed", {}});
                                    }
                                    return Result<std::size_t>::Success(sequence);
                                });
                            if (auto* ticket = result.TryValue())
                            {
                                tickets.push_back(std::move(*ticket));
                                break;
                            }
                            if (result.TryError()->Code() != ErrorCode::Unavailable ||
                                std::chrono::steady_clock::now() >= deadline)
                            {
                                return false;
                            }
                            std::this_thread::yield();
                        }
                    }
                    for (std::size_t sequence = 0; sequence < PerProducer; ++sequence)
                    {
                        auto result = Read(tickets[sequence]);
                        if (!result.HasValue() || *result.TryValue() != sequence)
                        {
                            return false;
                        }
                    }
                    return true;
                });
        }
        begin.arrive_and_wait();
        std::size_t processed = 0;
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        while (processed < Producers * PerProducer && std::chrono::steady_clock::now() < deadline)
        {
            const auto report = Take(dispatcher->Drain(11));
            processed += report.processed;
            if (report.processed == 0)
            {
                std::this_thread::yield();
            }
        }
        Require(dispatcher->Shutdown().HasValue(), "could not close concurrent test");
        for (auto& producer : producers)
        {
            Require(producer.get(), "producer did not receive its ordered results");
        }
        Require(processed == Producers * PerProducer, "concurrent queue lost commands");
    }

    void Completion()
    {
        auto dispatcher = Take(CommandDispatcher::Create(NoWake, 4));
        auto execute = [](const InvocationContext&, std::stop_token)
        {
            return Result<ThrowingMove>::Success();
        };
        std::array delivered{ErrorCode::InternalError, ErrorCode::InternalError,
                             ErrorCode::InternalError};
        std::size_t calls = 0;
        bool entered = false;
        bool ownerThread = true;
        bool nestedRejected = false;
        const auto owner = std::this_thread::get_id();
        const auto observe = [&](CommandOutcome<ThrowingMove>& outcome)
        {
            ownerThread = ownerThread && std::this_thread::get_id() == owner;
            ++calls;
            if (outcome.View())
            {
                entered = true;
                const auto nested = dispatcher->Invoke<ThrowingMove>({}, execute);
                nestedRejected = !nested && nested.GetError().Reason() == "nested_call";
                static_cast<void>(outcome.TakeResult());
            }
            else if (calls >= 2 && calls <= delivered.size() + 1)
            {
                delivered[calls - 2] = outcome.View().GetError().Code();
            }
        };
        auto first = Take(dispatcher->SubmitWithCompletion<ThrowingMove>({}, execute, observe));
        const auto busy = dispatcher->Invoke<ThrowingMove>({}, execute);
        Require(!busy && busy.GetError().Reason() == "busy", "direct execution bypassed the queue");
        auto canceled = Take(dispatcher->SubmitWithCompletion<ThrowingMove>({}, execute, observe));
        Require(canceled.RequestCancellation(), "callback ticket did not cancel");
        InvocationContext expired;
        expired.deadline = std::chrono::steady_clock::time_point::min();
        auto deadline =
            Take(dispatcher->SubmitWithCompletion<ThrowingMove>(expired, execute, observe));
        Require(Take(dispatcher->Drain()).processed == 3 && entered && nestedRejected && calls == 3,
                "a throwing payload or failed observer disrupted terminal delivery");
        auto stopped = Take(dispatcher->SubmitWithCompletion<ThrowingMove>({}, execute, observe));
        Require(dispatcher->Shutdown().HasValue() && calls == 4 && ownerThread &&
                    delivered ==
                        std::array{ErrorCode::Cancelled, ErrorCode::Timeout, ErrorCode::Cancelled},
                "cancellation, timeout or shutdown failed to deliver once on the owner");
        ExpectError(dispatcher->SubmitWithCompletion<ThrowingMove>({}, execute, observe),
                    ErrorCode::Unavailable);

        bool observedFailedWake = false;
        auto withdrawn = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::IoError));
            }));
        ExpectError(withdrawn->SubmitWithCompletion<ThrowingMove>({}, execute,
                                                                  [&](auto&)
                                                                  {
                                                                      observedFailedWake = true;
                                                                  }),
                    ErrorCode::IoError);
        Require(Take(withdrawn->Drain()).processed == 0 && !observedFailedWake,
                "withdrawn admission called its completion");

        std::latch signaled{1};
        std::latch stopWake{1};
        auto claimed = Take(CommandDispatcher::Create(
            [&]
            {
                signaled.count_down();
                stopWake.wait();
                return Result<void>::Failure(Error::Builtin(ErrorCode::IoError));
            }));
        unsigned claimedDeliveries = 0;
        auto producer = std::async(std::launch::async,
                                   [&]
                                   {
                                       return claimed->SubmitWithCompletion<ThrowingMove>(
                                           {}, execute,
                                           [&](auto& outcome)
                                           {
                                               if (outcome.View())
                                               {
                                                   ++claimedDeliveries;
                                               }
                                           });
                                   });
        signaled.wait();
        const auto claimedReport = claimed->Drain();
        stopWake.count_down();
        Require(claimedReport && claimedReport.Value().processed == 1 &&
                    producer.get().HasValue() && claimedDeliveries == 1,
                "a failing wake reversed an already claimed submission");
    }

    void Measure()
    {
        const auto command = [](const InvocationContext&, std::stop_token)
        {
            return NoWake();
        };
        constexpr std::size_t Rounds = 1024;
        for (const std::size_t capacity : {64, 256, 1024})
        {
            auto dispatcher = Take(CommandDispatcher::Create(NoWake, capacity));
            std::vector<CommandTicket<void>> tickets;
            tickets.reserve(capacity);
            using Clock = std::chrono::steady_clock;
            Clock::duration submission{}, delivery{}, completion{};
            for (std::size_t round = 0; round < Rounds; ++round)
            {
                const auto start = Clock::now();
                for (std::size_t i = 0; i < capacity; ++i)
                {
                    tickets.push_back(Take(dispatcher->Submit<void>({}, command)));
                }
                const auto submitted = Clock::now();
                Require(Take(dispatcher->Drain(capacity)).processed == capacity,
                        "lost benchmark work");
                const auto delivered = Clock::now();
                for (auto& ticket : tickets)
                {
                    Require(ticket.TakeFuture().get().HasValue(), "lost benchmark result");
                }
                tickets.clear();
                const auto completed = Clock::now();
                submission += submitted - start;
                delivery += delivered - submitted;
                completion += completed - delivered;
            }
            const auto count = Rounds * capacity;
            const auto perCommand = [count](Clock::duration elapsed)
            {
                return std::chrono::duration<double, std::nano>(elapsed).count() / count;
            };
            std::cout << capacity << " slots, " << count << " commands, ns per command: submit "
                      << perCommand(submission) << ", drain " << perCommand(delivery) << ", get "
                      << perCommand(completion) << '\n';
        }
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    try
    {
        for (const auto& [name, run] : std::array<std::pair<std::string_view, void (*)()>, 6>{
                 {{"admission", Admission},
                  {"wake", Wake},
                  {"shutdown", Shutdown},
                  {"concurrency", ConcurrentProducers},
                  {"completion", Completion},
                  {"benchmark", Measure}}})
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
