#ifndef PARITY_EXAMPLES_VAULT_JOB_SERVICE_H
#define PARITY_EXAMPLES_VAULT_JOB_SERVICE_H

#include <Parity/Application/Application.h>

#include "Repository.h"
#include <condition_variable>
#include <map>
#include <mutex>

namespace Parity::Vault
{
    class JobService final : public AppService
    {
    public:
        using SourceResolver = Delegate<Result<ResourceLease>(ResourceId)>;
        using WallClock = Delegate<std::chrono::sys_seconds()>;
        struct ScheduledAccess
        {
            ResourceLease source;
            std::optional<ResourceLease> caller;
        };
        using ScheduleResolver =
            Delegate<Result<ScheduledAccess>(const DailySchedule&, ResourceId)>;

        explicit JobService(Repository repository, SourceResolver sources = {},
                            WallClock clock = {}, ScheduleResolver schedules = {});
        ~JobService() override;

        [[nodiscard]] Result<void> Start(AppContext& app) override;
        void Stop() noexcept override;
        [[nodiscard]] Result<JobRecord> Submit(JobRequest request,
                                               std::optional<ResourceLease> resource = {},
                                               std::optional<ResourceLease> caller = {},
                                               std::string actor = {});
        [[nodiscard]] Result<void> Cancel(std::string_view id);
        [[nodiscard]] Result<JobRecord> Status(std::string_view id) const;
        [[nodiscard]] Result<bool> PublishReady();
        [[nodiscard]] Result<void> PollSchedules(std::chrono::sys_seconds now);
        [[nodiscard]] Repository& Catalog() noexcept;

    private:
        struct Request
        {
            JobRecord job;
            std::optional<ResourceLease> resource;
            std::optional<ResourceLease> caller;
            std::stop_token stop;
        };

        [[nodiscard]] Result<JobRecord> Queue(JobRequest request,
                                              std::optional<ResourceLease> resource,
                                              std::optional<ResourceLease> caller,
                                              std::string actor, std::string_view schedule,
                                              std::int64_t day);
        [[nodiscard]] Result<void> ArmTimer();
        [[nodiscard]] std::chrono::sys_seconds Now() const;
        [[nodiscard]] Result<void> PublishEffect(Delegate<Result<void>()> effect);
        void SendProgress(JobProgress progress);
        [[nodiscard]] JobRecord Run(Request request);
        void Work();

        Repository repository_;
        SourceResolver sources_;
        WallClock clock_;
        ScheduleResolver schedules_;
        AppContext* app_ = nullptr;
        std::thread::id owner_;
        std::chrono::sys_seconds started_{};
        std::chrono::sys_seconds observed_{};
        std::optional<ApplicationTimerId> timer_;
        std::map<std::string, std::int64_t, std::less<>> considered_;
        std::string active_;
        std::optional<std::stop_source> cancellation_;
        JobProgress latest_{};

        mutable std::mutex mutex_;
        std::condition_variable pending_;
        std::optional<Request> request_;
        Delegate<Result<void>()> effect_;
        std::optional<Result<void>> acknowledgement_;
        std::optional<JobProgress> progress_;
        std::optional<JobRecord> terminal_;
        bool closing_ = false;
        std::jthread worker_;
    };
} // namespace Parity::Vault

#endif
