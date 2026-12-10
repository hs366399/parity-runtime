#include <Parity/Application/ManagedApplication.h>

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
    class Module final : public Parity::ManagedApplicationModule
    {
        Parity::Result<void> ComposeManaged(Parity::ManagedAppContext&) override
        {
            return Parity::Result<void>::Success();
        }

        Parity::Result<Parity::ApplicationWork>
        TickManaged(Parity::ManagedAppContext& context) override
        {
            using Parity::ApplicationWork;
            using Parity::Result;

            if (timerFired_)
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
            if (!timerScheduled_)
            {
                auto& app = context.App();
                const bool failTimer = !app.GetArguments().empty();
                const auto onTimer = [this, failTimer]
                {
                    if (failTimer)
                    {
                        return Result<void>::Failure(
                            {Parity::ErrorCode::IoError, "Example timer failed"});
                    }
                    timerFired_ = true;
                    std::cout << "Runtime: timer fired\n";
                    return Result<void>::Success();
                };
                const auto timer =
                    app.ScheduleAt(app.Now() + std::chrono::milliseconds(5), onTimer);
                if (!timer)
                {
                    return Result<ApplicationWork>::Failure(timer.GetError());
                }
                timerScheduled_ = true;
                std::cout << "Runtime: timer scheduled\n";
            }
            return Result<ApplicationWork>::Success(ApplicationWork::Idle);
        }

        bool timerScheduled_ = false;
        bool timerFired_ = false;
    };

    Parity::Result<Parity::ApplicationDefinition> CreateModule()
    {
        return Parity::Result<Parity::ApplicationDefinition>::Success(
            Parity::ApplicationDefinition{{"Host loop example"}, std::make_unique<Module>()});
    }
} // namespace

int main(int argc, char* argv[])
{
    const std::string_view option = argc == 2 ? argv[1] : "";
    if (argc != 1 && option != "--close-early" && option != "--fail-timer")
    {
        std::cerr << "Usage: parity_integration_host_loop [--close-early | --fail-timer]\n";
        return EXIT_FAILURE;
    }

    Parity::ApplicationArgs arguments;
    if (option == "--fail-timer")
    {
        arguments.emplace_back("fail-timer");
    }

    Parity::Application runtime;
    const auto started =
        runtime.Start(CreateModule, Parity::ApplicationLaunchMode::Headless, std::move(arguments));
    if (!started)
    {
        std::cerr << "Host: startup failed: " << started.GetError().Message() << '\n';
        return EXIT_FAILURE;
    }

    for (;;)
    {
        std::cout << "Host: update\n";
        const auto work = runtime.Tick();
        if (!work)
        {
            std::cerr << "Host: tick failed: " << work.GetError().Message() << '\n';
            return EXIT_FAILURE;
        }
        if (*work == Parity::ApplicationWork::Stop)
        {
            break;
        }
        if (option == "--close-early")
        {
            std::cout << "Host: close requested\n";
            break;
        }
        if (*work == Parity::ApplicationWork::Idle)
        {
            const auto deadline = runtime.NextDeadline();
            if (!deadline)
            {
                break;
            }
            std::cout << "Host: wait for timer\n";
            std::this_thread::sleep_until(*deadline);
        }
    }

    runtime.Stop();
    std::cout << "Host: shutdown\n";
    return EXIT_SUCCESS;
}
