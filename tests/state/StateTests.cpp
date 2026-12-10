#include <Parity/State/StateDomain.h>

#include "Test.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <future>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        Require(result.HasValue(), "State operation failed");
        return std::move(result).TakeValue();
    }

    template <typename T> void ErrorIs(const Result<T>& result, ErrorCode code)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "Unexpected state result");
    }

    void Interfaces()
    {
        struct Model
        {
            std::string name;
            int selection;
            bool operator==(const Model&) const = default;
        };
        StateDomain state;
        auto model = Take(state.CreateProperty(Model{"initial", 1}));
        const auto reader = model.ReadOnly();
        const auto original = Take(reader.Snapshot());
        Require(Take(model.Set(Model{"next", 2})) && Take(state.Revision()) == 1,
                "Authoritative write did not commit once");
        const auto updated = Take(reader.Snapshot());
        auto worker =
            std::async(std::launch::async,
                       [original, updated]
                       {
                           return original.Revision() == 0 && original.Value().name == "initial" &&
                                  original.Value().selection == 1 && updated.Revision() == 1 &&
                                  updated.Value().name == "next" && updated.Value().selection == 2;
                       });
        Require(worker.get(), "A detached worker snapshot was mutable or incoherent");

        const auto left = Take(StateEntityId::Allocate());
        const auto right = Take(StateEntityId::Allocate());
        using Collection = std::vector<StateEntity<std::string>>;
        auto collection =
            Take(state.CreateProperty(Collection{{right, "second"}, {left, "first"}}));
        const CollectionSnapshot<std::string> ordered = Take(collection.ReadOnly().Snapshot());
        Require(left && right && left != right && ordered.Value().front().id == right &&
                    ordered.Revision() == 1,
                "The collection lost stable identity, order, or its capture revision");

        const auto allocate = []
        {
            std::vector<std::uint64_t> ids;
            for (int i = 0; i < 128; ++i)
            {
                ids.push_back(Take(StateEntityId::Allocate()).Value());
            }
            return ids;
        };
        auto other = std::async(std::launch::async, allocate);
        auto ids = allocate();
        const auto remaining = other.get();
        ids.insert(ids.end(), remaining.begin(), remaining.end());
        std::ranges::sort(ids);
        Require(std::ranges::adjacent_find(ids) == ids.end() &&
                    std::ranges::find(ids, left.Value()) == ids.end() &&
                    std::ranges::find(ids, right.Value()) == ids.end(),
                "Domain entity IDs reused a live or prior identity");
    }

    void Delivery()
    {
        StateDomain state;
        auto first = Take(state.CreateProperty(0));
        auto second = Take(state.CreateProperty(0));
        auto telemetry = Take(state.CreateTelemetry(7, StateClock::time_point{}));
        std::vector<int> order;
        bool guarded = false;
        const auto broken = Take(first.ReadOnly().Subscribe(
            [](const auto&)
            {
                throw std::runtime_error("subscriber failed");
            }));
        const auto firstListener = Take(first.ReadOnly().Subscribe(
            [&](const auto& update)
            {
                if (update.Value() == 3 && update.Revision() == 3)
                {
                    order.push_back(1);
                }
                const auto write = second.Set(99);
                const auto flush = state.Flush();
                const auto* writeError = write.TryError();
                const auto* flushError = flush.TryError();
                guarded = writeError && writeError->Code() == ErrorCode::Conflict && flushError &&
                          flushError->Code() == ErrorCode::Conflict;
            }));
        const auto secondListener = Take(second.ReadOnly().Subscribe(
            [&](const auto& update)
            {
                if (update.Value() == 2 && update.Revision() == 2)
                {
                    order.push_back(2);
                }
            }));
        const auto sampleListener = Take(telemetry.ReadOnly().Subscribe(
            [&](const auto& update)
            {
                if (update.Value() == 7 && update.Timestamp() == StateClock::time_point{} + 3ms &&
                    update.Revision() == 3)
                {
                    order.push_back(3);
                }
            }));

        Require(Take(first.Set(1)) && Take(second.Set(2)) && Take(first.Set(3)) &&
                    !Take(first.Set(3)) && order.empty() && Take(state.Revision()) == 3,
                "Property writes delivered early or advanced on a no-op");
        Require(Take(telemetry.Publish(7, StateClock::time_point{} + 1ms)) &&
                    Take(telemetry.Publish(7, StateClock::time_point{} + 3ms)) &&
                    !Take(telemetry.Publish(7, StateClock::time_point{} + 3ms)),
                "Telemetry did not coalesce sample timestamps");
        ErrorIs(telemetry.Publish(8, StateClock::time_point{} + 2ms), ErrorCode::InvalidArguments);
        ErrorIs(telemetry.Set(8), ErrorCode::InvalidArguments);
        Require(Take(state.Flush()) == 3 && guarded && order == std::vector<int>{1, 2, 3} &&
                    Take(state.Revision()) == 3 && Take(state.Flush()) == 0,
                "Flush lost first-dirty order, coalescing, or the reentrancy guard");
    }

    void Lifetime()
    {
        StateDomain state({2, 1});
        auto first = std::optional(Take(state.CreateProperty(1)));
        auto second = Take(state.CreateProperty(2));
        ErrorIs(state.CreateProperty(3), ErrorCode::Unavailable);
        const auto retired = first->ReadOnly();
        int calls = 0;
        auto sub = Take(retired.Subscribe(
            [&](const auto&)
            {
                ++calls;
            }));
        ErrorIs(retired.Subscribe(
                    [](const auto&)
                    {
                    }),
                ErrorCode::Unavailable);
        sub.Disconnect();
        auto replacement = Take(retired.Subscribe(
            [&](const auto&)
            {
                ++calls;
            }));
        Require(Take(first->Set(4)), "Could not queue the soon-retired property");
        first.reset();
        auto reused = Take(state.CreateProperty(5));
        Require(Take(reused.Set(6)) && Take(state.Flush()) == 1 && calls == 0,
                "Dirty retirement delivered a stale notification");
        ErrorIs(retired.Snapshot(), ErrorCode::NotFound);
        ErrorIs(retired.Subscribe(
                    [](const auto&)
                    {
                    }),
                ErrorCode::NotFound);
        Require(!replacement.IsConnected(), "Token outlived property delivery");

        auto owner = std::make_unique<StateDomain>();
        auto detached = Take(owner->CreateProperty(10));
        const auto reader = detached.ReadOnly();
        const auto saved = Take(reader.Snapshot());
        const auto stop = Take(reader.Subscribe(
            [&](const auto&)
            {
                owner.reset();
            }));
        const auto skipped = Take(reader.Subscribe(
            [&](const auto&)
            {
                ++calls;
            }));
        Require(Take(detached.Set(11)) && Take(owner->Flush()) == 1 && !owner && calls == 0 &&
                    saved.Value() == 10 && !stop.IsConnected() && !skipped.IsConnected(),
                "Domain retirement allowed another subscriber or invalidated a snapshot");
        ErrorIs(reader.Snapshot(), ErrorCode::NotFound);

        StateDomain cascade;
        auto trigger = Take(cascade.CreateProperty(0));
        auto victim = std::optional(Take(cascade.CreateProperty(0)));
        const auto early = Take(trigger.ReadOnly().Subscribe(
            [&](const auto&)
            {
                victim.reset();
            }));
        const auto later = Take(victim->ReadOnly().Subscribe(
            [&](const auto&)
            {
                ++calls;
            }));
        Require(Take(trigger.Set(1)) && Take(victim->Set(1)) && Take(cascade.Flush()) == 1 &&
                    !victim && calls == 0 && !later.IsConnected(),
                "Retirement during flush delivered a different pending property");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify interfaces, delivery, or lifetime");
        const std::string_view test(argv[1]);
        if (test == "interfaces")
        {
            Interfaces();
        }
        else if (test == "delivery")
        {
            Delivery();
        }
        else
        {
            Require(test == "lifetime", "Unknown state test");
            Lifetime();
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
