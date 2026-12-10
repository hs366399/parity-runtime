#include <Parity/Application/Application.h>

#include "Counter.h"
#include "Test.h"
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;

    constexpr std::string_view LocalEventId = "view.details";

    template <typename T> T Take(Result<T> result)
    {
        if (const auto* error = result.TryError())
        {
            Require(false, error->Message());
        }
        return std::move(*result.TryValue());
    }

    template <typename Signature>
    Result<ActionRef<Signature>> Find(const ActionRegistry& registry, std::string_view name)
    {
        const auto id = ActionId::Parse(name);
        if (const auto* error = id.TryError())
        {
            return Result<ActionRef<Signature>>::Failure(*error);
        }
        return registry.Find<Signature>(*id.TryValue());
    }

    bool CounterActionsPresent(const ActionRegistry& registry)
    {
        return Find<CounterMutation>(registry, CounterIncrement).HasValue() &&
               Find<CounterMutation>(registry, CounterDecrement).HasValue() &&
               Find<CounterNoArgumentAction>(registry, CounterReset).HasValue() &&
               Find<CounterNoArgumentAction>(registry, CounterQuery).HasValue();
    }

    void RequireLocalEventAbsent(const ActionRegistry& registry)
    {
        const auto action = Find<void()>(registry, LocalEventId);
        const auto* error = action.TryError();
        Require(error && error->Code() == ErrorCode::NotFound,
                "View-local callback became a registered action");
    }

    struct Probe
    {
        CounterService counter;
        ActionRegistry registry;
        int loopCreations = 0;
    };

    class CounterModule final : public ApplicationModule
    {
    public:
        explicit CounterModule(Probe& probe) : probe_(probe)
        {
        }

        Result<void> Compose(AppContext&) override
        {
            auto bound = BindCounter(probe_.registry, probe_.counter);
            if (const auto* error = bound.TryError())
            {
                return Result<void>::Failure(*error);
            }
            scope_.emplace(std::move(*bound.TryValue()));

            return Result<void>::Success();
        }

        Result<ApplicationWork> OnTick(AppContext&) override
        {
            return Result<ApplicationWork>::Success(ApplicationWork::Idle);
        }

    private:
        Probe& probe_;
        std::optional<ActionScope> scope_;
    };

    Probe* startingProbe = nullptr;
    Result<std::unique_ptr<ApplicationLoop>> RejectCustomLoop(ApplicationModule&)
    {
        ++startingProbe->loopCreations;
        return Result<std::unique_ptr<ApplicationLoop>>::Failure(
            {ErrorCode::InvalidArguments, "Headless launch attempted to create a custom loop", {}});
    }

    Result<ApplicationDefinition> MakeApplication()
    {
        ApplicationDefinition definition{{"Counter composition"},
                                         std::make_unique<CounterModule>(*startingProbe)};
        definition.createLoop = RejectCustomLoop;
        return Result<ApplicationDefinition>::Success(std::move(definition));
    }

    void ExerciseActions(Probe& probe, CommandDispatcher& dispatcher)
    {
        const auto increment = Take(Find<CounterMutation>(probe.registry, CounterIncrement));
        const auto decrement = Take(Find<CounterMutation>(probe.registry, CounterDecrement));
        const auto reset = Take(Find<CounterNoArgumentAction>(probe.registry, CounterReset));
        const auto query = Take(Find<CounterNoArgumentAction>(probe.registry, CounterQuery));
        Require(Take(increment.Invoke(dispatcher, {}, 4)) == 4 && probe.counter.Value() == 4,
                "Increment did not update the service");
        Require(Take(decrement.Invoke(dispatcher, {}, 2)) == 2 && probe.counter.Value() == 2,
                "Decrement did not update the service");
        Require(Take(query.Invoke(dispatcher, {})) == 2, "Query returned the wrong value");
        Require(Take(reset.Invoke(dispatcher, {})) == 0 && probe.counter.Value() == 0,
                "Reset did not clear the service");
    }

    void VerifyComposition()
    {
        Probe probe;
        Application app;
        startingProbe = &probe;
        const auto started = app.Start(MakeApplication, ApplicationLaunchMode::Headless);
        startingProbe = nullptr;
        Require(started.HasValue(), started.TryError() ? started.TryError()->Message() : "");
        Require(CounterActionsPresent(probe.registry), "Counter actions unavailable after Compose");

        Require(probe.loopCreations == 0, "Headless launch called the custom loop factory");
        auto dispatcher = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        ExerciseActions(probe, *dispatcher);
        RequireLocalEventAbsent(probe.registry);
        const auto query = Take(Find<CounterNoArgumentAction>(probe.registry, CounterQuery));
        const auto ticked = Take(app.Tick());
        Require(ticked == ApplicationWork::Idle && app.GetState() == ApplicationState::Running,
                "Host tick stopped the headless domain session");
        Require(CounterActionsPresent(probe.registry), "Host tick revoked domain actions");
        RequireLocalEventAbsent(probe.registry);
        Require(Take(query.Invoke(*dispatcher, {})) == 0, "Counter was not callable headlessly");

        app.Stop();
        const auto afterStop = Find<CounterNoArgumentAction>(probe.registry, CounterQuery);
        const auto stale = query.Invoke(*dispatcher, {});
        Require(app.GetState() == ApplicationState::Stopped && afterStop.TryError() &&
                    afterStop.TryError()->Code() == ErrorCode::NotFound && stale.TryError() &&
                    stale.TryError()->Code() == ErrorCode::NotFound,
                "Application teardown did not revoke Counter registration");
        Require(probe.loopCreations == 0, "Headless shutdown called the custom loop factory");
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
        const std::string_view test = argv[1];
        if (test == "headless")
        {
            VerifyComposition();
            return EXIT_SUCCESS;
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
