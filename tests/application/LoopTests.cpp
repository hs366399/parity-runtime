#include <Parity/Runtime.h>

#include "LoopFixture.h"
#include <cstdlib>
#include <exception>
#include <iostream>
#include <semaphore>
#include <stop_token>
#include <thread>
#include <vector>

namespace
{
    using namespace Parity;
    using namespace Parity::Testing::ApplicationLoopFixture;
    using Parity::Testing::Require;

    Probe* activeProbe = nullptr;

    Result<ApplicationDefinition> MakeApplication()
    {
        return Result<ApplicationDefinition>::Success(ApplicationDefinition{
            {"Headless loop fixture"}, std::make_unique<TestModule>(*activeProbe)});
    }

    void Start(Application& application, Probe& probe)
    {
        activeProbe = &probe;
        const auto started = application.Start(MakeApplication);
        activeProbe = nullptr;
        Require(started.HasValue(), "Fixture startup failed");
    }

    void VerifyHeadlessRun(bool workerWake)
    {
        Probe probe;
        Application application;
        std::binary_semaphore workerReady(0);
        std::binary_semaphore secondTick(0);
        bool woke = false;
        bool tickedBeforeWake = false;
        std::jthread worker;
        probe.onTick = [&](AppContext& context)
        {
            Require(!context.GetLoop(), "Headless run must have no loop adapter");
            if (probe.ticks == 1)
            {
                if (workerWake)
                {
                    worker = std::jthread(
                        [&]
                        {
                            workerReady.release();
                            tickedBeforeWake = secondTick.try_acquire_for(100ms);
                            woke = context.Wake().HasValue();
                        });
                    workerReady.acquire();
                }
                else
                {
                    Require(context.Wake().HasValue() && context.Wake().HasValue(),
                            "Early headless wakes failed");
                    woke = true;
                }
                return Work::Success(ApplicationWork::Idle);
            }
            if (worker.joinable())
            {
                secondTick.release();
                worker.join();
            }
            Require(woke && !tickedBeforeWake, "The second tick must follow a successful wake");
            return Work::Success(ApplicationWork::Stop);
        };
        Start(application, probe);
        Require(application.Run().HasValue() && probe.ticks == 2 && probe.Cleanup() == "BbAam",
                "Headless loop must stop after the wake and reverse cleanup");
    }

    void VerifyStopToken()
    {
        for (const bool requestedBeforeRun : {true, false})
        {
            Probe probe;
            Application application;
            std::stop_source stop;
            if (requestedBeforeRun)
            {
                stop.request_stop();
            }
            probe.onTick = [&](AppContext&)
            {
                stop.request_stop();
                return Work::Success(ApplicationWork::Idle);
            };
            Start(application, probe);
            Require(application.Run(stop.get_token()).HasValue() &&
                        application.GetState() == ApplicationState::Stopped &&
                        probe.ticks == (requestedBeforeRun ? 0U : 1U) && probe.Cleanup() == "BbAam",
                    "A stop requested before or during a tick must skip waiting and clean up");
        }
    }

    SchedulingTime fakeNow;

    SchedulingTime ReadFakeTime() noexcept
    {
        return fakeNow;
    }

    void VerifyTimers()
    {
        fakeNow = SchedulingTime{};
        Probe probe;
        AppContext* context = nullptr;
        probe.onCompose = [&](AppContext& composing)
        {
            context = &composing;
        };
        Application application(&ReadFakeTime);
        Start(application, probe);
        std::vector<int> fired;
        const auto due = fakeNow + 10ms;
        const auto canceled = context->ScheduleAt(fakeNow + 2ms,
                                                  [&]
                                                  {
                                                      fired.push_back(-1);
                                                      return Result<void>::Success();
                                                  });
        Require(canceled && application.NextDeadline() == fakeNow + 2ms,
                "first timer was not exposed to host");
        for (int i = 0; i < 70; ++i)
        {
            Require(context
                        ->ScheduleAt(due,
                                     [&, i]
                                     {
                                         fired.push_back(i);
                                         return Result<void>::Success();
                                     })
                        .HasValue(),
                    "could not schedule timer fixture");
        }
        const auto removed = context->CancelTimer(canceled.Value());
        const auto removedAgain = context->CancelTimer(canceled.Value());
        Require(removed.Value() && !removedAgain.Value() && application.NextDeadline() == due,
                "canceling the first timer did not update the next deadline");
        CheckWork(application.Tick(), ApplicationWork::Idle);
        Require(fired.empty(), "timer ran ahead of its deadline");
        fakeNow = due;
        CheckWork(application.Tick(), ApplicationWork::WorkRemaining);
        Require(fired.size() == 64 && probe.ticks == 2, "timer batch starved ordinary work");
        CheckWork(application.Tick(), ApplicationWork::Idle);
        Require(fired.size() == 70 && !application.NextDeadline(),
                "host tick did not drain timers without blocking or pumping");
        for (std::size_t i = 0; i < fired.size(); ++i)
        {
            Require(fired[i] == static_cast<int>(i), "equal-time timers lost registration order");
        }
        application.Stop();

        Probe headless;
        bool timed = false;
        headless.onCompose = [&](AppContext& composing)
        {
            const auto deadline = composing.Now() + 8ms;
            Require(composing
                        .ScheduleAt(deadline,
                                    [&]
                                    {
                                        timed = true;
                                        return Result<void>::Success();
                                    })
                        .HasValue(),
                    "could not schedule headless timer");
        };
        headless.onTick = [&](AppContext&)
        {
            return Work::Success(timed ? ApplicationWork::Stop : ApplicationWork::Idle);
        };
        Application realClock;
        Start(realClock, headless);
        Require(realClock.Run().HasValue() && timed, "headless loop did not wake for a timer");

        Application deferred;
        Probe lastTimer;
        struct StopOnRelease
        {
            Application& application;

            ~StopOnRelease()
            {
                application.Stop();
            }
        };
        lastTimer.onCompose = [&](AppContext& composing)
        {
            auto capture = std::shared_ptr<StopOnRelease>(new StopOnRelease{deferred});
            Require(composing
                        .ScheduleAt(composing.Now(),
                                    [capture]
                                    {
                                        (void)capture;
                                        return Result<void>::Success();
                                    })
                        .HasValue(),
                    "could not schedule deferred-stop timer");
        };
        Start(deferred, lastTimer);
        Require(deferred.Run().HasValue() && deferred.GetState() == ApplicationState::Stopped &&
                    lastTimer.ticks == 0,
                "capture destruction requested stop before module work");
    }

    void VerifyApplicationArguments()
    {
        Probe probe;
        bool checked = false;
        probe.onCompose = [&](AppContext& context)
        {
            const auto arguments = context.GetArguments();
            Require(arguments.size() == 3 && arguments[0] == "notes \xE2\x98\x83.txt" &&
                        arguments[1].empty() && arguments[2] == "--headless",
                    "owned app arguments did not reach composition");
            checked = true;
        };
        Application application;
        activeProbe = &probe;
        const auto started = application.Start(MakeApplication, ApplicationLaunchMode::Headless,
                                               {"notes \xE2\x98\x83.txt", "", "--headless"});
        activeProbe = nullptr;
        Require(started.HasValue() && checked, "host-owned arguments were lost");
        application.Stop();

        Application invalid;
        const auto rejected = invalid.Start(MakeApplication, ApplicationLaunchMode::Headless,
                                            {std::string("bad\0input", 9)});
        Require(!rejected && rejected.GetError().Code() == ErrorCode::InvalidArguments &&
                    invalid.GetState() == ApplicationState::Failed,
                "invalid argument reached the factory");

        Application oversized;
        const auto aggregate = oversized.Start(MakeApplication, ApplicationLaunchMode::Headless,
                                               ApplicationArgs(9, std::string(4096, 'a')));
        Require(!aggregate && aggregate.GetError().Code() == ErrorCode::InvalidArguments,
                "aggregate argument limit was ignored");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        const std::string_view test = argc == 2 ? argv[1] : "";
        if (test == "early_wake" || test == "worker_wake")
        {
            VerifyHeadlessRun(test == "worker_wake");
        }
        else if (test == "stop_token")
        {
            VerifyStopToken();
        }
        else if (test == "timers")
        {
            VerifyTimers();
        }
        else if (test == "arguments")
        {
            VerifyApplicationArguments();
        }
        else
        {
            Require(false, "Unknown loop test case");
        }
        return EXIT_SUCCESS;
    }
    catch (const Testing::CheckFailure& error)
    {
        std::cerr << error.Location().line() << ": " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
