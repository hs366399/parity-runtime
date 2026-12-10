#include <Parity/Actions/CommandDispatcher.h>
#include <Parity/Application/Application.h>

#include <cstdlib>
#include <future>
#include <latch>
#include <memory>
#include <stop_token>
#include <thread>
#include <utility>

namespace
{
    using namespace Parity;

    struct Evidence
    {
        bool idle = false;
        bool delivered = false;
        bool workerCompleted = false;
        bool joined = false;
    };

    Evidence fixture;

    class Module final : public ApplicationModule
    {
    public:
        explicit Module(Evidence& evidence) : evidence_(evidence)
        {
        }

        ~Module() override
        {
            if (worker_.joinable())
            {
                worker_.request_stop();
                StartWorker();
                (void)dispatcher_->Shutdown();
                worker_.join();
                evidence_.joined = true;
            }
        }

        Result<void> Compose(AppContext& context) override
        {
            if (context.GetLoop() != nullptr)
            {
                return Result<void>::Failure(
                    {ErrorCode::Conflict, "Headless fixture has a platform", {}});
            }
            auto creation = CommandDispatcher::Create(
                [&context]
                {
                    return context.Wake();
                });
            if (const auto* error = creation.TryError())
            {
                return Result<void>::Failure(*error);
            }
            dispatcher_ = std::move(*creation.TryValue());
            const auto owner = std::this_thread::get_id();
            worker_ = std::jthread(
                [this, owner](std::stop_token stop)
                {
                    begin_.wait();
                    if (stop.stop_requested())
                    {
                        return;
                    }
                    auto command = dispatcher_->Submit<int>(
                        {},
                        [this, owner](const InvocationContext&, std::stop_token)
                        {
                            evidence_.delivered = std::this_thread::get_id() == owner;
                            return Result<int>::Success(42);
                        });
                    if (auto* ticket = command.TryValue())
                    {
                        auto outcome = ticket->TakeFuture().get();
                        evidence_.workerCompleted = outcome.HasValue() && *outcome.TryValue() == 42;
                    }
                });
            return Result<void>::Success();
        }

        Result<ApplicationWork> OnTick(AppContext&) override
        {
            if (!evidence_.idle)
            {
                evidence_.idle = true;
                StartWorker();
                return Result<ApplicationWork>::Success(ApplicationWork::Idle);
            }
            auto report = dispatcher_->Drain();
            if (const auto* error = report.TryError())
            {
                return Result<ApplicationWork>::Failure(*error);
            }
            if (evidence_.delivered)
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
            return Result<ApplicationWork>::Success(report.TryValue()->workRemaining
                                                        ? ApplicationWork::WorkRemaining
                                                        : ApplicationWork::Idle);
        }

    private:
        void StartWorker()
        {
            if (!started_)
            {
                started_ = true;
                begin_.count_down();
            }
        }

        Evidence& evidence_;
        std::unique_ptr<CommandDispatcher> dispatcher_;
        std::latch begin_{1};
        bool started_ = false;
        std::jthread worker_;
    };

    Result<ApplicationDefinition> CreateFixture()
    {
        return Result<ApplicationDefinition>::Success(ApplicationDefinition{
            {"Dispatcher headless"}, std::make_unique<Module>(fixture), {}, {}});
    }
} // namespace

int main()
{
    Application app;
    const auto started = app.Start(CreateFixture, ApplicationLaunchMode::Headless);
    if (!started.HasValue() || !app.Run().HasValue())
    {
        return EXIT_FAILURE;
    }
    return fixture.idle && fixture.delivered && fixture.workerCompleted && fixture.joined
               ? EXIT_SUCCESS
               : EXIT_FAILURE;
}
