#include <Parity/Application/EntryPoint.h>
#include <Parity/Application/ManagedApplication.h>

#include "CounterActions.h"
#include <future>
#include <iostream>
#include <memory>
#include <utility>

namespace Parity
{
    namespace
    {
        using namespace Examples;

        class CounterModule final : public ManagedApplicationModule
        {
        public:
            CounterModule() : ManagedApplicationModule({ActionPolicy{}, std::nullopt})
            {
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                const auto bound = context.BindActions(counter_, CounterActionDetails::bindings);
                if (!bound)
                {
                    return bound;
                }

                auto& registry = context.Actions()->Registry();
                auto* authority = registry.Authority();
                auto owner = authority->Issue("owner", {.mutateReversible = true});
                if (const auto* error = owner.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                auto worker = authority->Issue("worker", {.mutateReversible = true});
                if (const auto* error = worker.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                const auto id = ActionId::Parse(CounterIncrement);
                if (const auto* error = id.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                const auto increment = registry.Find<CounterMutation>(*id);
                if (const auto* error = increment.TryError())
                {
                    return Result<void>::Failure(*error);
                }

                auto& commands = *context.Commands();
                const auto direct = increment->Invoke(commands,
                                                      {"counter.owner",
                                                       InvocationOrigin::Human,
                                                       {},
                                                       {},
                                                       {},
                                                       std::move(owner).TakeValue()},
                                                      4);
                if (const auto* error = direct.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                direct_ = *direct;

                auto submitted =
                    std::async(std::launch::async,
                               [&commands, action = *increment,
                                principal = std::move(worker).TakeValue()]() mutable
                               {
                                   return action.Submit(commands,
                                                        {"counter.worker",
                                                         InvocationOrigin::Programmatic,
                                                         {},
                                                         {},
                                                         {},
                                                         std::move(principal)},
                                                        3);
                               })
                        .get();
                if (const auto* error = submitted.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                queued_ = submitted->TakeFuture();
                return Result<void>::Success();
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext&) override
            {
                auto queued = queued_.get();
                if (const auto* error = queued.TryError())
                {
                    return Result<ApplicationWork>::Failure(*error);
                }
                if (direct_ != 4 || *queued != 7 || counter_.Value() != *queued)
                {
                    return Result<ApplicationWork>::Failure(
                        {ErrorCode::InternalError, "Unexpected Counter value", {}});
                }
                std::cout << "Direct increment returned " << direct_ << '\n'
                          << "Queued increment returned " << *queued << '\n'
                          << "Counter value is " << counter_.Value() << '\n';
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }

            CounterService counter_;
            CounterValue direct_ = 0;
            std::future<Result<CounterValue>> queued_;
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity Counter"}, std::make_unique<CounterModule>()});
    }
} // namespace Parity
