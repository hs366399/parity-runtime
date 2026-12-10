#include <Parity/Actions/ActionDeclaration.h>
#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Core/Log.h>
#include <Parity/State/CollectionPage.h>
#include <Parity/State/StateDomain.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <tuple>

namespace StateQueryTest
{
    struct Row
    {
        std::uint64_t id;
        std::uint32_t value;
        bool operator==(const Row&) const = default;
    };

    struct Page
    {
        std::uint64_t revision;
        std::uint64_t total;
        std::uint64_t offset;
        std::vector<Row> items;
        bool operator==(const Page&) const = default;
    };
} // namespace StateQueryTest

namespace Parity
{
    template <> struct ActionRecordTraits<StateQueryTest::Row>
    {
        static constexpr std::string_view Id = "statetest.row";
        static constexpr auto Fields =
            std::tuple{ActionMember{"id", &StateQueryTest::Row::id},
                       ActionMember{"value", &StateQueryTest::Row::value}};
    };

    template <> struct ActionRecordTraits<StateQueryTest::Page>
    {
        static constexpr std::string_view Id = "statetest.page";
        static constexpr auto Fields = std::tuple{
            ActionMember{"revision", &StateQueryTest::Page::revision},
            ActionMember{"total", &StateQueryTest::Page::total},
            ActionMember{"offset", &StateQueryTest::Page::offset},
            ActionMember{"items", &StateQueryTest::Page::items},
        };
    };
} // namespace Parity

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;
    using StateQueryTest::Page;
    using RowValue = std::uint32_t;
    using Rows = std::vector<StateEntity<RowValue>>;
    constexpr std::uint32_t rowCount = 16384;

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
                "Unexpected state query result");
    }

    Rows MakeRows(std::uint32_t count)
    {
        Rows rows;
        rows.reserve(count);
        for (std::uint32_t value = 0; value < count; ++value)
        {
            rows.push_back({Take(StateEntityId::Allocate()), value});
        }
        return rows;
    }

    bool IsEven(const StateEntity<RowValue>& row)
    {
        return row.value % 2 == 0;
    }

    void Pages()
    {
        struct EvenFilter
        {
            bool operator()(const StateEntity<RowValue>& row) &
            {
                return IsEven(row);
            }
        };
        StateDomain state;
        const auto collection = Take(state.CreateProperty(MakeRows(rowCount)));
        const auto snapshot = Take(collection.ReadOnly().Snapshot());
        const auto first = Take(PageCollection(snapshot));
        Require(first.revision == 0 && first.total == rowCount && first.offset == 0 &&
                    first.items.size() == CollectionPageRequest::DefaultLimit &&
                    first.items.front() == snapshot.Value().front(),
                "Default paging lost revision, count, order or identity");
        const auto middle = Take(PageCollection(snapshot, {7511, 17, 0}, EvenFilter{}));
        Require(middle.total == rowCount / 2 && middle.offset == 7511 &&
                    middle.items.size() == 17 && middle.items.front() == snapshot.Value()[15022] &&
                    middle.items.back() == snapshot.Value()[15054],
                "Large filtered page used the wrong order, offset, or total");
        const auto end = Take(PageCollection(snapshot, {8191, 64, {}}, IsEven));
        Require(end.total == 8192 && end.items.size() == 1 &&
                    end.items.front() == snapshot.Value()[16382],
                "Tail page did not stop at the last match");
        constexpr auto maxOffset = (std::numeric_limits<std::uint64_t>::max)();
        const auto past = Take(PageCollection(snapshot, {maxOffset, 64, {}}, IsEven));
        Require(past.offset == maxOffset && past.total == 8192 && past.items.empty(),
                "Out-of-range offset overflowed or changed the total");
        ErrorIs(PageCollection(snapshot, {0, 0, {}}), ErrorCode::InvalidArguments);
        ErrorIs(PageCollection(snapshot, {0, 65, {}}), ErrorCode::InvalidArguments);
        ErrorIs(PageCollection(snapshot, {0, 1, 1}), ErrorCode::Conflict, "stale_revision");
        ErrorIs(PageCollection(snapshot, {},
                               [](const auto&) -> bool
                               {
                                   throw std::runtime_error("filter failure");
                               }),
                ErrorCode::InternalError);
    }

    ActionValue::Record Arguments(std::uint64_t offset, std::uint64_t limit)
    {
        return {{"offset", ActionValue{offset}},
                {"limit", ActionValue{limit}},
                {"even_only", ActionValue{true}}};
    }

    Result<ActionInvocationResult> Read(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                                        const ActionId& id, InvocationContext context,
                                        ActionValue::Record arguments)
    {
        auto submitted = runtime.Submit(id, std::move(context), std::move(arguments));
        if (const auto* error = submitted.TryError())
        {
            return Result<ActionInvocationResult>::Failure(*error);
        }
        if (const auto* outcome = std::get_if<InvocationReplay>(&submitted.Value()))
        {
            return ReadActionInvocation(*outcome);
        }
        auto future = std::get<ActionRuntimeTicket>(submitted.Value()).TakeFuture();
        Require(Take(dispatcher.Drain()).processed == 1 &&
                    future.wait_for(1s) == std::future_status::ready,
                "Query did not settle on the dispatcher");
        return ReadActionInvocation(future.get());
    }

    void GovernedQuery(bool crossCommit)
    {
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        StateDomain state;
        auto collection = Take(state.CreateProperty(MakeRows(rowCount)));
        const auto binding = collection.ReadOnly();
        ActionRuntime runtime(*dispatcher, {});
        auto scope = Take(runtime.Registry().CreateScope());
        constexpr std::string_view name = "model.query";
        const auto actionId = Take(ActionId::Parse(name));
        const std::array parameters{
            ActionParameter{"offset"},
            ActionParameter{"limit", ActionNumericRange{std::uint64_t{1}, std::uint64_t{64}}},
            ActionParameter{"even_only"}};
        const auto revision = [&]
        {
            return state.Revision();
        };
        const auto query = Take(RegisterAction(
            scope, {name, "Page the model", ActionRisk::Read, parameters},
            [&](std::uint64_t offset, std::uint32_t limit, bool evenOnly) -> Result<Page>
            {
                const auto snapshot = binding.Snapshot();
                if (const auto* error = snapshot.TryError())
                {
                    return Result<Page>::Failure(*error);
                }
                auto page = PageCollection(snapshot.Value(), {offset, limit, {}},
                                           [evenOnly](const auto& row)
                                           {
                                               return !evenOnly || IsEven(row);
                                           });
                if (const auto* error = page.TryError())
                {
                    return Result<Page>::Failure(*error);
                }
                Page result{page->revision, page->total, page->offset, {}};
                result.items.reserve(page->items.size());
                for (const auto& row : page->items)
                {
                    result.items.push_back({row.id.Value(), row.value});
                }
                return Result<Page>::Success(std::move(result));
            },
            {}, {}, revision));

        auto& authority = *runtime.Registry().Authority();
        InvocationContext context;
        context.principal =
            Take(authority.Issue("reader", {.read = true, .mutateReversible = true}));
        context.invocationId = "state.page.first";
        context.expectedRevision = 0;
        const auto native = Take(query.Invoke(*dispatcher, context, 0, 64, true));
        const auto governed = Take(Read(runtime, *dispatcher, actionId, context, Arguments(0, 64)));
        Require(Take(DecodeActionValue<Page>(governed.value)) == native && native.revision == 0 &&
                    native.items.size() == 64 && native.total == rowCount / 2 && !governed.changed,
                "Typed and governed callers disagree on the full bounded page");

        if (!crossCommit)
        {
            context.invocationId = "state.page.invalid";
            ErrorIs(Read(runtime, *dispatcher, actionId, context, Arguments(0, 65)),
                    ErrorCode::InvalidArguments);
            ErrorIs(query.Invoke(*dispatcher, context, 0, 65, true), ErrorCode::InvalidArguments);
            context.principal = Take(authority.Issue("denied", {}));
            context.invocationId = "state.page.denied";
            ErrorIs(Read(runtime, *dispatcher, actionId, context, {}), ErrorCode::PermissionDenied);
            return;
        }

        const auto old = Take(binding.Snapshot());
        const auto reverse = Take(RegisterAction(
            scope, {"model.reverse", "Reverse model order", ActionRisk::MutateReversible},
            [&]() -> Result<bool>
            {
                auto rows = Take(binding.Snapshot());
                auto reversed = rows.Value();
                std::ranges::reverse(reversed);
                return collection.Set(std::move(reversed));
            },
            {}, {}, revision));
        context.invocationId = "state.reverse";
        Require(Take(reverse.Invoke(*dispatcher, context)) && Take(state.Revision()) == 1,
                "Expected-revision mutation did not advance the collection revision once");
        context.invocationId = "state.reverse.stale";
        ErrorIs(reverse.Invoke(*dispatcher, context), ErrorCode::Conflict, "stale_revision");
        context.invocationId = "state.page.pinned";
        ErrorIs(Read(runtime, *dispatcher, actionId, context, Arguments(64, 64)),
                ErrorCode::Conflict, "stale_revision");
        context.expectedRevision.reset();
        context.invocationId = "state.page.fresh";
        const auto next = Take(Read(runtime, *dispatcher, actionId, context, Arguments(64, 64)));
        const auto decoded = Take(DecodeActionValue<Page>(next.value));
        Require(decoded.revision != native.revision && decoded.revision == 1 &&
                    decoded.items.front().value == rowCount - 130 &&
                    native.items.front().id == old.Value().front().id.Value() &&
                    Take(PageCollection(old)).revision == 0,
                "Pages crossing a commit hid the change or modified the old snapshot");
    }

    void Benchmark()
    {
        StateDomain state;
        const auto collection = Take(state.CreateProperty(MakeRows(rowCount)));
        const auto snapshot = Take(collection.ReadOnly().Snapshot());
        constexpr unsigned repetitions = 4096;
        std::uint64_t checksum = 0;
        const auto start = StateClock::now();
        for (unsigned i = 0; i < repetitions; ++i)
        {
            const auto page = Take(PageCollection(snapshot, {i, 64, {}}, IsEven));
            checksum += page.items.back().value + page.total;
        }
        const auto nanoseconds =
            std::chrono::duration<double, std::nano>(StateClock::now() - start);
        std::cout << "filtered_page_ns\t" << nanoseconds.count() / repetitions << "\tchecksum\t"
                  << checksum << '\n';
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify pages, governed, revision, or benchmark");
        const auto quiet = Parity::Logger::BindCallback(
            [](auto, auto)
            {
            });
        const std::string_view mode(argv[1]);
        if (mode == "pages")
        {
            Pages();
        }
        else if (mode == "benchmark")
        {
            Benchmark();
        }
        else
        {
            Require(mode == "governed" || mode == "revision", "Unknown state query test");
            GovernedQuery(mode == "revision");
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
