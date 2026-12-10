#include <Parity/Application/EntryPoint.h>
#include <Parity/Application/ManagedApplication.h>

#include <memory>

namespace Parity
{
    namespace
    {
        constexpr ActionDefinition<void()> check{"sdk.check", "Check managed SDK linkage",
                                                 ActionRisk::Read};

        class Module final : public ManagedApplicationModule
        {
        public:
            Module() : ManagedApplicationModule({.actions = ActionPolicy{}})
            {
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                return context.BindActions(*this,
                                           MakeActionBindings(BindAction(check, &Module::Check)));
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
            {
                auto& registry = context.Actions()->Registry();
                auto principal = registry.Authority()->Issue("sdk_test", {.read = true});
                if (!principal)
                {
                    return Result<ApplicationWork>::Failure(principal.GetError());
                }
                const auto id = ActionId::Parse("sdk.check").TakeValue();
                const auto action = registry.Find<void()>(id);
                if (!action)
                {
                    return Result<ApplicationWork>::Failure(action.GetError());
                }
                const auto invoked =
                    action->Invoke(*context.Commands(), {"sdk.check",
                                                         InvocationOrigin::Programmatic,
                                                         {},
                                                         {},
                                                         {},
                                                         std::move(principal).TakeValue()});
                if (!invoked)
                {
                    return Result<ApplicationWork>::Failure(invoked.GetError());
                }
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }

            Result<void> Check() const
            {
                return Result<void>::Success();
            }
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity managed SDK smoke"}, std::make_unique<Module>()});
    }
} // namespace Parity
