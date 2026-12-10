#include <Parity/Application/Application.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <string_view>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;

    enum class Failure
    {
        None,
        FactoryResult,
        FactoryException,
        MissingModule,
        ComposeResult,
        ComposeException,
        StartResult,
        StartAllocation,
    };

    enum class Event
    {
        Factory,
        Compose,
        Start,
        Stop,
        Release,
        ReleaseModule,
    };

    struct Observation
    {
        Event kind;
        std::size_t service = 0;

        bool operator==(const Observation&) const = default;
    };

    struct Fixture
    {
        void Record(Observation event) noexcept
        {
            if (count < events.size())
            {
                events[count++] = event;
            }
            else
            {
                valid = false;
            }
        }

        void Check(std::initializer_list<Observation> expected) const
        {
            Require(valid && std::ranges::equal(std::span(events).first(count), expected),
                    "Unexpected lifecycle order, state, or live dependency");
        }

        Failure failure;
        Application* application = nullptr;
        AppContext* context = nullptr;
        std::array<Observation, 12> events{};
        std::array<bool, 3> running{};
        std::size_t count = 0;
        bool valid = true;
    };

    Fixture* activeFixture = nullptr;

    bool HasError(const Result<void>& result, ErrorCode expected)
    {
        const auto* error = result.TryError();
        return error && error->Code() == expected;
    }

    class Service final : public AppService
    {
    public:
        Service(Fixture& fixture, std::size_t index) noexcept : fixture_(fixture), index_(index)
        {
        }

        ~Service() override
        {
            fixture_.Record({Event::Release, index_});
            fixture_.valid &= !fixture_.running[index_] &&
                              fixture_.application->GetState() == ApplicationState::Stopping &&
                              fixture_.context->GetConfig().name == "Lifecycle fixture";
            // A failed or unstarted service must be released before its running dependency stops.
            if (index_ > 0 && (fixture_.failure == Failure::StartResult ||
                               fixture_.failure == Failure::StartAllocation))
            {
                fixture_.valid &= fixture_.running[0];
            }
        }

        Result<void> Start(AppContext& context) override
        {
            fixture_.Record({Event::Start, index_});
            fixture_.application->Stop();
            fixture_.valid &= fixture_.application->GetState() == ApplicationState::Starting &&
                              (&context == fixture_.context) &&
                              HasError(context.AddService(nullptr), ErrorCode::Conflict) &&
                              (index_ == 0 || fixture_.running[index_ - 1]);
            if (index_ == 1 && fixture_.failure == Failure::StartResult)
            {
                return Result<void>::Failure(
                    {ErrorCode::IoError, "Service start failed", "detail"});
            }
            if (index_ == 1 && fixture_.failure == Failure::StartAllocation)
            {
                throw std::bad_alloc();
            }
            fixture_.running[index_] = true;
            return Result<void>::Success();
        }

        void Stop() noexcept override
        {
            fixture_.Record({Event::Stop, index_});
            fixture_.application->Stop();
            fixture_.valid &=
                fixture_.running[index_] &&
                fixture_.application->GetState() == ApplicationState::Stopping &&
                HasError(fixture_.context->AddService(nullptr), ErrorCode::Conflict) &&
                (index_ == 0 || fixture_.running[index_ - 1]);
            fixture_.running[index_] = false;
        }

    private:
        Fixture& fixture_;
        std::size_t index_;
    };

    class ModuleFixture final : public ApplicationModule
    {
    public:
        explicit ModuleFixture(Fixture& fixture) noexcept : fixture_(fixture)
        {
        }

        ~ModuleFixture() override
        {
            fixture_.Record({Event::ReleaseModule});
            fixture_.valid &= fixture_.application->GetState() == ApplicationState::Stopping &&
                              fixture_.context &&
                              fixture_.context->GetConfig().name == "Lifecycle fixture" &&
                              std::ranges::none_of(fixture_.running,
                                                   [](bool running)
                                                   {
                                                       return running;
                                                   });
        }

        Result<void> Compose(AppContext& context) override
        {
            fixture_.Record({Event::Compose});
            fixture_.context = &context;
            fixture_.valid &= fixture_.application->GetState() == ApplicationState::Starting &&
                              context.GetConfig().name == "Lifecycle fixture" &&
                              HasError(context.AddService(nullptr), ErrorCode::InvalidArguments);
            for (std::size_t index = 0; index < fixture_.running.size(); ++index)
            {
                auto added = context.AddService(std::make_unique<Service>(fixture_, index));
                if (!added.HasValue())
                {
                    return added;
                }
            }
            if (fixture_.failure == Failure::ComposeException)
            {
                throw std::runtime_error("Application module fixture threw");
            }
            if (fixture_.failure == Failure::ComposeResult)
            {
                return Result<void>::Failure(
                    {ErrorCode::PermissionDenied, "Composition refused", {}});
            }
            return Result<void>::Success();
        }

    private:
        Fixture& fixture_;
    };

    Result<ApplicationDefinition> MakeDefinition()
    {
        auto& fixture = *activeFixture;
        fixture.Record({Event::Factory});
        fixture.valid &= fixture.application->GetState() == ApplicationState::Starting &&
                         HasError(fixture.application->Start(nullptr), ErrorCode::Conflict);
        switch (fixture.failure)
        {
        case Failure::FactoryException:
            throw std::runtime_error("Factory fixture threw");
        case Failure::FactoryResult:
            return Result<ApplicationDefinition>::Failure(
                {ErrorCode::NotFound, "Application module unavailable", {}});
        case Failure::MissingModule:
            return Result<ApplicationDefinition>::Success(
                ApplicationDefinition{{"Missing module"}, nullptr});
        default:
            return Result<ApplicationDefinition>::Success(ApplicationDefinition{
                {"Lifecycle fixture"}, std::make_unique<ModuleFixture>(fixture)});
        }
    }

    Result<void> Begin(Fixture& fixture, Application& application)
    {
        fixture.application = &application;
        activeFixture = &fixture;
        auto started = application.Start(MakeDefinition);
        activeFixture = nullptr;
        return started;
    }

    void CheckFailure(Application& application, const Result<void>& result, ErrorCode expected)
    {
        Require(HasError(result, expected) && application.GetState() == ApplicationState::Failed,
                "A failed startup must preserve its error and enter Failed");
        application.Stop();
        Require(application.GetState() == ApplicationState::Failed &&
                    HasError(application.Start(nullptr), ErrorCode::Conflict),
                "A failed session must stay terminal");
    }

    void CheckStoppedTrace(const Fixture& fixture)
    {
        fixture.Check({{Event::Factory},
                       {Event::Compose},
                       {Event::Start, 0},
                       {Event::Start, 1},
                       {Event::Start, 2},
                       {Event::Stop, 2},
                       {Event::Release, 2},
                       {Event::Stop, 1},
                       {Event::Release, 1},
                       {Event::Stop, 0},
                       {Event::Release, 0},
                       {Event::ReleaseModule}});
    }

    void VerifySuccess()
    {
        Fixture fixture{Failure::None};
        Application application;
        application.Stop();
        Require(application.GetState() == ApplicationState::Ready, "Stop must preserve Ready");
        Require(Begin(fixture, application).HasValue() &&
                    application.GetState() == ApplicationState::Running,
                "A successful startup must enter Running");
        Require(HasError(application.Start(nullptr), ErrorCode::Conflict) &&
                    HasError(fixture.context->AddService(nullptr), ErrorCode::Conflict),
                "A running session must reject another start and service registration");
        application.Stop();
        application.Stop();
        Require(application.GetState() == ApplicationState::Stopped &&
                    HasError(application.Start(nullptr), ErrorCode::Conflict),
                "A stopped session must stay terminal");
        CheckStoppedTrace(fixture);
    }

    void VerifyScopeExit()
    {
        Fixture fixture{Failure::None};
        {
            Application application;
            Require(Begin(fixture, application).HasValue(), "The scope-exit fixture must start");
        }
        CheckStoppedTrace(fixture);
    }

    void VerifyStartupFailure()
    {
        for (const auto mode : {Failure::StartResult, Failure::StartAllocation})
        {
            Fixture fixture{mode};
            Application application;
            const auto started = Begin(fixture, application);
            CheckFailure(application, started,
                         mode == Failure::StartResult ? ErrorCode::IoError
                                                      : ErrorCode::Unavailable);
            if (mode == Failure::StartResult)
            {
                const auto* error = started.TryError();
                Require(error->Message() == "Service start failed" && error->Details() == "detail",
                        "The service error's message and details must survive rollback");
            }
            fixture.Check({{Event::Factory},
                           {Event::Compose},
                           {Event::Start, 0},
                           {Event::Start, 1},
                           {Event::Release, 2},
                           {Event::Release, 1},
                           {Event::Stop, 0},
                           {Event::Release, 0},
                           {Event::ReleaseModule}});
        }
    }

    void VerifyCompositionFailure()
    {
        for (const auto mode : {Failure::ComposeResult, Failure::ComposeException})
        {
            Fixture fixture{mode};
            Application application;
            const auto started = Begin(fixture, application);
            CheckFailure(application, started,
                         mode == Failure::ComposeResult ? ErrorCode::PermissionDenied
                                                        : ErrorCode::InternalError);
            fixture.Check({{Event::Factory},
                           {Event::Compose},
                           {Event::Release, 2},
                           {Event::Release, 1},
                           {Event::Release, 0},
                           {Event::ReleaseModule}});
        }
    }

    void VerifyFactoryFailure()
    {
        for (const auto mode :
             {Failure::FactoryResult, Failure::FactoryException, Failure::MissingModule})
        {
            Fixture fixture{mode};
            Application application;
            const auto started = Begin(fixture, application);
            auto expected = ErrorCode::InvalidArguments;
            if (mode == Failure::FactoryResult)
            {
                expected = ErrorCode::NotFound;
            }
            else if (mode == Failure::FactoryException)
            {
                expected = ErrorCode::InternalError;
            }
            CheckFailure(application, started, expected);
            fixture.Check({{Event::Factory}});
        }
    }

    void VerifyInvalidFactory()
    {
        Application application;
        CheckFailure(application, application.Start(nullptr), ErrorCode::InvalidArguments);
    }

    void VerifyRunOnce()
    {
        for (const bool preCancelled : {false, true})
        {
            Fixture fixture{Failure::None};
            Application application;
            Require(Begin(fixture, application).HasValue(), "One-shot fixture failed to start");
            std::stop_source stop;
            if (preCancelled)
            {
                stop.request_stop();
            }
            bool invoked = false;
            const auto outcome = application.RunOnce(
                [&](ApplicationModule&, std::stop_token token)
                {
                    invoked = true;
                    Require(std::ranges::all_of(fixture.running,
                                                [](bool running)
                                                {
                                                    return running;
                                                }),
                            "One-shot work started before services were ready");
                    application.Stop();
                    stop.request_stop();
                    Require(token.stop_requested() &&
                                application.GetState() == ApplicationState::Running,
                            "Stop tore down services during the one-shot callback");
                    return Result<void>::Success();
                },
                stop.get_token());
            if (preCancelled)
            {
                Require(!invoked && HasError(outcome, ErrorCode::Cancelled),
                        "A pre-cancelled one-shot callback ran");
            }
            else
            {
                Require(invoked && outcome.HasValue() &&
                            application.GetState() == ApplicationState::Stopped,
                        "Late stop changed the completed outcome");
            }
            CheckStoppedTrace(fixture);
            Require(HasError(application.RunOnce({}), ErrorCode::Conflict),
                    "A terminal application repeated its one-shot operation");
        }
    }

    struct TestCase
    {
        std::string_view name;
        void (*run)();
    };

    constexpr std::array cases{
        TestCase{"success", VerifySuccess},
        TestCase{"scope_exit", VerifyScopeExit},
        TestCase{"startup_failure", VerifyStartupFailure},
        TestCase{"composition_failure", VerifyCompositionFailure},
        TestCase{"factory_failure", VerifyFactoryFailure},
        TestCase{"invalid_factory", VerifyInvalidFactory},
        TestCase{"run_once", VerifyRunOnce},
    };
} // namespace

int main(int argc, char* argv[])
{
    if (argc != 2)
    {
        std::cerr << "Usage: parity_application_tests <case>\n";
        return EXIT_FAILURE;
    }
    const std::string_view name = argv[1];
    const auto test = std::ranges::find(cases, name, &TestCase::name);
    if (test == cases.end())
    {
        std::cerr << "Unknown application test: " << name << '\n';
        return EXIT_FAILURE;
    }
    try
    {
        test->run();
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << name << ": " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
