#include <Parity/Actions/ActionRuntime.h>

#include "ManagedFixture.h"
#include "Repository.h"
#include "Test.h"
#include <Windows.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <psapi.h>

namespace
{
    using namespace Parity;
    using namespace Parity::Vault;
    using Parity::Testing::Require;

    template <typename T> T Take(Result<T> result)
    {
        if (!result)
        {
            throw std::runtime_error("Vault fixture error " +
                                     std::to_string(static_cast<int>(result.GetError().Code())));
        }
        return std::move(result).TakeValue();
    }

    std::string Absolute(const char* name)
    {
        const auto path = std::filesystem::absolute(name).u8string();
        return {reinterpret_cast<const char*>(path.data()), path.size()};
    }

    void Wait()
    {
        std::cout << "ready" << std::endl;
        std::string command;
        std::getline(std::cin, command);
    }

    void Run(std::string_view mode)
    {
        auto commands = Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            }));
        ActionRuntime runtime(*commands, {});
        auto& authority = *runtime.Registry().Authority();
        LocalResourceGrants grants(authority);
        const auto principal = Take(authority.Issue("fixture.owner", {}));
        using Purpose = ResourcePurpose;
        Require(grants.Grant(principal, {1}, Purpose::Read, Absolute("source")).HasValue(),
                "Source grant");
        Require(grants.Grant(principal, {2}, Purpose::RepositoryWrite, Absolute("repository"))
                    .HasValue(),
                "Repository grant");
        Require(grants.Grant(principal, {3}, Purpose::RestoreWrite, Absolute("restore")).HasValue(),
                "Restore grant");
        const auto source = Take(grants.Acquire(principal, {1}, Purpose::Read));
        const auto repo = Take(grants.Acquire(principal, {2}, Purpose::RepositoryWrite));

        if (mode == "diagnose")
        {
            std::string id;
            std::getline(std::cin, id);
            const auto report = Take(Repository::Diagnose(repo, id));
            Require(report.issue == IntegrityIssue::MissingObject, "Missing object diagnostic");
            return;
        }

        if (mode == "invalid" || mode == "busy")
        {
            const auto invalid = Repository::Open(repo);
            Require(!invalid && invalid.GetError().Code() ==
                                    (mode == "busy" ? ErrorCode::Conflict : ErrorCode::IoError),
                    "Repository refused with an unexpected result");
            return;
        }

        auto store = Take(mode == "create" ? Repository::Initialize(repo) : Repository::Open(repo));
        if (mode == "create")
        {
            Require(store.Generation() == 0 && store.Profiles().empty(), "Initial generation");
            Require(!Repository::Initialize(repo), "Existing repository accepted initialization");
            const auto profile = Take(store.SaveProfile(
                Profile{"", "fixture", {1}, {{"SKIP"}}, true}, source, store.Generation()));
            Require(store.Generation() == 1 && profile.id == store.Profiles().front().id,
                    "Saved profile identity");
            Require(!store.SaveProfile(profile, source, 0), "Stale profile revision accepted");
        }
        Require(store.Profiles().size() == 1, "Profile missing after reopen");
        const auto& profile = store.Profiles().front();
        if (mode == "managed" || mode == "managed-stop" || mode.starts_with("managed-interrupt-"))
        {
            RunManagedFixture(std::move(store), source,
                              Take(grants.Acquire(principal, {3}, Purpose::RestoreWrite)),
                              mode == "managed" ? std::string_view{} : mode);
            return;
        }
        if (mode == "recover-backup" || mode == "recover-restore")
        {
            std::string id;
            std::getline(std::cin, id);
            const auto recovered = Take(store.GetJob(id));
            Require(!recovered.resultId.empty(), "No durable operation result after restart");
            if (mode == "recover-backup")
            {
                Require(recovered.status == JobStatus::Succeeded &&
                            store.LoadSnapshot(recovered.resultId).HasValue(),
                        "Committed snapshot not recognized after interruption");
            }
            else
            {
                const auto report = Take(store.GetRestore(recovered.resultId));
                Require(recovered.status == JobStatus::Interrupted && !report.finished &&
                            report.entries.front().disposition == RestoreDisposition::Unconfirmed,
                        "Interrupted file publication was assumed confirmed");
            }
            return;
        }
        if (mode == "managed-reopen")
        {
            std::string scheduleId;
            std::string backupId;
            std::string restoreId;
            std::cin >> scheduleId >> backupId >> restoreId;
            const auto schedule = Take(store.GetSchedule(scheduleId));
            const auto backup = Take(store.GetJob(backupId));
            const auto restore = Take(store.GetJob(restoreId));
            Require(schedule.lastClaimedDay == 20002 && backup.status == JobStatus::Succeeded &&
                        restore.status == JobStatus::Succeeded && !backup.resultId.empty() &&
                        Take(store.GetRestore(restore.resultId)).finished,
                    "Reopened scheduled claim and terminal outcomes");
            return;
        }
        if (mode == "stopped-job")
        {
            std::string id;
            std::getline(std::cin, id);
            Require(Take(store.GetJob(id)).status == JobStatus::Cancelled,
                    "Orderly stop left an active job");
            return;
        }
        if (mode == "nested-conflict")
        {
            const auto view = Take(store.LoadSnapshot(store.Snapshots().back().id));
            const auto page = Take(view->Entries());
            const auto child =
                std::ranges::find(page.items, FilePath{"deep", "leaf.bin"}, &SnapshotEntry::path);
            Require(child != page.items.end(), "Nested restore fixture missing");
            const auto destination = Take(grants.Acquire(principal, {3}, Purpose::RestoreWrite));
            const auto restore =
                store.Restore(view->Summary().id, std::span(&child->id, 1), destination);
            Require(!restore && restore.GetError().Code() == ErrorCode::Conflict,
                    "Non-directory parent admitted");
            return;
        }
        if (mode == "verify" || mode == "verify-corrupt" || mode == "restore" ||
            mode == "restore-conflict" || mode == "restore-status")
        {
            if (mode == "restore-status")
            {
                std::string id;
                std::getline(std::cin, id);
                const auto prior = Take(store.GetRestore(id));
                Require(prior.finished && !prior.error && prior.entries.size() == 3 &&
                            prior.entries.front().disposition == RestoreDisposition::Published,
                        "Persisted restore receipts");
                return;
            }
            const auto view = Take(store.LoadSnapshot(store.Snapshots().back().id));
            if (mode == "verify" || mode == "verify-corrupt")
            {
                const auto checked = Take(view->Verify());
                Require(checked.issue ==
                            (mode == "verify" ? IntegrityIssue::None : IntegrityIssue::WrongDigest),
                        "Integrity reason");
                return;
            }
            const auto destination = Take(grants.Acquire(principal, {3}, Purpose::RestoreWrite));
            const auto items = Take(view->Entries());
            std::vector<std::string> selected;
            for (const auto& item : items.items)
            {
                if (item.path != FilePath{"zero"})
                {
                    selected.push_back(item.id);
                }
            }
            const auto report = store.Restore(view->Summary().id, selected, destination);
            if (mode == "restore-conflict")
            {
                Require(!report && report.GetError().Code() == ErrorCode::Conflict,
                        "Whole-selection preflight");
                return;
            }
            auto result = Take(report);
            Require(result.finished && !result.error && result.entries.size() == 3,
                    "Restore terminal outcome");
            std::cout << result.id << '\n';
            return;
        }
        if (mode == "compare" || mode == "comparison-reopen")
        {
            Require(store.Snapshots().size() == 3, "Expected three committed snapshots");
            const auto first = Take(store.ListSnapshots(profile.id, {}, 1));
            Require(first.items.size() == 1 && first.next, "First catalog page");
            const auto second = Take(store.ListSnapshots(profile.id, first.next, 2));
            Require(second.items.size() == 2 && !second.next, "Final catalog page");
            const auto view = Take(store.LoadSnapshot(first.items.front().id));
            auto page = Take(view->Entries({}, 2));
            Require(page.next && page.items.size() == 2, "First entry page");
            const auto rest = Take(view->Entries(page.next, 2));
            Require(rest.items.size() == 2 && !rest.next, "Final entry page");
            if (mode == "compare")
            {
                const auto compared =
                    Take(store.Compare(first.items.front().id, second.items.back().id));
                const auto changes = Take(compared.Changes({}, 1));
                Require(compared.Summary().modified == 1 && compared.Summary().added == 0 &&
                            compared.Summary().removed == 0 && changes.items.size() == 1 &&
                            changes.items.front().path == FilePath{"payload.bin"} && !changes.next,
                        "Only same-length changed file should appear");
                Require(!store.ListSnapshots(profile.id, first.next),
                        "Stale catalog cursor accepted");
                const auto unchanged =
                    Take(store.Compare(first.items.front().id, second.items.front().id));
                Require(Take(unchanged.Changes()).items.empty(), "Unchanged comparison");
                std::cout << compared.Summary().id << '\n';
            }
            else
            {
                std::string id;
                std::getline(std::cin, id);
                const auto compared = Take(store.LoadComparison(id));
                Require(Take(compared.Changes()).items.size() == 1, "Persisted comparison");
            }
            return;
        }
        if (mode == "abandon")
        {
            auto stage = Take(repo.BeginRepositoryFile(
                FilePath{"commit-" + std::to_string(store.Generation() + 1) + ".json"}));
            constexpr std::string_view incomplete = "interrupted manifest";
            Require(stage.Append(std::as_bytes(std::span(incomplete))).HasValue() &&
                        stage.Flush().HasValue(),
                    "Prepared interrupted stage");
            Wait();
            return;
        }
        if (mode == "inspect")
        {
            std::cout << store.Id() << ' ' << profile.id << ' ' << store.Generation() << ' '
                      << store.Snapshots().size() << '\n';
            return;
        }
        if (mode == "deny")
        {
            const auto restore = Take(grants.Acquire(principal, {3}, Purpose::RestoreWrite));
            LocalResourceGrants separate(authority);
            Require(
                separate.Grant(principal, {1}, Purpose::Read, Absolute("repository")).HasValue(),
                "Separate grant fixture");
            const auto alias = Take(separate.Acquire(principal, {1}, Purpose::Read));
            Require(!store.SaveProfile(profile, alias, store.Generation()) &&
                        !store.Backup(profile.id, alias, store.Generation()),
                    "Cross-table leases bypassed disjoint-root admission");
            std::stop_source stop;
            Require(!source.List({}, 1) && !restore.List({}, 128), "Listing bound or purpose");
            Require(!source.BeginRepositoryFile(FilePath{"denied"}) &&
                        !restore.BeginRepositoryFile(FilePath{"denied"}),
                    "Unauthorized stage");
            auto unflushed = Take(repo.BeginRepositoryFile(FilePath{"unflushed"}));
            Require(!unflushed.Publish(), "Unflushed stage published");
            auto poisoned = Take(repo.BeginRepositoryFile(FilePath{"poisoned"}));
            const std::vector<std::byte> tooLarge(64 * 1024 + 1);
            Require(!poisoned.Append(tooLarge) && !poisoned.Flush() && !poisoned.Publish(),
                    "Failed stage published");
            const auto cancel = [&](std::span<const std::byte>)
            {
                Require(!stop.stop_requested(), "Stream delivered another chunk after cancel");
                stop.request_stop();
                return Result<void>::Success();
            };
            const auto read = source.Stream(FilePath{"payload.bin"}, cancel, stop.get_token());
            Require(!read && read.GetError().Code() == ErrorCode::Cancelled,
                    "Streaming cancellation");
            const auto cancelled =
                store.Backup(profile.id, source, store.Generation(), stop.get_token());
            Require(!cancelled && cancelled.GetError().Code() == ErrorCode::Cancelled,
                    "Cancelled backup");
            Require(!store.Backup(profile.id, restore, store.Generation()), "Wrong grant");
            Require(grants.Revoke(principal, {1}), "Read grant did not revoke");
            Require(!store.Backup(profile.id, source, store.Generation()),
                    "Revoked source accepted");
            return;
        }
        const auto start = std::chrono::steady_clock::now();
        const auto backed = store.Backup(profile.id, source, store.Generation());
        if (mode == "fail")
        {
            Require(!backed, "Incomplete backup was committed");
            return;
        }
        const auto snapshot = Take(backed);
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start);
        PROCESS_MEMORY_COUNTERS memory{};
        Require(K32GetProcessMemoryInfo(GetCurrentProcess(), &memory, sizeof(memory)) != 0,
                "Process memory sample");
        std::cerr << mode << " logical_bytes=" << snapshot.logicalBytes
                  << " stored_bytes=" << snapshot.storedBytes << " elapsed_us=" << elapsed.count()
                  << " process_peak_working_set_bytes=" << memory.PeakWorkingSetSize << '\n';
        Require(store.Snapshots().back().id == snapshot.id, "Authoritative snapshot result");
        if (mode == "after")
        {
            Wait();
            return;
        }
        std::cout << store.Id() << ' ' << profile.id << ' ' << snapshot.id << ' '
                  << snapshot.generation << ' ' << snapshot.storedBytes << '\n';
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Expected a fixture mode");
        Run(argv[1]);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
