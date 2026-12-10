#ifndef PARITY_EXAMPLES_VAULT_REPOSITORY_H
#define PARITY_EXAMPLES_VAULT_REPOSITORY_H

#include <Parity/Resources/LocalResourceGrants.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace Parity::Vault
{
    struct Profile
    {
        std::string id;
        std::string name;
        ResourceId source;
        std::vector<FilePath> exclusions;
        bool enabled = true;
    };

    struct Snapshot
    {
        std::string id;
        std::string profile;
        std::uint64_t generation = 0;
        std::uint64_t files = 0;
        std::uint64_t directories = 0;
        std::uint64_t logicalBytes = 0;
        std::uint64_t storedBytes = 0;
        std::int64_t created = 0;
    };

    struct SnapshotEntry
    {
        FilePath path;
        std::string id;
        std::string digest;
        std::uint64_t size = 0;
        std::int64_t lastWrite = 0;
        bool directory = false;
    };

    struct Cursor
    {
        std::string repository;
        std::string view;
        std::uint64_t revision = 0;
        std::string afterId;
        FilePath afterPath;
    };

    template <typename Item> struct Page
    {
        std::vector<Item> items;
        std::optional<Cursor> next;
        std::uint64_t revision = 0;
    };

    enum class IntegrityIssue
    {
        None,
        Catalog,
        MissingObject,
        WrongLength,
        WrongDigest,
        Unavailable
    };

    struct IntegrityReport
    {
        IntegrityIssue issue = IntegrityIssue::None;
        std::string entry;
        std::uint64_t objects = 0;
        std::uint64_t bytes = 0;
    };

    enum class RestoreDisposition
    {
        Pending,
        Unconfirmed,
        Published,
        Failed
    };

    struct RestoreEntryResult
    {
        std::string entry;
        RestoreDisposition disposition = RestoreDisposition::Pending;
    };

    struct RestoreReport
    {
        std::string id;
        std::string snapshot;
        std::vector<RestoreEntryResult> entries;
        bool finished = false;
        std::optional<ErrorCode> error;
    };

    enum class JobKind
    {
        Backup,
        Compare,
        Verify,
        Restore
    };
    enum class JobStatus
    {
        Running,
        Cancelling,
        Succeeded,
        Failed,
        Cancelled,
        Interrupted
    };

    struct JobRequest
    {
        JobKind kind;
        std::string subject;
        std::string target;
        std::vector<std::string> selection;
    };

    struct JobProgress
    {
        std::uint64_t items = 0;
        std::uint64_t bytes = 0;
    };

    struct JobRecord
    {
        std::string id;
        JobRequest request;
        JobStatus status = JobStatus::Running;
        JobProgress progress;
        std::string resultId;
        std::optional<ErrorCode> error;
        IntegrityIssue integrity = IntegrityIssue::None;
        std::string actor{};
    };

    struct DailySchedule
    {
        std::string id;
        std::string profile;
        unsigned utcMinute = 0;
        bool enabled = true;
        std::int64_t lastClaimedDay = -1;
        std::string actor{};
    };

    class JobService;

    class SnapshotView
    {
    public:
        [[nodiscard]] const Snapshot& Summary() const noexcept;
        [[nodiscard]] Result<Page<SnapshotEntry>> Entries(const std::optional<Cursor>& cursor = {},
                                                          std::size_t limit = 16) const;
        [[nodiscard]] Result<IntegrityReport>
        Verify(std::stop_token stop = {}, const Delegate<void(JobProgress)>& progress = {}) const;

    private:
        friend class Repository;
        friend class ComparisonView;
        SnapshotView(ResourceLease grant, std::string repository, Snapshot summary,
                     std::vector<SnapshotEntry> entries);
        ResourceLease grant_;
        std::string repository_;
        Snapshot summary_;
        std::vector<SnapshotEntry> entries_;
    };

    enum class ChangeKind
    {
        Added,
        Modified,
        Removed
    };

    struct SnapshotChange
    {
        ChangeKind kind;
        FilePath path;
        std::string beforeId;
        std::string afterId;
    };

    struct Comparison
    {
        std::string id;
        std::string before;
        std::string after;
        std::uint64_t added = 0;
        std::uint64_t modified = 0;
        std::uint64_t removed = 0;
    };

    class ComparisonView
    {
    public:
        [[nodiscard]] const Comparison& Summary() const noexcept;
        [[nodiscard]] Result<Page<SnapshotChange>> Changes(const std::optional<Cursor>& cursor = {},
                                                           std::size_t limit = 16) const;

    private:
        friend class Repository;
        ComparisonView(Comparison summary, std::shared_ptr<const SnapshotView> before,
                       std::shared_ptr<const SnapshotView> after) noexcept;
        Comparison summary_;
        std::shared_ptr<const SnapshotView> before_;
        std::shared_ptr<const SnapshotView> after_;
    };

    // The repository and all mutating calls belong to the LocalResourceGrants owner.
    class Repository
    {
    public:
        [[nodiscard]] static Result<Repository> Initialize(ResourceLease repository);
        [[nodiscard]] static Result<Repository> Open(ResourceLease repository);
        Repository(Repository&&) noexcept;
        ~Repository();

        [[nodiscard]] std::string_view Id() const noexcept;
        [[nodiscard]] std::uint64_t Generation() const noexcept;
        [[nodiscard]] bool AllowsCaller(const ResourceLease& caller) const noexcept;
        [[nodiscard]] std::span<const Profile> Profiles() const noexcept;
        [[nodiscard]] std::span<const Snapshot> Snapshots() const noexcept;
        [[nodiscard]] std::span<const JobRecord> Jobs() const noexcept;
        [[nodiscard]] std::span<const DailySchedule> Schedules() const noexcept;
        [[nodiscard]] Result<Profile> GetProfile(std::string_view id) const;
        [[nodiscard]] Result<Page<Profile>> ListProfiles(const std::optional<Cursor>& cursor = {},
                                                         std::size_t limit = 16) const;
        [[nodiscard]] Result<Page<Snapshot>> ListSnapshots(std::string_view profile,
                                                           const std::optional<Cursor>& cursor = {},
                                                           std::size_t limit = 16) const;
        [[nodiscard]] Result<std::shared_ptr<const SnapshotView>>
        LoadSnapshot(std::string_view id) const;
        [[nodiscard]] Result<ComparisonView>
        Compare(std::string_view before, std::string_view after, std::stop_token stop = {});
        [[nodiscard]] Result<ComparisonView> LoadComparison(std::string_view id) const;
        [[nodiscard]] static Result<IntegrityReport>
        Diagnose(ResourceLease repository, std::string_view snapshot, std::stop_token stop = {});
        [[nodiscard]] Result<RestoreReport> Restore(std::string_view snapshot,
                                                    std::span<const std::string> entries,
                                                    const ResourceLease& destination,
                                                    std::stop_token stop = {});
        [[nodiscard]] Result<RestoreReport> GetRestore(std::string_view id) const;
        [[nodiscard]] Result<JobRecord> GetJob(std::string_view id) const;
        [[nodiscard]] Result<Page<JobRecord>> ListJobs(const std::optional<Cursor>& cursor = {},
                                                       std::size_t limit = 16) const;
        [[nodiscard]] Result<DailySchedule> SaveSchedule(DailySchedule schedule,
                                                         std::uint64_t expectedGeneration);
        [[nodiscard]] Result<DailySchedule> GetSchedule(std::string_view id) const;
        [[nodiscard]] Result<Page<DailySchedule>>
        ListSchedules(const std::optional<Cursor>& cursor = {}, std::size_t limit = 16) const;
        [[nodiscard]] Result<Profile> SaveProfile(Profile profile, const ResourceLease& source,
                                                  std::uint64_t expectedGeneration,
                                                  const ResourceLease* caller = nullptr);
        [[nodiscard]] Result<Snapshot> Backup(std::string_view profile, const ResourceLease& source,
                                              std::uint64_t expectedGeneration,
                                              std::stop_token stop = {});

    private:
        friend class JobService;
        struct State;
        struct Operation
        {
            std::stop_token stop;
            std::string_view job;
            Delegate<Result<void>(Delegate<Result<void>()>)> owner;
            Delegate<void(JobProgress)> progress;
            const ResourceLease* caller = nullptr;

            bool Authorised() const noexcept
            {
                return !caller || caller->Active();
            }

            template <typename Work> Result<void> Commit(const Work& work) const
            {
                return owner ? owner(std::cref(work)) : work();
            }
            void Report(JobProgress update) const
            {
                if (progress)
                {
                    progress(update);
                }
            }
        };

        [[nodiscard]] Result<Snapshot> BackupImpl(std::string_view profile,
                                                  const ResourceLease& source,
                                                  std::uint64_t expectedGeneration,
                                                  const Operation& operation);
        [[nodiscard]] Result<ComparisonView>
        CompareImpl(std::string_view before, std::string_view after, const Operation& operation);
        [[nodiscard]] Result<RestoreReport> RestoreImpl(std::string_view snapshot,
                                                        std::span<const std::string> entries,
                                                        const ResourceLease& destination,
                                                        const Operation& operation);
        [[nodiscard]] Result<JobRecord> Admit(JobRequest request, std::string_view schedule,
                                              std::int64_t utcDay, std::string actor);
        [[nodiscard]] Result<void> Finish(JobRecord outcome);
        [[nodiscard]] Result<void> RecoverJobs();
        [[nodiscard]] bool Allows(const ResourceLease& lease, ResourcePurpose purpose,
                                  const ResourceLease* caller = nullptr) const noexcept;
        [[nodiscard]] Result<std::vector<DailySchedule>>
        Due(std::chrono::sys_seconds now, std::chrono::sys_seconds started) const;
        explicit Repository(std::unique_ptr<State> state) noexcept;
        [[nodiscard]] static Result<Repository> Load(ResourceLease repository, bool initialize,
                                                     bool checkObjects = true,
                                                     std::stop_token stop = {});
        std::unique_ptr<State> state_;
    };
} // namespace Parity::Vault

#endif
