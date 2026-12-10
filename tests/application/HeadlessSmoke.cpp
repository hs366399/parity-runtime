#include <Parity/Application/EntryPoint.h>

#include <atomic>
#include <cstdio>
#include <latch>
#include <memory>
#include <stop_token>
#include <thread>
#include <utility>

namespace Parity
{
    namespace
    {
        class HeadlessService final : public AppService
        {
        public:
            Result<void> Start(AppContext& context) override
            {
                if (context.GetLoop())
                {
                    return Result<void>::Failure(
                        {ErrorCode::InvalidArguments, "Headless service received a platform", {}});
                }
                worker_ = std::jthread(
                    [this, &context](std::stop_token stop)
                    {
                        begin_.wait();
                        if (!stop.stop_requested())
                        {
                            complete_.store(true, std::memory_order_release);
                            woke_ = context.Wake().HasValue();
                        }
                    });
                std::puts("Parity headless service started");
                return Result<void>::Success();
            }

            void Stop() noexcept override
            {
                worker_.request_stop();
                BeginWork();
                worker_.join();
                std::puts(woke_ ? "Parity headless worker woke and joined"
                                : "Parity headless worker did not wake the loop");
            }

            void BeginWork() noexcept
            {
                if (!released_)
                {
                    released_ = true;
                    begin_.count_down();
                }
            }

            bool IsComplete() const noexcept
            {
                return complete_.load(std::memory_order_acquire);
            }

        private:
            std::latch begin_{1};
            std::atomic_bool complete_{false};
            bool released_ = false;
            bool woke_ = false;
            std::jthread worker_;
        };

        class HeadlessModule final : public ApplicationModule
        {
        public:
            Result<void> Compose(AppContext& context) override
            {
                const auto arguments = context.GetArguments();
                if (!arguments.empty())
                {
                    if (arguments.size() != 2 || arguments[0] != "notes \xE2\x98\x83.txt" ||
                        arguments[1] != "--help")
                    {
                        return Result<void>::Failure(
                            {ErrorCode::InvalidArguments, "Unexpected forwarded arguments", {}});
                    }
                    std::puts("Parity application arguments verified");
                }
                auto service = std::make_unique<HeadlessService>();
                service_ = service.get();
                return context.AddService(std::move(service));
            }

            Result<ApplicationWork> OnTick(AppContext&) override
            {
                if (firstTick_)
                {
                    firstTick_ = false;
                    std::puts("Parity headless tick idle");
                    service_->BeginWork();
                    return Result<ApplicationWork>::Success(ApplicationWork::Idle);
                }
                if (!service_->IsComplete())
                {
                    return Result<ApplicationWork>::Failure(
                        {ErrorCode::InternalError, "Headless tick ran before work was ready", {}});
                }
                std::puts("Parity headless tick resumed");
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }

        private:
            HeadlessService* service_ = nullptr;
            bool firstTick_ = true;
        };

        Result<std::unique_ptr<ApplicationLoop>> RejectLoopCreation(ApplicationModule&)
        {
            return Result<std::unique_ptr<ApplicationLoop>>::Failure(
                {ErrorCode::InvalidArguments, "Headless smoke requires --headless", {}});
        }
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        std::puts("Parity headless factory called");
        return Result<ApplicationDefinition>::Success(ApplicationDefinition{
            {"Parity headless smoke"}, std::make_unique<HeadlessModule>(), {}, RejectLoopCreation});
    }
} // namespace Parity
