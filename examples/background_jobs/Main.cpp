#include <Parity/Application/EntryPoint.h>
#include <Parity/Application/ManagedApplication.h>

#include "JobActions.h"
#include <iostream>
#include <memory>
#include <utility>

namespace Parity
{
    namespace
    {
        using namespace Examples;

        class JobDemo final : public ManagedApplicationModule
        {
        public:
            JobDemo() : ManagedApplicationModule({ActionPolicy{}, StateDomainLimits{}})
            {
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                auto property = context.State()->CreateProperty(JobStatus{});
                if (!property)
                {
                    return Result<void>::Failure(property.GetError());
                }
                auto service = std::make_unique<BackgroundJobs>(std::move(property).TakeValue());
                jobs_ = service.get();
                const auto added = context.App().AddService(std::move(service));
                if (!added)
                {
                    return added;
                }
                const auto bound = context.BindActions(*jobs_, jobActions);
                if (!bound)
                {
                    return bound;
                }

                auto observed = jobs_->Observe().Subscribe(
                    [this](const PropertySnapshot<JobStatus>& update)
                    {
                        const auto& job = update.Value();
                        std::cout << "Job " << job.id << " processed " << job.completed << '/'
                                  << job.total << " batches\n";
                        if (job.phase == JobPhase::Succeeded)
                        {
                            std::cout << "Checksum " << job.checksum << '\n';
                        }
                        phase_ = job.phase;
                    });
                if (!observed)
                {
                    return Result<void>::Failure(observed.GetError());
                }
                observation_ = std::move(observed).TakeValue();
                return Result<void>::Success();
            }

            Result<JobId> Launch(ManagedAppContext& context)
            {
                auto& registry = context.Actions()->Registry();
                auto principal = registry.Authority()->Issue("console", {.mutateReversible = true});
                if (!principal)
                {
                    return Result<JobId>::Failure(principal.GetError());
                }
                const auto id = ActionId::Parse(StartJobId);
                if (!id)
                {
                    return Result<JobId>::Failure(id.GetError());
                }
                const auto action = registry.Find<StartJob>(*id);
                if (!action)
                {
                    return Result<JobId>::Failure(action.GetError());
                }
                const InvocationContext invocation{"background.console",
                                                   InvocationOrigin::Human,
                                                   {},
                                                   {},
                                                   {},
                                                   std::move(principal).TakeValue()};
                return action->Invoke(*context.Commands(), invocation, BackgroundJobs::MaxBatches);
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
            {
                using Work = Result<ApplicationWork>;
                if (phase_ == JobPhase::Succeeded)
                {
                    return Work::Success(ApplicationWork::Stop);
                }
                if (phase_ == JobPhase::Failed || phase_ == JobPhase::Cancelled)
                {
                    return Work::Failure(
                        {ErrorCode::InternalError, "Background job did not finish", {}});
                }
                if (!started_)
                {
                    const auto job = Launch(context);
                    if (!job)
                    {
                        return Work::Failure(job.GetError());
                    }
                    started_ = true;
                }

                const auto published = jobs_->PublishReady();
                if (!published)
                {
                    return Work::Failure(published.GetError());
                }
                // Keep the committing turn alive so the managed State flush can notify observers.
                return Work::Success(*published ? ApplicationWork::WorkRemaining
                                                : ApplicationWork::Idle);
            }

            BackgroundJobs* jobs_ = nullptr;
            Connection observation_;
            JobPhase phase_ = JobPhase::Running;
            bool started_ = false;
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity background jobs"}, std::make_unique<JobDemo>()});
    }
} // namespace Parity
