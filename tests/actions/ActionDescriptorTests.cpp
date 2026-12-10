#include <Parity/Actions/ActionDeclaration.h>

#include "Counter.h"
#include "Test.h"
#include <array>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using Kind = ActionValueKind;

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

    ActionDescriptor Describe(std::string_view id)
    {
        return {Take(ActionId::Parse(id)), 1, "Read a value", {}, Kind::Int64, ActionRisk::Read};
    }

    Result<std::int64_t> Read(const InvocationContext&, std::stop_token)
    {
        return Result<std::int64_t>::Success(1);
    }

    void Schema()
    {
        using Signature = double(std::int64_t, std::string);
        const auto handler =
            [](const InvocationContext&, std::stop_token, std::int64_t, std::string)
        {
            return Result<double>::Success(1.0);
        };
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto descriptor = Describe("schema.typed");
        descriptor.arguments = {{"count", Kind::Int64}, {"label", Kind::Utf8String}};
        descriptor.result = Kind::Float64;

        const auto refused = [&](const ActionDescriptor& invalid)
        {
            ExpectError(scope.RegisterDescribed<Signature>(invalid, handler),
                        ErrorCode::InvalidArguments);
            ExpectError(registry.Find<Signature>(descriptor.id), ErrorCode::NotFound);
        };
        auto invalid = descriptor;
        invalid.schemaRevision = 0;
        refused(invalid);
        invalid = descriptor;
        invalid.description.clear();
        refused(invalid);
        invalid = descriptor;
        invalid.risk = ActionRisk::Unspecified;
        refused(invalid);
        invalid.risk = static_cast<ActionRisk>(200);
        refused(invalid);
        invalid = descriptor;
        invalid.arguments.pop_back();
        refused(invalid);
        invalid = descriptor;
        invalid.arguments[0].name = invalid.arguments[1].name;
        refused(invalid);
        invalid.arguments[0].name.clear();
        refused(invalid);
        invalid = descriptor;
        std::swap(invalid.arguments[0], invalid.arguments[1]);
        refused(invalid);
        invalid = descriptor;
        invalid.arguments[0].kind = Kind::UInt64;
        refused(invalid);
        invalid.arguments[0].kind = Kind::Void;
        refused(invalid);
        invalid = descriptor;
        invalid.result = Kind::Float32;
        refused(invalid);

        auto ref = Take(scope.RegisterDescribed<Signature>(descriptor, handler));
        descriptor.arguments[0].name = "mutated";
        auto snapshot = Take(ref.CopyDescriptor());
        Require(snapshot.arguments[0].name == "count" && snapshot.arguments[1].name == "label" &&
                    snapshot.result == Kind::Float64,
                "schema fields or order changed");
        snapshot.arguments[0].name.clear();
        Require(Take(ref.CopyDescriptor()).arguments[0].name == "count",
                "snapshot changed registry");

        const auto view = [](const InvocationContext&, std::stop_token)
        {
            return Result<std::string_view>::Success("borrowed");
        };
        auto borrowed = Describe("schema.borrowed");
        borrowed.result = Kind::Utf8String;
        ExpectError(scope.RegisterDescribed<std::string_view()>(borrowed, view),
                    ErrorCode::InvalidArguments);
        auto native = Take(scope.Register<std::string_view()>(borrowed.id, view));
        ExpectError(native.CopyDescriptor(), ErrorCode::NotFound);
        ExpectError(native.CheckAvailability({}), ErrorCode::NotFound);
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        Require(Take(native.Invoke(*dispatcher, {})) == "borrowed", "legacy invocation changed");

        auto empty = Describe("schema.void");
        empty.result = Kind::Void;
        auto noResult =
            Take(scope.RegisterDescribed<void()>(empty,
                                                 [](const InvocationContext&, std::stop_token)
                                                 {
                                                     return Result<void>::Success();
                                                 }));
        Require(noResult.CheckAvailability({}).HasValue() &&
                    Take(noResult.CopyDescriptor()).result == Kind::Void,
                "argument-free void schema failed");
        const auto nativeId = Describe("schema.native");
        auto nativeRead = Take(scope.Register<std::int64_t()>(nativeId.id, Read));
        ExpectError(scope.RegisterDescribed<std::int64_t()>(nativeId, Read), ErrorCode::Conflict);
        ExpectError(nativeRead.CopyDescriptor(), ErrorCode::NotFound);
        ExpectError(ActionRef<void()>{}.CopyDescriptor(), ErrorCode::NotFound);
    }

    void Counter()
    {
        using namespace Parity::Examples;
        CounterService counter;
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto other = Take(registry.CreateScope());
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        auto descriptor = Describe(CounterIncrement);
        descriptor.description = "Increase the Counter";
        descriptor.arguments = {{"amount", Kind::Int64}};
        descriptor.risk = ActionRisk::MutateReversible;
        descriptor.schemaRevision = 3;
        unsigned validatorCalls = 0;
        unsigned availabilityCalls = 0;
        auto direct = Take(scope.RegisterDescribed<CounterMutation>(
            descriptor,
            [&](const InvocationContext&, std::stop_token, CounterValue amount)
            {
                return counter.Increment(amount);
            },
            [&](const InvocationContext&, const CounterValue& amount)
            {
                ++validatorCalls;
                return amount < 1 ? Result<void>::Failure({ErrorCode::InvalidArguments, {}, {}})
                                  : Result<void>::Success();
            },
            [&](const InvocationContext& context)
            {
                ++availabilityCalls;
                Require(context.expectedRevision == counter.Revision(),
                        "availability lost domain revision");
                return Result<void>::Success();
            },
            [&]
            {
                return Result<std::uint64_t>::Success(counter.Revision());
            }));
        ExpectError(other.Register<std::int64_t()>(descriptor.id, Read), ErrorCode::Conflict);
        auto queued = Take(registry.Find<CounterMutation>(descriptor.id));
        const auto snapshot = Take(queued.CopyDescriptor());
        Require(snapshot.schemaRevision == 3 && snapshot.id == descriptor.id &&
                    snapshot.risk == ActionRisk::MutateReversible,
                "metadata did not follow existing typed lookup");

        InvocationContext context;
        context.expectedRevision = counter.Revision();
        Require(queued.CheckAvailability(context).HasValue(), "unexpected availability error");
        ExpectError(direct.Invoke(*dispatcher, context, 0), ErrorCode::InvalidArguments);
        Require(Take(direct.Invoke(*dispatcher, context, 2)) == 2, "direct increment failed");
        context.expectedRevision = counter.Revision();
        auto ticket = Take(queued.Submit(*dispatcher, context, 3));
        auto completion = ticket.TakeFuture();
        (void)Take(dispatcher->Drain());
        Require(Take(completion.get()) == 5 && counter.Value() == 5, "queued increment failed");
        Require(validatorCalls == 3 && availabilityCalls == 3,
                "dispatcher changed its validator or availability contract");
    }

    void Availability()
    {
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto nativeRef =
            Take(scope.RegisterDescribed<std::int64_t()>(Describe("status.ready"), Read));
        ActionRef<std::int64_t()> ref;
        unsigned calls = 0;
        ref = Take(scope.RegisterDescribed<std::int64_t()>(
            Describe("status.current"), Read, {},
            [&](const InvocationContext& context) -> Result<void>
            {
                ++calls;
                ExpectError(ref.CheckAvailability(context), ErrorCode::Conflict);
                Require(nativeRef.CheckAvailability(context).HasValue(),
                        "cross-action query rejected");
                if (calls == 1)
                {
                    throw std::bad_alloc();
                }
                if (calls == 2)
                {
                    throw std::runtime_error("availability hook");
                }
                return Result<void>::Failure({ErrorCode::Unavailable, {}, {}, "paused"});
            }));
        ExpectError(ref.CheckAvailability({}), ErrorCode::Unavailable);
        ExpectError(ref.CheckAvailability({}), ErrorCode::InternalError);
        const auto failed = ref.CheckAvailability({});
        ExpectError(failed, ErrorCode::Unavailable);
        Require(failed.TryError()->Reason() == "paused" && calls == 3,
                "hook result or guard leaked");

#ifdef NDEBUG
        auto wrongThread =
            std::async(std::launch::async,
                       [ref]
                       {
                           ExpectError(ref.CopyDescriptor(), ErrorCode::Conflict);
                           ExpectError(ref.CheckAvailability({}), ErrorCode::Conflict);
                       });
        wrongThread.get();
        Require(calls == 3, "wrong thread entered the hook");
#endif
    }

    void Lifetime()
    {
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto replacementScope = Take(registry.CreateScope());
        const auto descriptor = Describe("status.replace");
        auto captured = std::make_shared<int>(9);
        std::weak_ptr<int> retired = captured;
        bool hookChecksCompleted = false;
        auto before = Take(scope.RegisterDescribed<std::int64_t()>(
            descriptor,
            [captured](const InvocationContext&, std::stop_token)
            {
                return Result<std::int64_t>::Success(*captured);
            },
            {},
            [&, captured](const InvocationContext&) -> Result<void>
            {
                Require(scope.Close().HasValue(), "scope close failed inside hook");
                ExpectError(registry.Find<std::int64_t()>(descriptor.id), ErrorCode::NotFound);
                auto replacement = descriptor;
                replacement.schemaRevision = 2;
                Require(replacementScope.RegisterDescribed<std::int64_t()>(replacement, Read)
                            .HasValue(),
                        "could not replace closed descriptor");
                Require(*captured == 9 && !retired.expired(), "active hook lost capture");
                hookChecksCompleted = true;
                throw std::runtime_error("retired hook");
            }));
        captured.reset();
        auto snapshot = Take(before.CopyDescriptor());
        ExpectError(before.CheckAvailability({}), ErrorCode::NotFound);
        Require(hookChecksCompleted, "replacement hook did not complete its checks");
        ExpectError(before.CopyDescriptor(), ErrorCode::NotFound);
        Require(retired.expired(), "retained schema snapshot pinned callbacks");
        Require(snapshot.id == descriptor.id && snapshot.schemaRevision == 1,
                "retained snapshot changed on replacement");
        auto after = Take(registry.Find<std::int64_t()>(descriptor.id));
        Require(Take(after.CopyDescriptor()).schemaRevision == 2 &&
                    after.CheckAvailability({}).HasValue(),
                "replacement did not get its own metadata or hook contract");
    }

    void Declaration()
    {
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        using Number = std::uint64_t;
        constexpr auto largest = UINT64_MAX;
        const std::array parameters{
            ActionParameter{"item", ActionNumericRange{Number{largest - 2}, Number{largest}}}};
        const ActionDeclaration declaration{"schema.read_item", "Read an item", ActionRisk::Read,
                                            parameters};
        unsigned calls = 0;
        const auto read = [&](Number item)
        {
            ++calls;
            return Result<Number>::Success(item);
        };
        auto incorrect = declaration;
        incorrect.parameters = {};
        ExpectError(RegisterAction(scope, incorrect, read), ErrorCode::InvalidArguments);
        auto action = Take(RegisterAction(scope, declaration, read));
        auto descriptor = Take(action.CopyDescriptor());
        Require(descriptor.arguments.size() == 1 && descriptor.arguments[0].kind == Kind::UInt64 &&
                    descriptor.arguments[0].range == parameters[0].range,
                "declaration lost a typed bound");
        ExpectError(RegisterAction(scope, declaration, read), ErrorCode::Conflict);
        const auto rejected = action.Invoke(*dispatcher, {}, largest - 3);
        ExpectError(rejected, ErrorCode::InvalidArguments);
        Require(rejected.GetError().Reason() == "argument_out_of_range" &&
                    rejected.GetError().Details().value_or("").starts_with("path=item ") &&
                    calls == 0,
                "constraint diagnostics or admission changed");
        Require(Take(action.Invoke(*dispatcher, {}, largest)) == largest && calls == 1,
                "largest uint64 did not survive validation");
        unsigned queueDeliveries = 0;
        auto cancellation = Take(action.SubmitWithCompletion(
            *dispatcher, {},
            [&](CommandOutcome<Number>& outcome)
            {
                if (outcome.View().TryError() &&
                    outcome.View().GetError().Reason() == "argument_out_of_range")
                {
                    ++queueDeliveries;
                }
            },
            largest - 3));
        Require(Take(dispatcher->Drain()).processed == 1 && queueDeliveries == 1 && calls == 1,
                "queued call did not use the same constraint");

        auto changed = descriptor;
        changed.arguments[0].range->minimum = Number{largest - 1};
        const auto fullHandler = [&](const InvocationContext&, std::stop_token, Number item)
        {
            return read(item);
        };
        ExpectError(scope.UpdateDescribed<Number(Number)>(changed, fullHandler),
                    ErrorCode::Conflict);
        ++changed.schemaRevision;
        auto replacement = Take(scope.UpdateDescribed<Number(Number)>(changed, fullHandler));
        ExpectError(action.Invoke(*dispatcher, {}, largest), ErrorCode::NotFound);
        ExpectError(replacement.Invoke(*dispatcher, {}, largest - 2), ErrorCode::InvalidArguments);

        auto noValue = Take(RegisterContextAction<void()>(
            scope, {"schema.clear", "Clear the fixture", ActionRisk::MutateDestructive},
            [](const InvocationContext&, std::stop_token)
            {
                return Result<void>::Success();
            }));
        Require(noValue.Invoke(*dispatcher, {}).HasValue() &&
                    Take(noValue.CopyDescriptor()).result == Kind::Void,
                "context-aware void declaration did not round trip");
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    const std::array<std::pair<std::string_view, void (*)()>, 5> tests{
        {{"schema", Schema},
         {"counter", Counter},
         {"availability", Availability},
         {"lifetime", Lifetime},
         {"declaration", Declaration}}};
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
