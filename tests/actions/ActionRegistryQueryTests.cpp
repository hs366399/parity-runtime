#include <Parity/Actions/ActionRegistry.h>

#include "Counter.h"
#include "Test.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using Value = std::int64_t;

    template <typename T> T Take(Result<T> result)
    {
        auto* value = result.TryValue();
        Require(value != nullptr, "expected success");
        return std::move(*value);
    }

    template <typename T> void ExpectError(const Result<T>& result, ErrorCode code)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "unexpected error code");
    }

    ActionId Id(std::string_view name)
    {
        return Take(ActionId::Parse(name));
    }

    ActionDescriptor Describe(ActionId id, ActionRisk risk = ActionRisk::Read)
    {
        return {std::move(id), 1, "Read a value", {}, ActionValueKind::Int64, risk};
    }

    Result<Value> Read(const InvocationContext&, std::stop_token)
    {
        return Result<Value>::Success(1);
    }

    std::string EntryId(std::size_t index)
    {
        return (index < 10 ? "catalog.entry0" : "catalog.entry") + std::to_string(index);
    }

    void Pages()
    {
        unsigned hookCalls = 0;
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto foreign = Take(registry.CreateScope());
        const auto empty = Take(registry.Query());
        Require(empty.actions.empty() && empty.totalMatches == 0 && !empty.next, "empty catalog");

        const auto add = [&](std::size_t i)
        {
            const auto risk = i % 2 == 0 ? ActionRisk::Read : ActionRisk::MutateReversible;
            (void)Take(scope.RegisterDescribed<Value()>(Describe(Id(EntryId(i)), risk), Read, {},
                                                        [&](const InvocationContext&)
                                                        {
                                                            ++hookCalls;
                                                            return Result<void>::Success();
                                                        }));
        };
        for (std::size_t i = 0; i < 64; ++i)
        {
            add((i * 17) % 64);
        }
        const auto max = ActionQuery::MaximumLimit;
        (void)Take(foreign.RegisterDescribed<Value()>(Describe(Id("elsewhere.entry")), Read));
        (void)Take(foreign.Register<Value()>(Id("catalog.native"), Read));
        const auto exact = Take(registry.Query({"catalog.", {}, max}));
        Require(exact.actions.size() == 64 && exact.totalMatches == 64 && !exact.next,
                "a full last page offered another cursor");

        add(64);
        std::string prefix = "catalog.";
        const auto first = Take(registry.Query({prefix, {}, ActionQuery::DefaultLimit}));
        prefix.assign("changed");
        Require(first.actions.size() == 32 && first.totalMatches == 65 && first.next,
                "default page limits or count changed");
        const auto second = Take(registry.Query({"catalog.", {}, max}, first.next));
        Require(second.actions.size() == 33 && second.totalMatches == 65 && !second.next &&
                    second.catalogRevision == first.catalogRevision,
                "continuation did not keep the revision and full result count");
        for (std::size_t i = 0; i < 65; ++i)
        {
            const auto& row = i < 32 ? first.actions[i] : second.actions[i - 32];
            Require(row.id.Text() == EntryId(i), "lexical pagination skipped or repeated an ID");
        }
        const auto capped = Take(registry.Query({"catalog.", {}, max}));
        Require(capped.actions.size() == 64 && capped.next, "65 matches must paginate");
        const auto one = Take(registry.Query({"catalog.", {}, max}, capped.next));
        Require(one.actions.size() == 1 && one.actions.front().id.Text() == "catalog.entry64" &&
                    !one.next,
                "maximum-sized page continuation failed");

        const auto narrow = Take(registry.Query({"catalog.entry6", ActionRisk::Read, 2}));
        Require(narrow.actions.size() == 2 && narrow.totalMatches == 3 && narrow.next &&
                    narrow.actions[0].id.Text() == "catalog.entry60" &&
                    narrow.actions[1].id.Text() == "catalog.entry62",
                "prefix and risk filters did not intersect in order");
        const auto filteredLast =
            Take(registry.Query({"catalog.entry6", ActionRisk::Read, 2}, narrow.next));
        Require(filteredLast.actions.size() == 1 && filteredLast.totalMatches == 3 &&
                    filteredLast.actions.front().id.Text() == "catalog.entry64" &&
                    !filteredLast.next,
                "continuing a filtered page lost its final match");
        auto movedFrom = first.next;
        const auto moved = std::move(movedFrom);
        Require(Take(registry.Query({"catalog.", {}, 1}, moved)).actions.size() == 1,
                "moving the cursor lost its position");
        ExpectError(registry.Query({"catalog.", {}, 1}, movedFrom), ErrorCode::InvalidArguments);
        ExpectError(registry.Query({"elsewhere.", {}, max}, first.next),
                    ErrorCode::InvalidArguments);
        ExpectError(registry.Query({"catalog.", ActionRisk::Read, max}, first.next),
                    ErrorCode::InvalidArguments);
        ExpectError(registry.Query({{}, {}, 0}), ErrorCode::InvalidArguments);
        ExpectError(registry.Query({{}, {}, max + 1}), ErrorCode::InvalidArguments);
        ExpectError(registry.Query({std::string(ActionId::MaxLength + 1, 'a'), {}, 1}),
                    ErrorCode::InvalidArguments);
        ExpectError(registry.Query({{}, ActionRisk::Unspecified, 1}), ErrorCode::InvalidArguments);
        ActionRegistry different;
        ExpectError(different.Query({"catalog.", {}, max}, first.next),
                    ErrorCode::InvalidArguments);
        const auto noMatches = Take(registry.Query({"other.", {}, 1}));
        Require(noMatches.actions.empty() && noMatches.totalMatches == 0 && !noMatches.next,
                "no-match query returned rows or continuation");

#ifdef NDEBUG
        auto wrongThread = std::async(std::launch::async,
                                      [&registry]
                                      {
                                          ExpectError(registry.Query(), ErrorCode::Conflict);
                                      });
        wrongThread.get();
#endif
        Require(scope.Close().HasValue() && hookCalls == 0, "discovery evaluated availability");
        Require(first.actions.front().id.Text() == "catalog.entry00", "retirement changed a page");
        ExpectError(registry.Query({"catalog.", {}, max}, first.next), ErrorCode::Conflict);
    }

    void Mutation()
    {
        using Signature = Value(Value);
        const auto initial = [](const InvocationContext&, std::stop_token, Value value)
        {
            return Result<Value>::Success(value + 1);
        };
        const auto updated = [](const InvocationContext&, std::stop_token, Value value)
        {
            return Result<Value>::Success(value + 2);
        };
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto other = Take(registry.CreateScope());
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        auto descriptor = Describe(Id("catalog.entrywithlongtextforreplacement"));
        descriptor.arguments = {{"value", ActionValueKind::Int64}};
        auto old = Take(scope.RegisterDescribed<Signature>(descriptor, initial));
        const auto z = Id("catalog.zeta");
        (void)Take(other.RegisterDescribed<Value()>(Describe(z), Read));
        const ActionQuery query{"catalog.", {}, 1};
        const auto first = Take(registry.Query(query));
        Require(first.next.has_value(), "two described actions should paginate");

        ExpectError(other.Register<Value()>(descriptor.id, Read), ErrorCode::Conflict);
        ExpectError(other.Unregister(descriptor.id), ErrorCode::NotFound);
        ExpectError(other.UpdateDescribed<Signature>(descriptor, updated), ErrorCode::NotFound);
        auto mismatched = descriptor;
        mismatched.arguments.clear();
        ExpectError(scope.UpdateDescribed<Value()>(mismatched, Read), ErrorCode::InvalidArguments);
        auto replacement = descriptor;
        replacement.arguments.front().name = "amount";
        ExpectError(scope.UpdateDescribed<Signature>(replacement, updated), ErrorCode::Conflict);
        const auto nativeId = Id("catalog.native");
        auto native = Take(scope.Register<Value()>(nativeId, Read));
        ExpectError(scope.UpdateDescribed<Value()>(Describe(nativeId), Read), ErrorCode::NotFound);
        Require(scope.Unregister(nativeId).HasValue(), "native registration removal failed");
        ExpectError(native.Invoke(*dispatcher, {}), ErrorCode::NotFound);
        const auto unchanged = Take(registry.Query(query, first.next));
        Require(unchanged.actions.size() == 1 && unchanged.actions.front().id == z &&
                    unchanged.catalogRevision == first.catalogRevision,
                "rejected or native mutations changed catalog generation");
        Require(Take(old.Invoke(*dispatcher, {}, 3)) == 4, "rejected update changed handler");

        auto ticket = Take(old.Submit(*dispatcher, {}, 3));
        auto completion = ticket.TakeFuture();
        replacement.schemaRevision = 2;
        auto ref = Take(scope.UpdateDescribed<Signature>(replacement, updated));
        ExpectError(registry.Query(query, first.next), ErrorCode::Conflict);
        ExpectError(old.CopyDescriptor(), ErrorCode::NotFound);
        (void)Take(dispatcher->Drain());
        ExpectError(completion.get(), ErrorCode::NotFound);
        auto found = Take(registry.Find<Signature>(descriptor.id));
        Require(Take(found.Invoke(*dispatcher, {}, 3)) == 5 &&
                    Take(ref.CopyDescriptor()).arguments.front().name == "amount",
                "replacement lost its index key, handler or schema");
        ExpectError(scope.UpdateDescribed<Signature>(descriptor, initial), ErrorCode::Conflict);

        const auto fresh = Take(registry.Query(query));
        replacement.description = "A refined description";
        const auto metadataOnly = Take(scope.UpdateDescribed<Signature>(replacement, updated));
        Require(Take(metadataOnly.CopyDescriptor()).schemaRevision == 2,
                "same-schema update required a schema revision change");
        ExpectError(registry.Query(query, fresh.next), ErrorCode::Conflict);
        const auto beforeRemoval = Take(registry.Query(query));
        Require(scope.Unregister(descriptor.id).HasValue(), "described unregister failed");
        ExpectError(scope.Unregister(descriptor.id), ErrorCode::NotFound);
        ExpectError(found.Invoke(*dispatcher, {}, 3), ErrorCode::NotFound);
        ExpectError(registry.Query(query, beforeRemoval.next), ErrorCode::Conflict);
        Require(Take(registry.Query(query)).totalMatches == 1,
                "unregister changed a different scope");
    }

    void Reentrant()
    {
        bool captureSawCommit = false;
        bool validatorReplaced = false;
        unsigned calls = 0;
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        auto descriptor = Describe(Id("reentrant.entrywithlongtextforreplacement"));
        const auto priorRevision = Take(registry.Query()).catalogRevision;
        auto capture = std::shared_ptr<int>(
            nullptr,
            [&registry, &captureSawCommit, id = descriptor.id, priorRevision](int*)
            {
                const auto found = registry.Find<Value()>(id);
                const auto page = registry.Query();
                captureSawCommit = found.HasValue() && page.HasValue() &&
                                   page.TryValue()->catalogRevision == priorRevision + 2 &&
                                   page.TryValue()->actions.size() == 1 &&
                                   page.TryValue()->actions.front().description == "New";
            });
        const auto old = Take(scope.RegisterDescribed<Value()>(
            descriptor,
            [capture](const InvocationContext&, std::stop_token)
            {
                return Result<Value>::Success(static_cast<Value>(capture.use_count()));
            }));
        capture.reset();
        descriptor.description = "New";
        const auto current = Take(scope.UpdateDescribed<Value()>(descriptor, Read));
        Require(captureSawCommit, "capture destructor saw partially updated registry state");
        ExpectError(old.CopyDescriptor(), ErrorCode::NotFound);
        Require(current.CopyDescriptor().HasValue(), "new record did not survive retirement");

        const auto handler = [&](const InvocationContext&, std::stop_token)
        {
            ++calls;
            return Result<Value>::Success(1);
        };
        const auto replaceDuringValidation = Take(scope.UpdateDescribed<Value()>(
            descriptor, handler,
            [&](const InvocationContext&)
            {
                validatorReplaced = scope.UpdateDescribed<Value()>(descriptor, handler).HasValue();
                return Result<void>::Success();
            }));
        ExpectError(replaceDuringValidation.Invoke(*dispatcher, {}), ErrorCode::NotFound);
        Require(validatorReplaced && calls == 0, "replacing validator allowed stale execution");
        Require(Take(Take(registry.Find<Value()>(descriptor.id)).Invoke(*dispatcher, {})) == 1 &&
                    calls == 1,
                "the separately resolved replacement did not run normally");
    }

    void Counter()
    {
        using namespace Parity::Examples;
        CounterService counter;
        ActionRegistry registry;
        auto scope = Take(BindCounter(registry, counter));
        const auto page = Take(registry.Query({"counter.", {}, 4}));
        const std::array ids{CounterDecrement, CounterIncrement, CounterQuery, CounterReset};
        Require(page.actions.size() == ids.size() && page.totalMatches == ids.size() && !page.next,
                "Counter binding did not describe all actions");
        for (std::size_t i = 0; i < ids.size(); ++i)
        {
            Require(page.actions[i].id.Text() == ids[i] &&
                        page.actions[i].result == ActionValueKind::Int64,
                    "Counter action ID order or result schema changed");
        }
        Require(page.actions[0].arguments == page.actions[1].arguments &&
                    page.actions[0].arguments.size() == 1 &&
                    page.actions[0].arguments.front().name == "amount" &&
                    page.actions[0].arguments.front().kind == ActionValueKind::Int64 &&
                    page.actions[2].arguments.empty() && page.actions[3].arguments.empty(),
                "Counter argument schema changed");
        const auto reads = Take(registry.Query({"counter.", ActionRisk::Read, 4}));
        const auto reversible = Take(registry.Query({"counter.", ActionRisk::MutateReversible, 4}));
        const auto destructive =
            Take(registry.Query({"counter.", ActionRisk::MutateDestructive, 4}));
        Require(reads.totalMatches == 1 && reads.actions.size() == 1 &&
                    reads.actions.front().id.Text() == CounterQuery &&
                    reversible.totalMatches == 2 && destructive.totalMatches == 1 &&
                    destructive.actions.size() == 1 &&
                    destructive.actions.front().id.Text() == CounterReset,
                "Counter risk metadata did not filter correctly");
        Require(scope.Close().HasValue() && Take(registry.Query()).actions.empty(),
                "Counter declarations remained after scope close");
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    const std::array<std::pair<std::string_view, void (*)()>, 4> tests{
        {{"pages", Pages}, {"mutation", Mutation}, {"reentrant", Reentrant}, {"counter", Counter}}};
    try
    {
        for (const auto& [name, test] : tests)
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
