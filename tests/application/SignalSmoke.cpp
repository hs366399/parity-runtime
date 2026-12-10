#include <Parity/Application/EntryPoint.h>

#include <cstdio>
#include <memory>
#include <semaphore>
#include <thread>

namespace Parity
{
    namespace
    {
        class SignalService final : public AppService
        {
        public:
            Result<void> Start(AppContext&) override
            {
                worker_ = std::jthread(
                    [this]
                    {
                        released_.acquire();
                    });
                return Result<void>::Success();
            }

            void Stop() noexcept override
            {
                released_.release();
                worker_.join();
                std::puts("Parity signal worker joined");
                std::fflush(stdout);
            }

        private:
            std::binary_semaphore released_{0};
            std::jthread worker_;
        };

        class SignalModule final : public ApplicationModule
        {
        public:
            Result<void> Compose(AppContext& context) override
            {
                return context.AddService(std::make_unique<SignalService>());
            }

            Result<ApplicationWork> OnTick(AppContext&) override
            {
                std::puts("Parity signal fixture idle");
                std::fflush(stdout);
                return Result<ApplicationWork>::Success(ApplicationWork::Idle);
            }
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity signal fixture"}, std::make_unique<SignalModule>()});
    }
} // namespace Parity
