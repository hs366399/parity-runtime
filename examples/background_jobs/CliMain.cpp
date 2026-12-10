#include <Parity/Application/ManagedApplication.h>
#include <Parity/Cli/Entry.h>

#include "JobActions.h"
#include <memory>
#include <utility>

namespace Parity
{
    namespace
    {
        class BackgroundCli final : public ManagedApplicationModule
        {
        public:
            BackgroundCli() : ManagedApplicationModule({ActionPolicy{}, StateDomainLimits{}})
            {
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                auto property = context.State()->CreateProperty(Examples::JobStatus{});
                if (!property)
                {
                    return Result<void>::Failure(property.GetError());
                }
                auto service =
                    std::make_unique<Examples::BackgroundJobs>(std::move(property).TakeValue());
                jobs_ = service.get();
                const auto added = context.App().AddService(std::move(service));
                if (!added)
                {
                    return added;
                }
                return context.BindActions(*jobs_, Examples::jobActions);
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext&) override
            {
                const auto published = jobs_->PublishReady();
                return published ? Result<ApplicationWork>::Success(ApplicationWork::Idle)
                                 : Result<ApplicationWork>::Failure(published.GetError());
            }

            Examples::BackgroundJobs* jobs_ = nullptr;
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(ApplicationDefinition{
            {"Parity Background Jobs CLI"}, std::make_unique<BackgroundCli>()});
    }
} // namespace Parity

namespace Parity::Cli
{
    EntryOptions ConfigureEntry() noexcept
    {
        return {"parity_cli_background_jobs",
                "background.local",
                {.read = true, .mutateReversible = true}};
    }
} // namespace Parity::Cli
