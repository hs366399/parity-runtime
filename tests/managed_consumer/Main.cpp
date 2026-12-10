#include <Parity/Application/ManagedApplication.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <utility>

namespace
{
    using namespace Parity;
    using Amount = std::int64_t;
    using AddSignature = Amount(Amount);

    constexpr ActionDefinition<AddSignature> add{
        "consumer.add",
        "Add a small positive number",
        ActionRisk::MutateReversible,
        {ActionParameter{"amount", ActionNumericRange{Amount{1}, Amount{8}}}}};

    class Consumer final : public ManagedApplicationModule
    {
    public:
        Consumer() : ManagedApplicationModule({ActionPolicy{}, std::nullopt})
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
            return context.BindActions(*this, MakeActionBindings(BindAction(add, &Consumer::Add)));
        }

        Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
        {
            using Outcome = Result<ApplicationWork>;
            auto& registry = context.Actions()->Registry();
            auto principal = registry.Authority()->Issue("consumer", {.mutateReversible = true});
            if (!principal)
            {
                return Outcome::Failure(principal.GetError());
            }
            const auto id = ActionId::Parse("consumer.add");
            if (!id)
            {
                return Outcome::Failure(id.GetError());
            }
            const auto action = registry.Find<AddSignature>(*id);
            if (!action)
            {
                return Outcome::Failure(action.GetError());
            }
            InvocationContext invocation{
                "consumer.add.invalid",          InvocationOrigin::Human, {}, {}, {},
                std::move(principal).TakeValue()};
            const auto invalid = action->Invoke(*context.Commands(), invocation, 0);
            if (invalid || invalid.GetError().Code() != ErrorCode::InvalidArguments || total_ != 2)
            {
                return Outcome::Failure(
                    {ErrorCode::InternalError, "Invalid action changed the counter", {}});
            }
            invocation.invocationId = "consumer.add.valid";
            const auto valid = action->Invoke(*context.Commands(), invocation, 3);
            if (!valid || *valid != 5 || total_ != 5)
            {
                return Outcome::Failure(
                    {ErrorCode::InternalError, "Action did not update the counter", {}});
            }
            return Outcome::Success(ApplicationWork::Stop);
        }

        Result<Amount> Add(Amount amount)
        {
            total_ += amount;
            return Result<Amount>::Success(total_);
        }

        Amount total_ = 2;
    };

    Result<ApplicationDefinition> Create()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Managed Counter consumer"}, std::make_unique<Consumer>()});
    }
} // namespace

int main()
{
    const auto result = RunApplication(Create, ApplicationLaunchMode::Headless, {});
    if (!result)
    {
        std::cerr << result.GetError().Message() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
