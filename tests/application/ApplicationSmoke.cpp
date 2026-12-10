#include <Parity/Application/EntryPoint.h>

#include <cstdio>
#include <memory>

namespace Parity
{
#if !defined(PARITY_APP_SMOKE_FAILURE)
    namespace
    {
        class SmokeService final : public AppService
        {
        public:
            Result<void> Start(AppContext& context) override
            {
                if (context.GetConfig().name != "Parity application smoke")
                {
                    return Result<void>::Failure(
                        {ErrorCode::InvalidArguments, "Unexpected application name", {}});
                }
                std::puts("Parity application service started");
                return Result<void>::Success();
            }

            void Stop() noexcept override
            {
                std::puts("Parity application service stopped");
            }
        };

        class SmokeModule final : public ApplicationModule
        {
        public:
            Result<void> Compose(AppContext& context) override
            {
                return context.AddService(std::make_unique<SmokeService>());
            }

            Result<ApplicationWork> OnTick(AppContext& context) override
            {
                std::puts("Parity application tick ran");
                return ApplicationModule::OnTick(context);
            }
        };
    } // namespace
#endif

    Result<ApplicationDefinition> CreateApplication()
    {
#if defined(PARITY_APP_SMOKE_FAILURE)
        return Result<ApplicationDefinition>::Failure(
            {ErrorCode::Unavailable, "Application smoke rejected startup", {}});
#else
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity application smoke"}, std::make_unique<SmokeModule>()});
#endif
    }
} // namespace Parity
