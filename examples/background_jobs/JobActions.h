#ifndef PARITY_EXAMPLES_JOB_ACTIONS_H
#define PARITY_EXAMPLES_JOB_ACTIONS_H

#include <Parity/Actions/ActionBindings.h>

#include "BackgroundJobs.h"
#include <array>
#include <tuple>

namespace Parity
{
    template <> struct ActionEnumTraits<Examples::JobPhase>
    {
        using Phase = Examples::JobPhase;
        static constexpr std::string_view Id = "background.phase";
        static constexpr std::array Symbols{
            ActionEnumSymbol{"running", Phase::Running},
            ActionEnumSymbol{"cancelling", Phase::Cancelling},
            ActionEnumSymbol{"succeeded", Phase::Succeeded},
            ActionEnumSymbol{"cancelled", Phase::Cancelled},
            ActionEnumSymbol{"failed", Phase::Failed},
        };
    };

    template <> struct ActionRecordTraits<Examples::JobStatus>
    {
        using Status = Examples::JobStatus;
        static constexpr std::string_view Id = "background.status";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Status::id},
            ActionMember{"completed", &Status::completed},
            ActionMember{"total", &Status::total},
            ActionMember{"phase", &Status::phase},
            ActionMember{"checksum", &Status::checksum},
        };
    };

    namespace Examples
    {
        using StartJob = JobId(std::uint64_t);
        using QueryJob = JobStatus(JobId);
        using CancelJob = void(JobId);

        inline constexpr std::string_view StartJobId = "background.start";
        inline constexpr std::string_view QueryJobId = "background.status";
        inline constexpr std::string_view CancelJobId = "background.cancel";

        template <typename Signature>
        ActionBindingOptions<Signature> JobRevision(const BackgroundJobs& jobs)
        {
            return {{},
                    {},
                    [&jobs]
                    {
                        return Result<std::uint64_t>::Success(jobs.Revision());
                    }};
        }

        inline constexpr auto jobActions = MakeActionBindings(
            BindAction(
                ActionDefinition<StartJob>{
                    StartJobId,
                    "Start a bounded checksum job",
                    ActionRisk::MutateReversible,
                    {ActionParameter{"batches", ActionNumericRange{std::uint64_t{1},
                                                                   BackgroundJobs::MaxBatches}}}},
                &BackgroundJobs::StartJob, JobRevision<StartJob>),
            BindAction(ActionDefinition<QueryJob>{QueryJobId,
                                                  "Read the job status",
                                                  ActionRisk::Read,
                                                  {ActionParameter{"id"}},
                                                  {ActionSemanticKind::Query}},
                       &BackgroundJobs::Status),
            BindAction(ActionDefinition<CancelJob>{CancelJobId,
                                                   "Request job cancellation",
                                                   ActionRisk::MutateReversible,
                                                   {ActionParameter{"id"}}},
                       &BackgroundJobs::Cancel, JobRevision<CancelJob>));
    } // namespace Examples
} // namespace Parity

#endif
