#include <Parity/State/StateDomain.h>
#include <Parity/State/TelemetryMailbox.h>

#include "Test.h"
#include <cstdlib>
#include <future>
#include <iostream>
#include <string_view>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        Require(result.HasValue(), "State publication operation failed");
        return std::move(result).TakeValue();
    }

    template <typename T> void ErrorIs(const Result<T>& result, ErrorCode code)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "Unexpected state publication error");
    }

    StateClock::time_point Stamp(int ticks)
    {
        return StateClock::time_point{StateClock::duration{ticks}};
    }

    void ApplyPending(TelemetryMailbox<int>& mailbox, Property<int>& telemetry)
    {
        const auto sample = Take(mailbox.TryTake());
        Require(sample && Take(telemetry.Publish(*sample->value, sample->timestamp)),
                "Owner did not apply the pending sample");
    }

    void ReentrantSampleRetirement()
    {
        const auto replacement = std::make_shared<const int>(9);
        bool overwriteReleased = false;
        bool destructionClosed = false;
        {
            TelemetryMailbox<int> mailbox;
            auto initial = std::shared_ptr<const int>(new const int(7),
                                                      [&](const int* retired)
                                                      {
                                                          delete retired;
                                                          const auto stale = mailbox.Publish(
                                                              replacement, Stamp(0));
                                                          overwriteReleased = stale && !*stale;
                                                      });
            Require(Take(mailbox.Publish(std::move(initial), Stamp(1))) &&
                        Take(mailbox.Publish(replacement, Stamp(2))) && overwriteReleased,
                    "Replacing a sample did not retire it outside the queue lock");
            auto final = std::shared_ptr<const int>(
                new const int(8),
                [&](const int* retired)
                {
                    delete retired;
                    const auto closed = mailbox.Publish(replacement, Stamp(4));
                    destructionClosed =
                        !closed && closed.GetError().Code() == ErrorCode::Unavailable;
                });
            Require(Take(mailbox.Publish(std::move(final), Stamp(3))),
                    "Final sample was not retained");
        }
        Require(destructionClosed, "Mailbox destruction retired a sample before closing admission");
    }

    void WorkerLifetime()
    {
        StateDomain state;
        auto telemetry = Take(state.CreateTelemetry(0, Stamp(0)));
        const auto reader = telemetry.ReadOnly();
        const auto old = Take(reader.Snapshot());
        int detachedCalls = 0;
        auto detached = Take(reader.Subscribe(
            [&](const auto&)
            {
                ++detachedCalls;
            }));
        detached.Disconnect();
        TelemetryMailbox<int> mailbox;
        ErrorIs(mailbox.Publish(nullptr, Stamp(0)), ErrorCode::InvalidArguments);
        auto worker =
            std::async(std::launch::async,
                       [&, old]
                       {
                           return old.Value() == 0 && old.Timestamp() == Stamp(0) &&
                                  Take(mailbox.Publish(std::make_shared<const int>(1), Stamp(1))) &&
                                  Take(mailbox.Publish(std::make_shared<const int>(2), Stamp(1))) &&
                                  !Take(mailbox.Publish(std::make_shared<const int>(3), Stamp(0)));
                       });
        Require(worker.get() && Take(reader.Snapshot()).Timestamp() == Stamp(0),
                "Worker changed the owner property or lost timestamp ordering");
        ApplyPending(mailbox, telemetry);
        const auto captured = Take(reader.Snapshot());
        Require(Take(state.Flush()) == 1 && detachedCalls == 0 && captured.Value() == 2 &&
                    captured.Timestamp() == Stamp(1) && captured.Revision() == 0 &&
                    old.Value() == 0 && !Take(mailbox.TryTake()) &&
                    !Take(mailbox.Publish(std::make_shared<const int>(4), Stamp(0))),
                "Drain lost the latest sample, watermark, revision, or observer lifetime");

        auto pending = std::make_shared<const int>(5);
        const std::weak_ptr<const int> lifetime = pending;
        Require(Take(mailbox.Publish(std::move(pending), Stamp(2))), "Sample was not retained");
#ifdef NDEBUG
        auto offOwner = std::async(std::launch::async,
                                   [&]
                                   {
                                       ErrorIs(mailbox.TryTake(), ErrorCode::Conflict);
                                       ErrorIs(mailbox.Close(), ErrorCode::Conflict);
                                   });
        offOwner.get();
#endif
        Require(!lifetime.expired() && mailbox.Close().HasValue() && mailbox.Close().HasValue() &&
                    lifetime.expired() && !Take(mailbox.TryTake()),
                "Close lost owner affinity or retained a discarded sample");
        ErrorIs(mailbox.Publish(std::make_shared<const int>(6), Stamp(3)), ErrorCode::Unavailable);
    }

    void CoalescingAndSubscriberPressure()
    {
        StateDomain state({2, 3});
        auto authoritative = Take(state.CreateProperty(0));
        auto telemetry = Take(state.CreateTelemetry(0, Stamp(0)));
        const auto reader = telemetry.ReadOnly();
        TelemetryMailbox<int> mailbox;
        constexpr int samples = 8192;
        const auto producer = [&](int first)
        {
            for (int i = first; i <= samples; i += 2)
            {
                Require(mailbox.Publish(std::make_shared<const int>(i), Stamp(i)).HasValue(),
                        "Mailbox rejected a producer operation");
            }
        };
        auto odd = std::async(std::launch::async, producer, 1);
        auto even = std::async(std::launch::async, producer, 2);
        odd.get();
        even.get();
        Require(Take(authoritative.Set(1)) && Take(state.Revision()) == 1,
                "The authoritative edit did not commit exactly one revision");
        Require(Take(state.Flush()) == 1, "Worker samples dirtied the owner before drain");
        ApplyPending(mailbox, telemetry);
        const auto latest = Take(reader.Snapshot());
        Require(latest.Value() == samples && latest.Timestamp() == Stamp(samples) &&
                    !Take(mailbox.TryTake()),
                "Concurrent publishers retained more than one sample or lost the newest one");

        std::promise<void> observerEntered;
        auto entered = observerEntered.get_future();
        std::promise<bool> publisherFinished;
        auto finished = publisherFinished.get_future();
        unsigned slowCalls = 0;
        unsigned brokenCalls = 0;
        unsigned healthyCalls = 0;
        bool completedDuringObserver = false;
        bool firstSampleMatches = false;
        const auto slow = Take(reader.Subscribe(
            [&](const auto&)
            {
                if (++slowCalls == 1)
                {
                    observerEntered.set_value();
                    completedDuringObserver =
                        finished.wait_for(4s) == std::future_status::ready && finished.get();
                }
            }));
        const auto broken = Take(reader.Subscribe(
            [&](const auto&)
            {
                ++brokenCalls;
                throw std::runtime_error("observer failure");
            }));
        auto healthy = Take(reader.Subscribe(
            [&](const auto& sample)
            {
                ++healthyCalls;
                firstSampleMatches = sample.Revision() == 1 && sample.Timestamp() == Stamp(samples);
            }));
        ErrorIs(reader.Subscribe(
                    [](const auto&)
                    {
                    }),
                ErrorCode::Unavailable);

        auto publisher = std::async(
            std::launch::async,
            [&]
            {
                const bool enteredObserver = entered.wait_for(4s) == std::future_status::ready;
                const auto result =
                    enteredObserver
                        ? mailbox.Publish(std::make_shared<const int>(42), Stamp(samples + 1))
                        : Result<bool>::Success(false);
                publisherFinished.set_value(result && *result);
            });
        const auto flushed = state.Flush();
        publisher.get();
        Require(flushed && *flushed == 1 && completedDuringObserver && healthyCalls == 1 &&
                    brokenCalls == 1 && slowCalls == 1 && firstSampleMatches &&
                    Take(state.Revision()) == 1,
                "Observer stalled publication, blocked another listener, or bumped revision");
        healthy.Disconnect();
        unsigned replacementCalls = 0;
        const auto replacement = Take(reader.Subscribe(
            [&](const auto& sample)
            {
                if (sample.Revision() == 1 && sample.Value() == 42 &&
                    sample.Timestamp() == Stamp(samples + 1))
                {
                    ++replacementCalls;
                }
            }));
        ApplyPending(mailbox, telemetry);
        Require(Take(state.Flush()) == 1 && slowCalls == 2 && brokenCalls == 2 &&
                    healthyCalls == 1 && replacementCalls == 1 && Take(state.Revision()) == 1,
                "Post-flush drain lost the new sample or released subscriber capacity incorrectly");
    }

    void Benchmark()
    {
        TelemetryMailbox<int> mailbox;
        const auto value = std::make_shared<const int>(17);
        constexpr int repetitions = 262144;
        const auto publishStart = StateClock::now();
        for (int i = 1; i <= repetitions; ++i)
        {
            Require(Take(mailbox.Publish(value, Stamp(i))), "Sample was not admitted");
        }
        const auto published =
            std::chrono::duration<double, std::nano>(StateClock::now() - publishStart);
        const auto last = Take(mailbox.TryTake());
        Require(last && last->timestamp == Stamp(repetitions),
                "Benchmark dropped the final sample");

        StateDomain state;
        auto telemetry = Take(state.CreateTelemetry(0, Stamp(0)));
        const auto drainStart = StateClock::now();
        for (int i = 1; i <= repetitions; ++i)
        {
            Require(Take(mailbox.Publish(value, Stamp(i + repetitions))),
                    "Sample was not admitted");
            ApplyPending(mailbox, telemetry);
            Require(Take(state.Flush()) == 1, "Benchmark skipped an owner flush");
        }
        const auto drained =
            std::chrono::duration<double, std::nano>(StateClock::now() - drainStart);
        std::cout << "overwrite_ns\t" << published.count() / repetitions
                  << "\tpublish_drain_flush_ns\t" << drained.count() / repetitions
                  << "\toperations\t" << repetitions << '\n';
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify worker, pressure, or benchmark");
        const std::string_view mode(argv[1]);
        if (mode == "worker")
        {
            WorkerLifetime();
            ReentrantSampleRetirement();
        }
        else if (mode == "pressure")
        {
            CoalescingAndSubscriberPressure();
        }
        else
        {
            Require(mode == "benchmark", "Unknown state publication test");
            Benchmark();
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
