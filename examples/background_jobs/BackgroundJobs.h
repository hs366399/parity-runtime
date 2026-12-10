#ifndef PARITY_EXAMPLES_BACKGROUND_JOBS_H
#define PARITY_EXAMPLES_BACKGROUND_JOBS_H

#include <Parity/Application/Application.h>
#include <Parity/State/TelemetryMailbox.h>

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

namespace Parity::Examples
{
    using JobId = std::uint64_t;

    enum class JobPhase
    {
        Running,
        Cancelling,
        Succeeded,
        Cancelled,
        Failed
    };

    struct JobStatus
    {
        JobId id = 0;
        std::uint64_t completed = 0;
        std::uint64_t total = 0;
        JobPhase phase = JobPhase::Running;
        std::uint64_t checksum = 0;

        bool operator==(const JobStatus&) const = default;
    };

    // Owner-thread service. The application keeps it alive through scope retirement.
    class BackgroundJobs final : public AppService
    {
    public:
        static constexpr std::uint64_t MaxBatches = 16;

        // The optional fixture hook runs on the worker after a published batch and receives the
        // job's cancellation token. The standard example leaves it empty.
        explicit BackgroundJobs(Property<JobStatus> status,
                                Delegate<void(std::stop_token)> afterBatch = {});
        ~BackgroundJobs() override;
        Result<void> Start(AppContext& app) override;
        void Stop() noexcept override;

        [[nodiscard]] Result<JobId> StartJob(std::uint64_t batches);
        [[nodiscard]] Result<JobStatus> Status(JobId id) const;
        [[nodiscard]] Result<void> Cancel(JobId id);
        [[nodiscard]] std::uint64_t Revision() const noexcept
        {
            return revision_;
        }
        [[nodiscard]] PropertyBinding<JobStatus> Observe() const noexcept;
        // Incorporate ready worker output on the owner. True indicates a terminal commit.
        [[nodiscard]] Result<bool> PublishReady();

    private:
        struct ActiveJob
        {
            JobStatus status;
            std::stop_source cancellation;
        };

        struct Request
        {
            JobId id;
            std::uint64_t batches;
            std::stop_token cancellation;
        };

        struct Progress
        {
            JobId id;
            std::uint64_t completed;
        };

        void Work(AppContext& app);
        void Compute(AppContext& app, const Request& request) noexcept;
        [[nodiscard]] Result<void> SetStatus(const JobStatus& next);

        Property<JobStatus> status_;
        const Delegate<void(std::stop_token)> afterBatch_;
        std::optional<ActiveJob> active_;
        std::optional<JobStatus> lastTerminal_;
        JobId nextId_ = 1;
        std::uint64_t revision_ = 0;
        bool accepting_ = false;

        // The worker only accesses the request, mailbox and terminal slot.
        TelemetryMailbox<Progress> progress_;
        std::mutex mutex_;
        std::condition_variable requested_;
        std::optional<Request> pending_;
        std::optional<JobStatus> terminal_;
        bool stopping_ = false;
        std::jthread worker_;
    };
} // namespace Parity::Examples

#endif
