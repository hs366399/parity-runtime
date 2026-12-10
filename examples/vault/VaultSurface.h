#ifndef PARITY_EXAMPLES_VAULT_SURFACE_H
#define PARITY_EXAMPLES_VAULT_SURFACE_H

#include <Parity/Actions/ActionBindings.h>

#include "JobService.h"
#include "VaultWire.h"

namespace Parity::Vault
{
    inline constexpr std::string_view LocalActor = "vault.local";
    inline constexpr std::string_view AgentActor = "vault.agent";
    inline constexpr ResourceId RepositoryResource{1};

    struct RootPolicy
    {
        ResourceId id;
        std::string path;
        ResourcePurpose purpose;
        bool agent = false;
        std::vector<FilePath> exclusions;
    };

    struct VaultPolicy
    {
        std::string repository;
        std::vector<RootPolicy> roots;
        bool localRestore = false;
        bool mcp = false;
        bool agentWrite = false;
        bool agentBackup = false;
        bool agentRestore = false;
        bool operatorObserveAgent = false;
        std::uint16_t port = 0;
    };

    class VaultSurface
    {
    public:
        using Maybe = std::optional<std::string>;
        using Limit = std::optional<std::uint32_t>;
        using Ids = std::vector<std::string>;
        using Paths = std::vector<FilePath>;

        VaultSurface(ActionAuthority& authority, VaultPolicy policy);
        [[nodiscard]] Result<ResourceLease> ServiceRepository();
        void Attach(JobService& jobs) noexcept;
        void SetAgent(ActionPrincipal principal);
        void RememberLocal(const ActionPrincipal& principal);
        [[nodiscard]] Result<void> Available(const InvocationContext& context, bool backup,
                                             bool restore) const;
        [[nodiscard]] Result<void> Approve(const ActionId& action,
                                           const InvocationContext& context) const;
        [[nodiscard]] Result<JobService::ScheduledAccess>
        ResolveSchedule(const DailySchedule& schedule, ResourceId source);
        [[nodiscard]] const VaultPolicy& Policy() const noexcept;
        [[nodiscard]] Result<std::uint64_t> CurrentRevision() const;
        [[nodiscard]] Result<Wire::Admission> Terminal(std::string_view job) const;

        [[nodiscard]] Result<Wire::RepoInfo> Status(const InvocationContext& context,
                                                    std::stop_token stop);
        [[nodiscard]] Result<Wire::ProfileInfo>
        DefineProfile(const InvocationContext& context, std::stop_token stop, std::string name,
                      std::string source, VaultSurface::Paths exclusions,
                      std::string expectedRevision, VaultSurface::Maybe profile);
        [[nodiscard]] Result<Wire::Page<Wire::ProfileInfo>>
        Profiles(const InvocationContext& context, std::stop_token stop, VaultSurface::Maybe cursor,
                 VaultSurface::Limit limit);
        [[nodiscard]] Result<Wire::ProfileInfo> Profile(const InvocationContext& context,
                                                        std::stop_token stop, std::string profile);
        [[nodiscard]] Result<Wire::ProfileInfo> EnableProfile(const InvocationContext& context,
                                                              std::stop_token stop,
                                                              std::string profile, bool enabled,
                                                              std::string expectedRevision);
        [[nodiscard]] Result<Wire::Admission> Capture(const InvocationContext& context,
                                                      std::stop_token stop, std::string profile);
        [[nodiscard]] Result<Wire::Page<Wire::SnapshotInfo>>
        Snapshots(const InvocationContext& context, std::stop_token stop, std::string profile,
                  VaultSurface::Maybe cursor, VaultSurface::Limit limit);
        [[nodiscard]] Result<Wire::SnapshotInfo>
        Snapshot(const InvocationContext& context, std::stop_token stop, std::string snapshot);
        [[nodiscard]] Result<Wire::Page<Wire::EntryInfo>>
        Entries(const InvocationContext& context, std::stop_token stop, std::string snapshot,
                VaultSurface::Maybe cursor, VaultSurface::Limit limit);
        [[nodiscard]] Result<Wire::Admission> Compare(const InvocationContext& context,
                                                      std::stop_token stop, std::string before,
                                                      std::string after);
        [[nodiscard]] Result<Wire::Admission> Verify(const InvocationContext& context,
                                                     std::stop_token stop, std::string snapshot);
        [[nodiscard]] Result<Wire::Admission> Restore(const InvocationContext& context,
                                                      std::stop_token stop, std::string snapshot,
                                                      std::string destination,
                                                      VaultSurface::Ids entries);
        [[nodiscard]] Result<Wire::Page<Wire::JobInfo>> Jobs(const InvocationContext& context,
                                                             std::stop_token stop,
                                                             VaultSurface::Maybe cursor,
                                                             VaultSurface::Limit limit);
        [[nodiscard]] Result<Wire::JobInfo> Job(const InvocationContext& context,
                                                std::stop_token stop, std::string job);
        [[nodiscard]] Result<Wire::JobInfo> Cancel(const InvocationContext& context,
                                                   std::stop_token stop, std::string job);
        [[nodiscard]] Result<Wire::JobOutcome> Outcome(const InvocationContext& context,
                                                       std::stop_token stop, std::string job,
                                                       VaultSurface::Maybe cursor,
                                                       VaultSurface::Limit limit);
        [[nodiscard]] Result<Wire::ScheduleInfo>
        DefineSchedule(const InvocationContext& context, std::stop_token stop, std::string profile,
                       std::uint32_t hour, std::uint32_t minute, std::string expectedRevision);
        [[nodiscard]] Result<Wire::Page<Wire::ScheduleInfo>>
        Schedules(const InvocationContext& context, std::stop_token stop,
                  VaultSurface::Maybe cursor, VaultSurface::Limit limit);
        [[nodiscard]] Result<Wire::ScheduleInfo>
        Schedule(const InvocationContext& context, std::stop_token stop, std::string schedule);
        [[nodiscard]] Result<Wire::ScheduleInfo> EnableSchedule(const InvocationContext& context,
                                                                std::stop_token stop,
                                                                std::string schedule, bool enabled,
                                                                std::string expectedRevision);

    private:
        struct Caller
        {
            ActionPrincipal principal;
            std::string actor;
            ResourceLease repository;
        };
        [[nodiscard]] Result<Caller> Check(const InvocationContext& context);
        template <typename T, typename Call>
        Result<T> WithCaller(const InvocationContext& context, const Call& call)
        {
            const auto checked = Check(context);
            return checked ? call(checked.Value()) : Result<T>::Failure(checked.GetError());
        }
        [[nodiscard]] Result<ResourceLease> Acquire(const ActionPrincipal& principal, ResourceId id,
                                                    ResourcePurpose purpose);
        [[nodiscard]] const RootPolicy* PolicyFor(ResourceId id, ResourcePurpose purpose,
                                                  std::string_view actor) const;
        [[nodiscard]] bool CanRead(const Caller& caller, const Vault::Profile& profile) const;
        [[nodiscard]] bool CanReadSnapshot(const Caller& caller, std::string_view id) const;
        [[nodiscard]] bool CanReadJob(const Caller& caller, const JobRecord& job) const;
        [[nodiscard]] bool CanReadSchedule(const Caller& caller,
                                           const DailySchedule& schedule) const;
        [[nodiscard]] Result<Wire::Admission> StartJob(const Caller& caller, JobRequest request,
                                                       std::optional<ResourceLease> resource = {});
        [[nodiscard]] Result<std::uint64_t> Revision(std::string_view expected) const;

        ActionAuthority& authority_;
        VaultPolicy policy_;
        LocalResourceGrants grants_;
        JobService* jobs_ = nullptr;
        ActionPrincipal local_;
        ActionPrincipal agent_;
        ActionPrincipal service_;
        std::shared_ptr<const SnapshotView> entryView_;
        std::optional<ComparisonView> comparisonView_;
    };

    template <typename Signature, bool Backup = false, bool Restore = false>
    ActionBindingOptions<Signature> Scope(VaultSurface& surface)
    {
        return {{},
                [&surface](const InvocationContext& context)
                {
                    return surface.Available(context, Backup, Restore);
                },
                [&surface]
                {
                    return surface.CurrentRevision();
                }};
    }

    inline constexpr auto Bindings = MakeActionBindings(
        BindContextAction(
            ActionDefinition<Wire::RepoInfo()>{"repository.status",
                                               "Read the authorized Vault repository summary",
                                               ActionRisk::Read,
                                               {},
                                               {ActionSemanticKind::Query}},
            &VaultSurface::Status, Scope<Wire::RepoInfo()>),
        BindContextAction(
            ActionDefinition<Wire::ProfileInfo(std::string, std::string, VaultSurface::Paths,
                                               std::string, VaultSurface::Maybe)>{
                "profile.define",
                "Create or update a profile within its approved source scope",
                ActionRisk::MutateReversible,
                {ActionParameter{"name"}, ActionParameter{"source"}, ActionParameter{"exclusions"},
                 ActionParameter{"expectedRevision"}, ActionParameter{"profile"}}},
            &VaultSurface::DefineProfile,
            Scope<Wire::ProfileInfo(std::string, std::string, VaultSurface::Paths, std::string,
                                    VaultSurface::Maybe)>),
        BindContextAction(
            ActionDefinition<Wire::Page<Wire::ProfileInfo>(VaultSurface::Maybe,
                                                           VaultSurface::Limit)>{
                "profile.list",
                "Page permitted Vault profiles",
                ActionRisk::Read,
                {ActionParameter{"cursor"}, ActionParameter{"limit"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Profiles,
            Scope<Wire::Page<Wire::ProfileInfo>(VaultSurface::Maybe, VaultSurface::Limit)>),
        BindContextAction(
            ActionDefinition<Wire::ProfileInfo(std::string)>{"profile.get",
                                                             "Read one permitted Vault profile",
                                                             ActionRisk::Read,
                                                             {ActionParameter{"profile"}},
                                                             {ActionSemanticKind::Query}},
            &VaultSurface::Profile, Scope<Wire::ProfileInfo(std::string)>),
        BindContextAction(
            ActionDefinition<Wire::ProfileInfo(std::string, bool, std::string)>{
                "profile.set_enabled",
                "Enable or disable future work for a profile",
                ActionRisk::MutateReversible,
                {ActionParameter{"profile"}, ActionParameter{"enabled"},
                 ActionParameter{"expectedRevision"}}},
            &VaultSurface::EnableProfile, Scope<Wire::ProfileInfo(std::string, bool, std::string)>),
        BindContextAction(
            ActionDefinition<Wire::Admission(std::string)>{"snapshot.create",
                                                           "Start a backup for an approved profile",
                                                           ActionRisk::ExternalEffect,
                                                           {ActionParameter{"profile"}}},
            &VaultSurface::Capture, Scope<Wire::Admission(std::string), true>),
        BindContextAction(
            ActionDefinition<Wire::Page<Wire::SnapshotInfo>(std::string, VaultSurface::Maybe,
                                                            VaultSurface::Limit)>{
                "snapshot.list",
                "Page committed snapshots for a permitted profile",
                ActionRisk::Read,
                {ActionParameter{"profile"}, ActionParameter{"cursor"}, ActionParameter{"limit"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Snapshots,
            Scope<Wire::Page<Wire::SnapshotInfo>(std::string, VaultSurface::Maybe,
                                                 VaultSurface::Limit)>),
        BindContextAction(
            ActionDefinition<Wire::SnapshotInfo(std::string)>{"snapshot.get",
                                                              "Read one committed Vault snapshot",
                                                              ActionRisk::Read,
                                                              {ActionParameter{"snapshot"}},
                                                              {ActionSemanticKind::Query}},
            &VaultSurface::Snapshot, Scope<Wire::SnapshotInfo(std::string)>),
        BindContextAction(
            ActionDefinition<Wire::Page<Wire::EntryInfo>(std::string, VaultSurface::Maybe,
                                                         VaultSurface::Limit)>{
                "snapshot.entries",
                "Page file metadata in a committed snapshot",
                ActionRisk::Read,
                {ActionParameter{"snapshot"}, ActionParameter{"cursor"}, ActionParameter{"limit"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Entries,
            Scope<Wire::Page<Wire::EntryInfo>(std::string, VaultSurface::Maybe,
                                              VaultSurface::Limit)>),
        BindContextAction(
            ActionDefinition<Wire::Admission(std::string, std::string)>{
                "snapshot.compare",
                "Start an exact path comparison of two committed snapshots",
                ActionRisk::MutateReversible,
                {ActionParameter{"before"}, ActionParameter{"after"}}},
            &VaultSurface::Compare, Scope<Wire::Admission(std::string, std::string)>),
        BindContextAction(
            ActionDefinition<Wire::Admission(std::string)>{
                "snapshot.verify",
                "Start integrity verification of a committed snapshot",
                ActionRisk::MutateReversible,
                {ActionParameter{"snapshot"}}},
            &VaultSurface::Verify, Scope<Wire::Admission(std::string)>),
        BindContextAction(
            ActionDefinition<Wire::Admission(std::string, std::string, VaultSurface::Ids)>{
                "snapshot.restore",
                "Restore selected entries into an approved new-file destination",
                ActionRisk::ExternalEffect,
                {ActionParameter{"snapshot"}, ActionParameter{"destination"},
                 ActionParameter{"entries"}}},
            &VaultSurface::Restore,
            Scope<Wire::Admission(std::string, std::string, VaultSurface::Ids), false, true>),
        BindContextAction(
            ActionDefinition<Wire::Page<Wire::JobInfo>(VaultSurface::Maybe, VaultSurface::Limit)>{
                "job.list",
                "Page Vault jobs visible to this caller",
                ActionRisk::Read,
                {ActionParameter{"cursor"}, ActionParameter{"limit"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Jobs,
            Scope<Wire::Page<Wire::JobInfo>(VaultSurface::Maybe, VaultSurface::Limit)>),
        BindContextAction(
            ActionDefinition<Wire::JobInfo(std::string)>{
                "job.get",
                "Read progress or terminal state of a permitted job",
                ActionRisk::Read,
                {ActionParameter{"job"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Job, Scope<Wire::JobInfo(std::string)>),
        BindContextAction(
            ActionDefinition<Wire::JobInfo(std::string)>{
                "job.cancel",
                "Request cooperative cancellation of a permitted active job",
                ActionRisk::MutateReversible,
                {ActionParameter{"job"}}},
            &VaultSurface::Cancel, Scope<Wire::JobInfo(std::string)>),
        BindContextAction(
            ActionDefinition<Wire::JobOutcome(std::string, VaultSurface::Maybe,
                                              VaultSurface::Limit)>{
                "job.result",
                "Read the terminal outcome and a bounded result page",
                ActionRisk::Read,
                {ActionParameter{"job"}, ActionParameter{"cursor"}, ActionParameter{"limit"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Outcome,
            Scope<Wire::JobOutcome(std::string, VaultSurface::Maybe, VaultSurface::Limit)>),
        BindContextAction(
            ActionDefinition<Wire::ScheduleInfo(std::string, std::uint32_t, std::uint32_t,
                                                std::string)>{
                "schedule.define",
                "Set a daily UTC backup schedule for a permitted profile",
                ActionRisk::MutateReversible,
                {ActionParameter{"profile"},
                 ActionParameter{"hour", ActionNumericRange{std::uint64_t{0}, std::uint64_t{23}}},
                 ActionParameter{"minute", ActionNumericRange{std::uint64_t{0}, std::uint64_t{59}}},
                 ActionParameter{"expectedRevision"}}},
            &VaultSurface::DefineSchedule,
            Scope<Wire::ScheduleInfo(std::string, std::uint32_t, std::uint32_t, std::string)>),
        BindContextAction(
            ActionDefinition<Wire::Page<Wire::ScheduleInfo>(VaultSurface::Maybe,
                                                            VaultSurface::Limit)>{
                "schedule.list",
                "Page Vault schedules visible to this caller",
                ActionRisk::Read,
                {ActionParameter{"cursor"}, ActionParameter{"limit"}},
                {ActionSemanticKind::Query}},
            &VaultSurface::Schedules,
            Scope<Wire::Page<Wire::ScheduleInfo>(VaultSurface::Maybe, VaultSurface::Limit)>),
        BindContextAction(
            ActionDefinition<Wire::ScheduleInfo(std::string)>{"schedule.get",
                                                              "Read a permitted daily UTC schedule",
                                                              ActionRisk::Read,
                                                              {ActionParameter{"schedule"}},
                                                              {ActionSemanticKind::Query}},
            &VaultSurface::Schedule, Scope<Wire::ScheduleInfo(std::string)>),
        BindContextAction(
            ActionDefinition<Wire::ScheduleInfo(std::string, bool, std::string)>{
                "schedule.set_enabled",
                "Enable or disable future runs of a daily UTC schedule",
                ActionRisk::MutateReversible,
                {ActionParameter{"schedule"}, ActionParameter{"enabled"},
                 ActionParameter{"expectedRevision"}}},
            &VaultSurface::EnableSchedule,
            Scope<Wire::ScheduleInfo(std::string, bool, std::string)>));
} // namespace Parity::Vault

#endif
