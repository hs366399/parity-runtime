#include <Parity/Application/ManagedApplication.h>

#include "Test.h"
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;

    constexpr ActionDefinition<void()> actionDefinition{
        "managed.record", "Record a managed operation", ActionRisk::Read};
    constexpr auto actions = MakeActionBindings(BindAction(actionDefinition,
                                                           []
                                                           {
                                                               return Result<void>::Success();
                                                           }));
    const auto actionId = ActionId::Parse("managed.record").TakeValue();

    enum class Failure
    {
        None,
        Compose,
        Throw,
        Start,
        Binding
    };

    struct Probe
    {
        bool actionsEnabled = true;
        bool stateEnabled = true;
        Failure failure = Failure::None;
        int executed = 0;
        int ticks = 0;
        int stopped = 0;
        int released = 0;
        bool retiredBeforeServices = true;
        std::future<Result<void>> pending{};
        std::size_t preload = CommandDispatcher::DefaultDrainBudget + 1;
        bool submitInTick = false;
        Application* stopApp = nullptr;
        std::stop_source* stopToken = nullptr;
    };

    Result<void> DoNothing(const InvocationContext&, std::stop_token)
    {
        return Result<void>::Success();
    }

    class DomainService final : public AppService
    {
    public:
        DomainService(Probe& probe, CommandDispatcher& commands, const ActionRegistry& registry,
                      bool failStart)
            : probe_(probe), commands_(commands), registry_(registry), failStart_(failStart)
        {
        }

        ~DomainService() override
        {
            ++probe_.released;
            CheckRetired();
        }

        Result<void> Start(AppContext&) override
        {
            return failStart_ ? Result<void>::Failure(Error::Builtin(ErrorCode::PermissionDenied))
                              : Result<void>::Success();
        }

        void Stop() noexcept override
        {
            ++probe_.stopped;
            CheckRetired();
        }

    private:
        void CheckRetired() noexcept
        {
            using namespace std::chrono_literals;
            probe_.retiredBeforeServices &=
                !registry_.Find<void()>(actionId) && !commands_.Submit<void>({}, DoNothing) &&
                probe_.pending.valid() && probe_.pending.wait_for(0s) == std::future_status::ready;
        }

        Probe& probe_;
        CommandDispatcher& commands_;
        const ActionRegistry& registry_;
        bool failStart_;
    };

    class TestModule final : public ManagedApplicationModule
    {
    public:
        explicit TestModule(Probe& probe)
            : ManagedApplicationModule(
                  {probe.actionsEnabled ? std::optional{ActionPolicy{}} : std::nullopt,
                   probe.stateEnabled ? std::optional{StateDomainLimits{}} : std::nullopt}),
              probe_(probe)
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
            Require((context.State() != nullptr) == probe_.stateEnabled, "State opt-in differs");
            Require((context.Actions() != nullptr) == probe_.actionsEnabled,
                    "Actions opt-in differs");
            Require((context.Commands() != nullptr) == probe_.actionsEnabled,
                    "Dispatcher opt-in differs");
            if (!probe_.actionsEnabled)
            {
                return Result<void>::Success();
            }

            Require(context.BindActions(probe_, actions).HasValue(), "action binding failed");
            auto& commands = *context.Commands();
            auto& registry = context.Actions()->Registry();
            auto add = context.App().AddService(
                std::make_unique<DomainService>(probe_, commands, registry, false));
            Require(add.HasValue(), "first dependent service registration failed");
            if (probe_.failure == Failure::Start)
            {
                const auto failing = context.App().AddService(
                    std::make_unique<DomainService>(probe_, commands, registry, true));
                Require(failing.HasValue(), "second dependent service registration failed");
            }

            // Submit on a worker through the headless App wake hook.
            auto submitted =
                std::async(std::launch::async,
                           [this, &commands]
                           {
                               for (std::size_t i = 0; i < probe_.preload; ++i)
                               {
                                   auto ticket = commands.Submit<void>(
                                       {},
                                       [this](const InvocationContext&, std::stop_token)
                                       {
                                           ++probe_.executed;
                                           if (probe_.stopApp)
                                           {
                                               probe_.stopApp->Stop();
                                           }
                                           if (probe_.stopToken)
                                           {
                                               probe_.stopToken->request_stop();
                                           }
                                           return Result<void>::Success();
                                       });
                                   Require(ticket.HasValue(), "worker submission failed");
                                   probe_.pending = ticket->TakeFuture();
                               }
                           });
            submitted.get();
            if (probe_.failure == Failure::Binding)
            {
                (void)context.BindActions(probe_, actions);
            }
            if (probe_.failure == Failure::Compose)
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::PermissionDenied));
            }
            if (probe_.failure == Failure::Throw)
            {
                throw std::runtime_error("composition fault");
            }
            return Result<void>::Success();
        }

        Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
        {
            ++probe_.ticks;
            Require(!context.BindActions(probe_, actions), "bind accepted outside composition");
            if (probe_.submitInTick && probe_.ticks == 1)
            {
                auto ticket = context.Commands()->Submit<void>({}, DoNothing);
                Require(ticket.HasValue(), "submission during tick failed");
                probe_.pending = ticket->TakeFuture();
            }
            return Result<ApplicationWork>::Success(probe_.ticks == 1 ? ApplicationWork::Idle
                                                                      : ApplicationWork::Stop);
        }

        Probe& probe_;
    };

    Probe* activeProbe = nullptr;

    Result<ApplicationDefinition> Create()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Managed fixture"}, std::make_unique<TestModule>(*activeProbe)});
    }

    Result<void> Start(Application& app, Probe& probe)
    {
        activeProbe = &probe;
        auto started = app.Start(Create);
        activeProbe = nullptr;
        return started;
    }

    void VerifyHost()
    {
        Probe first;
        Probe second{.stateEnabled = false};
        Application left;
        Application right;
        Require(Start(left, first).HasValue() && Start(right, second).HasValue(),
                "independent sessions did not start");
        const auto firstTurn = left.Tick();
        Require(firstTurn && *firstTurn == ApplicationWork::WorkRemaining && first.executed == 64 &&
                    second.executed == 0,
                "first tick did not respect command budget and session ownership");
        const auto secondTurn = left.Tick();
        Require(secondTurn && *secondTurn == ApplicationWork::Stop && first.executed == 65,
                "second tick did not preserve the module's stop outcome");
        Require(first.stopped == 1 && first.released == 1 && first.retiredBeforeServices &&
                    first.pending.get().HasValue(),
                "normal retirement did not precede service shutdown");

        right.Stop();
        Require(second.stopped == 1 && second.released == 1 && second.retiredBeforeServices &&
                    !second.pending.get() && second.executed == 0,
                "explicit stop failed to close admission and settle pending work");

        for (const bool withState : {false, true})
        {
            Probe disabled{.actionsEnabled = false, .stateEnabled = withState};
            Application idle;
            Require(Start(idle, disabled).HasValue(), "optional facilities prevented startup");
            const auto outcome = idle.Tick();
            Require(outcome && *outcome == ApplicationWork::Idle && !idle.NextDeadline(),
                    "idle host reported spurious managed work or deadline");
        }
    }

    void VerifyRollback()
    {
        for (const auto failure :
             {Failure::Compose, Failure::Throw, Failure::Binding, Failure::Start})
        {
            Probe probe{.failure = failure};
            Application app;
            const auto started = Start(app, probe);
            Require(!started && app.GetState() == ApplicationState::Failed,
                    "failed startup published a session");
            Require(probe.stopped == (failure == Failure::Start ? 1 : 0) &&
                        probe.released == (failure == Failure::Start ? 2 : 1) &&
                        probe.retiredBeforeServices && probe.executed == 0 && !probe.pending.get(),
                    "startup unwind did not retire before services");
            if (failure == Failure::Binding)
            {
                Require(started.GetError().Code() == ErrorCode::Conflict,
                        "ignored binding error did not fail composition");
            }
        }
    }

    void VerifyStopAndNewWork()
    {
        {
            Probe probe{.preload = 0, .submitInTick = true};
            Application app;
            Require(Start(app, probe).HasValue(), "session did not start");
            const auto first = app.Tick();
            Require(first && *first == ApplicationWork::WorkRemaining,
                    "work submitted during TickManaged appeared idle");
            const auto second = app.Tick();
            Require(second && *second == ApplicationWork::Stop && probe.pending.get().HasValue(),
                    "work submitted during TickManaged was not delivered");
        }
        for (bool byToken : {false, true})
        {
            std::stop_source stop;
            Probe probe{.preload = 2};
            Application app;
            probe.stopApp = byToken ? nullptr : &app;
            probe.stopToken = byToken ? &stop : nullptr;
            Require(Start(app, probe).HasValue(), "session did not start");
            if (byToken)
            {
                Require(app.Run(stop.get_token()).HasValue(), "token-driven Run failed");
            }
            else
            {
                const auto outcome = app.Tick();
                Require(outcome && *outcome == ApplicationWork::Stop, "host stop was lost");
            }
            Require(app.GetState() == ApplicationState::Stopped && probe.executed == 1 &&
                        probe.ticks == 0 && probe.retiredBeforeServices && !probe.pending.get(),
                    "stop did not end delivery at the first command boundary");
        }
    }

    enum class PublicationExit
    {
        SecondTurn,
        ObserverStop,
        CallbackError
    };

    struct PublicationProbe
    {
        Application& application;
        PublicationExit exit;
        std::string order{};
        SchedulingTime due{};
        int pumps = 0;
        int managedTurns = 0;
        int firstValue = 0;
        bool observerSubmitted = false;
    };

    class ReadyLoop final : public ApplicationLoop
    {
    public:
        explicit ReadyLoop(PublicationProbe& probe) : probe_(probe)
        {
        }

        Result<void> Pump() override
        {
            ++probe_.pumps;
            return Result<void>::Success();
        }

        Result<void> Wait(std::optional<SchedulingTime>) override
        {
            return Result<void>::Failure({ErrorCode::InternalError, "Unexpected idle wait", {}});
        }

        Result<ApplicationWork> DispatchReady(const bool&) override
        {
            probe_.order += 'r';
            return Result<ApplicationWork>::Success(ApplicationWork::Idle);
        }

        Result<void> Wake() override
        {
            return Result<void>::Success();
        }

    private:
        PublicationProbe& probe_;
    };

    class PublicationModule final : public ManagedApplicationModule
    {
    public:
        explicit PublicationModule(PublicationProbe& probe)
            : ManagedApplicationModule({ActionPolicy{}, StateDomainLimits{}}), probe_(probe)
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
            first_.emplace(context.State()->CreateProperty(0).TakeValue());
            second_.emplace(context.State()->CreateProperty(0).TakeValue());
            commands_ = context.Commands();
            firstObserver_ = first_->ReadOnly()
                                 .Subscribe(
                                     [this](const auto& update)
                                     {
                                         probe_.order += 'a';
                                         probe_.firstValue = update.Value();
                                         if (probe_.exit == PublicationExit::ObserverStop)
                                         {
                                             probe_.application.Stop();
                                             return;
                                         }
                                         const auto submitted = commands_->Submit<void>(
                                             {},
                                             [this](const InvocationContext&, std::stop_token)
                                             {
                                                 probe_.order += 'j';
                                                 return Result<void>::Success();
                                             });
                                         probe_.observerSubmitted = submitted.HasValue();
                                     })
                                 .TakeValue();
            samePropertyObserver_ = first_->ReadOnly()
                                        .Subscribe(
                                            [this](const auto&)
                                            {
                                                probe_.order += 'b';
                                            })
                                        .TakeValue();
            secondObserver_ = second_->ReadOnly()
                                  .Subscribe(
                                      [this](const auto&)
                                      {
                                          probe_.order += 'd';
                                      })
                                  .TakeValue();
            probe_.due = context.App().Now();
            const auto timer = context.App().ScheduleAt(probe_.due,
                                                        [this]
                                                        {
                                                            probe_.order += 't';
                                                            return Result<void>::Success();
                                                        });
            Require(timer.HasValue(), "failed to schedule owner timer");
            const auto command = commands_->Submit<void>(
                {},
                [this](const InvocationContext&, std::stop_token)
                {
                    probe_.order += 'c';
                    return first_->Set(1)
                               ? Result<void>::Success()
                               : Result<void>::Failure(Error::Builtin(ErrorCode::InternalError));
                });
            Require(command.HasValue(), "failed to schedule owner command");
            return Result<void>::Success();
        }

        Result<ApplicationWork> TickManaged(ManagedAppContext&) override
        {
            probe_.order += 'm';
            if (++probe_.managedTurns == 2)
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
            Require(first_->Set(2).HasValue() && second_->Set(1).HasValue(),
                    "managed state edits failed");
            if (probe_.exit == PublicationExit::CallbackError)
            {
                probe_.application.Stop();
                return Result<ApplicationWork>::Failure(Error::Builtin(ErrorCode::IoError));
            }
            return Result<ApplicationWork>::Success(ApplicationWork::Idle);
        }

        PublicationProbe& probe_;
        CommandDispatcher* commands_ = nullptr;
        std::optional<Property<int>> first_;
        std::optional<Property<int>> second_;
        Connection firstObserver_;
        Connection samePropertyObserver_;
        Connection secondObserver_;
    };

    PublicationProbe* publicationProbe = nullptr;

    Result<ApplicationDefinition> CreatePublication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Managed publication fixture"},
                                  std::make_unique<PublicationModule>(*publicationProbe),
                                  std::make_unique<ReadyLoop>(*publicationProbe)});
    }

    void VerifyPublication()
    {
        for (const bool blocking : {false, true})
        {
            Application application;
            PublicationProbe probe{application, PublicationExit::SecondTurn};
            publicationProbe = &probe;
            Require(application.Start(CreatePublication).HasValue(), "publication session failed");
            Require(application.NextDeadline() == probe.due, "host deadline differs");
            if (blocking)
            {
                Require(application.Run().HasValue(), "blocking run failed");
            }
            else
            {
                const auto first = application.Tick();
                Require(first && *first == ApplicationWork::WorkRemaining &&
                            !application.NextDeadline(),
                        "observer submission or timer retirement was lost");
                const auto second = application.Tick();
                Require(second && *second == ApplicationWork::Stop, "host tick did not stop");
            }
            Require(probe.order == "rtcmabdrjm" && probe.firstValue == 2 &&
                        probe.observerSubmitted && probe.pumps == (blocking ? 2 : 0),
                    "turn phases, publication coalescing or host behavior differ");
        }
        for (const auto exit : {PublicationExit::ObserverStop, PublicationExit::CallbackError})
        {
            Application application;
            PublicationProbe probe{application, exit};
            publicationProbe = &probe;
            Require(application.Start(CreatePublication).HasValue(), "publication session failed");
            const auto result = application.Tick();
            if (exit == PublicationExit::ObserverStop)
            {
                Require(result && *result == ApplicationWork::Stop && probe.order == "rtcmab",
                        "stop should finish the current property and suppress the next property");
            }
            else
            {
                Require(!result && result.GetError().Code() == ErrorCode::IoError &&
                            probe.order == "rtcm",
                        "failed managed callback lost its error or published state");
            }
        }
        publicationProbe = nullptr;
    }
} // namespace

int main(int argc, char** argv)
{
    const auto name = argc == 2 ? std::string_view{argv[1]} : std::string_view{};
    try
    {
        if (name == "host")
        {
            VerifyHost();
        }
        else if (name == "rollback")
        {
            VerifyRollback();
        }
        else if (name == "stop_and_new_work")
        {
            VerifyStopAndNewWork();
        }
        else if (name == "publication")
        {
            VerifyPublication();
        }
        else
        {
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << name << ": " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
