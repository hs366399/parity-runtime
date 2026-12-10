#include "ManagedFixture.h"

#include <Parity/Application/ManagedApplication.h>

#include "JobService.h"
#include "Test.h"
#include <Windows.h>
#include <algorithm>
#include <filesystem>
#include <iostream>

namespace Parity::Vault
{
    namespace
    {
        using namespace std::chrono;
        using Testing::Require;

        template <typename T> T Take(Result<T> result)
        {
            Require(result.HasValue(), "Vault fixture call failed");
            return std::move(result).TakeValue();
        }

        struct Fixture
        {
            std::optional<Repository> catalog;
            ResourceLease source;
            ResourceLease destination;
            sys_seconds wall{days{20000} + minutes{11}};
            std::string schedule;
            std::string scheduledJob;
            std::string finalJob;
            std::uint64_t idleTurns = 0;
            std::string_view interruption;
        };

        Fixture* current = nullptr;

        class VaultModule final : public ManagedApplicationModule
        {
        public:
            explicit VaultModule(Fixture& fixture)
                : ManagedApplicationModule({ActionPolicy{}, StateDomainLimits{}}), fixture_(fixture)
            {
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                auto service = std::make_unique<JobService>(
                    std::move(*fixture_.catalog),
                    [this](ResourceId id)
                    {
                        Require(fixture_.source.Permits(id, ResourcePurpose::Read),
                                "Schedule source id");
                        return Result<ResourceLease>::Success(fixture_.source);
                    },
                    [this]
                    {
                        return fixture_.wall;
                    });
                jobs_ = service.get();
                fixture_.catalog.reset();
                profile_ = jobs_->Catalog().Profiles().front().id;
                first_ = jobs_->Catalog().Snapshots().front().id;
                if (!fixture_.interruption.empty())
                {
                    return context.App().AddService(std::move(service));
                }
                const auto schedule = Take(jobs_->Catalog().SaveSchedule(
                    DailySchedule{"", profile_, 12, true, -1}, jobs_->Catalog().Generation()));
                fixture_.schedule = schedule.id;
                return context.App().AddService(std::move(service));
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext& context) override
            {
                using Work = Result<ApplicationWork>;
                const auto publication = jobs_->PublishReady();
                if (!publication)
                {
                    return Work::Failure(publication.GetError());
                }
                if (!fixture_.interruption.empty())
                {
                    return InterruptedFixture();
                }
                if (phase_ == 0)
                {
                    currentJob_ =
                        Take(jobs_->Submit({JobKind::Backup, profile_, {}, {}}, fixture_.source))
                            .id;
                    Require(!jobs_->Submit({JobKind::Verify, first_, {}, {}}),
                            "Overlapping job admitted");
                    Require(jobs_->Cancel(currentJob_).HasValue(), "Cancellation not requested");
                    Require(Take(jobs_->Status(currentJob_)).status == JobStatus::Cancelling,
                            "Cancelling status missing");
                    Require(Take(jobs_->Catalog().ListSnapshots(profile_)).items.size() >= 1,
                            "Owner queries were blocked by a worker");
                    fixture_.wall = sys_seconds(days{20000} + minutes{12});
                    Require(jobs_->PollSchedules(fixture_.wall).HasValue(),
                            "Busy occurrence failed");
                    ++phase_;
                    return Work::Success(ApplicationWork::Idle);
                }
                if (phase_ == 6)
                {
                    ++fixture_.idleTurns;
                    return Work::Success(idleDone_ ? ApplicationWork::Stop : ApplicationWork::Idle);
                }
                if (!publication.Value())
                {
                    if (phase_ == 2)
                    {
                        const auto progress = Take(jobs_->Status(currentJob_));
                        if (progress.status == JobStatus::Running && progress.progress.items > 0)
                        {
                            const auto reads =
                                Take(jobs_->Catalog().ListSnapshots(profile_, {}, 2));
                            Require(!reads.items.empty(), "Concurrent committed snapshot query");
                            sawProgress_ = true;
                        }
                    }
                    return Work::Success(ApplicationWork::Idle);
                }

                const auto terminal = Take(jobs_->Status(currentJob_));
                if (phase_ == 1)
                {
                    Require(terminal.status == JobStatus::Cancelled,
                            "Cancelled job did not settle");
                    Require(jobs_->PollSchedules(fixture_.wall).HasValue(),
                            "Busy occurrence recheck");
                    auto schedule = Take(jobs_->Catalog().GetSchedule(fixture_.schedule));
                    Require(schedule.lastClaimedDay == -1, "Busy occurrence was replayed");
                    fixture_.wall = sys_seconds(days{20001} + minutes{13});
                    Require(jobs_->PollSchedules(fixture_.wall).HasValue(),
                            "Missed occurrence check");
                    Require(Take(jobs_->Catalog().ListJobs()).items.size() == 1,
                            "Missed occurrence replay");
                    fixture_.wall = sys_seconds(days{20002} + minutes{12});
                    scheduledStart_ = steady_clock::now();
                    Require(jobs_->PollSchedules(fixture_.wall).HasValue(),
                            "Scheduled job admission");
                    const auto jobs = Take(jobs_->Catalog().ListJobs());
                    Require(jobs.items.size() == 2, "Scheduled job absent");
                    currentJob_ = jobs.items.back().id;
                    fixture_.scheduledJob = currentJob_;
                }
                else if (phase_ == 2)
                {
                    Require(terminal.status == JobStatus::Succeeded && !terminal.resultId.empty(),
                            "Scheduled backup did not commit");
                    Require(sawProgress_, "No live progress alongside owner queries");
                    std::cerr << "vault_managed_backup_us="
                              << duration_cast<microseconds>(steady_clock::now() - scheduledStart_)
                                     .count()
                              << " items=" << terminal.progress.items
                              << " bytes=" << terminal.progress.bytes << '\n';
                    captured_ = terminal.resultId;
                    fixture_.wall = sys_seconds(days{20001} + minutes{12});
                    Require(jobs_->PollSchedules(fixture_.wall).HasValue(), "Backward clock check");
                    fixture_.wall = sys_seconds(days{20002} + minutes{12} + seconds{30});
                    Require(jobs_->PollSchedules(fixture_.wall).HasValue(),
                            "Duplicate schedule check");
                    Require(Take(jobs_->Catalog().ListJobs()).items.size() == 2,
                            "Duplicate backup after backward adjustment");
                    currentJob_ = Take(jobs_->Submit({JobKind::Compare, first_, captured_, {}})).id;
                }
                else if (phase_ == 3)
                {
                    Require(terminal.status == JobStatus::Succeeded, "Managed comparison");
                    const auto comparison =
                        Take(jobs_->Catalog().LoadComparison(terminal.resultId));
                    const auto firstPage = Take(comparison.Changes());
                    const auto finalPage = Take(comparison.Changes(firstPage.next));
                    Require(comparison.Summary().modified == 1 &&
                                comparison.Summary().added == 22 &&
                                comparison.Summary().removed == 1 && firstPage.items.size() == 16 &&
                                firstPage.next && finalPage.items.size() == 8 && !finalPage.next,
                            "Paged exact-path comparison");
                    currentJob_ = Take(jobs_->Submit({JobKind::Verify, captured_, {}, {}})).id;
                }
                else if (phase_ == 4)
                {
                    Require(terminal.status == JobStatus::Succeeded &&
                                terminal.progress.items >= 1 &&
                                terminal.integrity == IntegrityIssue::None,
                            "Managed verification");
                    const auto view = Take(jobs_->Catalog().LoadSnapshot(captured_));
                    currentJob_ =
                        Take(jobs_->Submit({JobKind::Restore,
                                            captured_,
                                            {},
                                            {EntryId(*view, FilePath{"zero"}),
                                             EntryId(*view, FilePath{"deep", "leaf.bin"})}},
                                           fixture_.destination))
                            .id;
                    fixture_.finalJob = currentJob_;
                }
                else if (phase_ == 5)
                {
                    Require(terminal.status == JobStatus::Succeeded &&
                                Take(jobs_->Catalog().GetRestore(terminal.resultId)).finished,
                            "Managed restoration");
                    GetProcessTimes(GetCurrentProcess(), &creation_, &exit_, &kernel_, &user_);
                    const auto idleStarted = steady_clock::now();
                    Take(context.App().ScheduleAt(
                        context.App().Now() + milliseconds(160),
                        [this, idleStarted]
                        {
                            FILETIME kernel{}, user{};
                            Require(GetProcessTimes(GetCurrentProcess(), &creation_, &exit_,
                                                    &kernel, &user) != 0,
                                    "Idle CPU sample failed");
                            const auto ticks = [](const FILETIME& time)
                            {
                                return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) |
                                       time.dwLowDateTime;
                            };
                            std::cerr
                                << "vault_idle_wall_ms="
                                << duration_cast<milliseconds>(steady_clock::now() - idleStarted)
                                       .count()
                                << " cpu_100ns="
                                << ticks(kernel) - ticks(kernel_) + ticks(user) - ticks(user_)
                                << '\n';
                            idleDone_ = true;
                            return Result<void>::Success();
                        }));
                }
                ++phase_;
                return Work::Success(ApplicationWork::Idle);
            }

            static std::string EntryId(const SnapshotView& snapshot, const FilePath& path)
            {
                std::optional<Cursor> cursor;
                do
                {
                    auto page = Take(snapshot.Entries(cursor));
                    const auto entry = std::ranges::find(page.items, path, &SnapshotEntry::path);
                    if (entry != page.items.end())
                    {
                        return entry->id;
                    }
                    cursor = std::move(page.next);
                } while (cursor);
                throw std::runtime_error("Expected a restore entry");
            }

            Result<ApplicationWork> InterruptedFixture()
            {
                const bool backup = fixture_.interruption == "managed-interrupt-backup";
                if (currentJob_.empty())
                {
                    originalCount_ = jobs_->Catalog().Snapshots().size();
                    if (backup)
                    {
                        currentJob_ = Take(jobs_->Submit({JobKind::Backup, profile_, {}, {}},
                                                         fixture_.source))
                                          .id;
                    }
                    else if (fixture_.interruption == "managed-stop")
                    {
                        fixture_.finalJob = Take(jobs_->Submit({JobKind::Backup, profile_, {}, {}},
                                                               fixture_.source))
                                                .id;
                        return Result<ApplicationWork>::Success(ApplicationWork::Stop);
                    }
                    else
                    {
                        const auto& latest = jobs_->Catalog().Snapshots().back();
                        const auto snapshot = Take(jobs_->Catalog().LoadSnapshot(latest.id));
                        currentJob_ = Take(jobs_->Submit({JobKind::Restore,
                                                          latest.id,
                                                          {},
                                                          {EntryId(*snapshot, FilePath{"zero"})}},
                                                         fixture_.destination))
                                          .id;
                    }
                }
                // A worker still needs an owner turn to record its next receipt or terminal.
                const bool published = backup
                                           ? jobs_->Catalog().Snapshots().size() != originalCount_
                                           : std::filesystem::exists("restore/zero");
                if (published)
                {
                    if (!backup)
                    {
                        const auto report = Take(jobs_->Catalog().GetRestore(currentJob_));
                        Require(report.entries.front().disposition ==
                                    RestoreDisposition::Unconfirmed,
                                "Restore receipt was already committed");
                    }
                    Require(Take(jobs_->Status(currentJob_)).status == JobStatus::Running,
                            "Terminal result was already published");
                    std::cout << "ready " << currentJob_ << std::endl;
                    std::string release;
                    std::getline(std::cin, release);
                    return Result<ApplicationWork>::Success(ApplicationWork::Stop);
                }
                return Result<ApplicationWork>::Success(ApplicationWork::Idle);
            }

            Fixture& fixture_;
            JobService* jobs_ = nullptr;
            int phase_ = 0;
            bool idleDone_ = false;
            std::string currentJob_;
            std::string profile_;
            std::string first_;
            std::string captured_;
            FILETIME creation_{}, exit_{}, kernel_{}, user_{};
            std::size_t originalCount_ = 0;
            bool sawProgress_ = false;
            steady_clock::time_point scheduledStart_{};
        };

        Result<ApplicationDefinition> CreateFixture()
        {
            return Result<ApplicationDefinition>::Success(ApplicationDefinition{
                {"Vault managed fixture"}, std::make_unique<VaultModule>(*current)});
        }
    } // namespace

    void RunManagedFixture(Repository repository, ResourceLease source, ResourceLease destination,
                           std::string_view interruption)
    {
        Fixture fixture{std::move(repository), source, destination};
        fixture.interruption = interruption;
        current = &fixture;
        Application app;
        Require(app.Start(CreateFixture, ApplicationLaunchMode::Headless).HasValue(),
                "Vault app start");
        Require(app.Run().HasValue(), "Vault app run");
        current = nullptr;
        Require(fixture.idleTurns <= 3, "Idle Vault polled the owner loop");
        if (interruption.empty())
        {
            std::cout << fixture.schedule << ' ' << fixture.scheduledJob << ' ' << fixture.finalJob
                      << '\n';
        }
        else if (interruption == "managed-stop")
        {
            std::cout << fixture.finalJob << '\n';
        }
    }
} // namespace Parity::Vault
