#include "VaultSurface.h"

#include <Parity/Core/Detail/Utf8.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <limits>
#include <nlohmann/json.hpp>

namespace Parity::Vault
{
    namespace
    {
        using Json = nlohmann::json;
        constexpr std::string_view ServiceActor = "vault.service";
        constexpr std::string_view SchedulerActor = "vault.scheduler";
        constexpr std::string_view CursorAlphabet =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

        template <typename T> Result<T> Reject(ErrorCode code, std::string_view reason = {})
        {
            return Result<T>::Failure(reason.empty() ? Error::Builtin(code)
                                                     : Error(code, {}, {}, reason));
        }

        std::optional<std::uint64_t> Decimal(std::string_view text)
        {
            if (text.empty() || (text.size() > 1 && text.front() == '0'))
            {
                return {};
            }
            std::uint64_t result = 0;
            const auto digits = std::from_chars(text.data(), text.data() + text.size(), result);
            return digits.ec == std::errc{} && digits.ptr == text.data() + text.size()
                       ? std::optional(result)
                       : std::nullopt;
        }

        std::string RelativeName(const FilePath& path)
        {
            std::string name;
            for (const auto& part : path)
            {
                if (!name.empty())
                {
                    name.push_back('/');
                }
                name.append(part);
            }
            return name;
        }

        bool SafeExclusion(const FilePath& path)
        {
            if (path.empty() || path.size() > 48 || RelativeName(path).size() > 2048)
            {
                return false;
            }
            return std::ranges::all_of(path,
                                       [](const auto& leaf)
                                       {
                                           return !leaf.empty() && leaf != "." && leaf != ".." &&
                                                  leaf.find_first_of("\\/:*?\"<>|") ==
                                                      std::string::npos &&
                                                  !leaf.ends_with('.') && !leaf.ends_with(' ') &&
                                                  Detail::IsValidUtf8(leaf) &&
                                                  std::ranges::none_of(leaf,
                                                                       [](unsigned char ch)
                                                                       {
                                                                           return ch < 32;
                                                                       });
                                       });
        }

        std::string Token(std::string_view actor, const Cursor& cursor)
        {
            const auto json = Json::array({actor, cursor.repository, cursor.view, cursor.revision,
                                           cursor.afterId, cursor.afterPath})
                                  .dump();
            std::string out;
            out.reserve((json.size() * 4 + 2) / 3);
            unsigned bits = 0;
            unsigned accumulator = 0;
            for (const auto ch : json)
            {
                accumulator = (accumulator << 8) | static_cast<unsigned char>(ch);
                bits += 8;
                while (bits >= 6)
                {
                    bits -= 6;
                    out.push_back(CursorAlphabet[(accumulator >> bits) & 63U]);
                }
            }
            if (bits)
            {
                out.push_back(CursorAlphabet[(accumulator << (6 - bits)) & 63U]);
            }
            return out;
        }

        Result<std::optional<Cursor>> ReadCursor(std::string_view actor,
                                                 const VaultSurface::Maybe& token)
        {
            using Out = Result<std::optional<Cursor>>;
            if (!token)
            {
                return Out::Success(std::optional<Cursor>{});
            }
            if (token->empty() || token->size() > 4096 || token->size() % 4 == 1)
            {
                return Reject<std::optional<Cursor>>(ErrorCode::InvalidArguments);
            }
            std::string text;
            text.reserve(token->size() * 3 / 4);
            unsigned bits = 0;
            unsigned accumulator = 0;
            for (const char ch : *token)
            {
                const auto value = CursorAlphabet.find(ch);
                if (value == CursorAlphabet.npos)
                {
                    return Reject<std::optional<Cursor>>(ErrorCode::InvalidArguments);
                }
                accumulator = (accumulator << 6) | static_cast<unsigned>(value);
                bits += 6;
                if (bits >= 8)
                {
                    bits -= 8;
                    text.push_back(static_cast<char>((accumulator >> bits) & 255U));
                }
            }
            const auto fit = [](int depth, Json::parse_event_t, Json&)
            {
                return depth <= 3;
            };
            const auto json = Json::parse(text, fit, false);
            if (!json.is_array() || json.size() != 6 || !json[0].is_string() ||
                json[0].get_ref<const std::string&>() != actor || !json[3].is_number_unsigned())
            {
                return Reject<std::optional<Cursor>>(ErrorCode::InvalidArguments);
            }
            try
            {
                Cursor cursor{json[1].get<std::string>(), json[2].get<std::string>(),
                              json[3].get<std::uint64_t>(), json[4].get<std::string>(),
                              json[5].get<FilePath>()};
                if (Token(actor, cursor) != *token)
                {
                    return Reject<std::optional<Cursor>>(ErrorCode::InvalidArguments);
                }
                return Out::Success(std::optional<Cursor>(std::move(cursor)));
            }
            catch (const Json::exception&)
            {
                return Reject<std::optional<Cursor>>(ErrorCode::InvalidArguments);
            }
        }

        bool SameView(const Cursor& cursor, std::string_view repo, std::string_view key,
                      std::uint64_t revision)
        {
            return cursor.repository == repo && cursor.view == key && cursor.revision == revision;
        }

        std::size_t PageSize(VaultSurface::Limit limit, std::size_t transportCap = 16)
        {
            const auto requested = limit.value_or(static_cast<std::uint32_t>(transportCap));
            return requested > 16 ? 0 : (std::min)(std::size_t(requested), transportCap);
        }

        template <typename Row, typename Item, typename CanRead, typename Convert>
        Result<Wire::Page<Row>> ScopedPage(std::span<const Item> inputs, std::string_view actor,
                                           std::string_view repo, std::string key,
                                           std::uint64_t revision, const VaultSurface::Maybe& token,
                                           std::size_t limit, CanRead canRead, Convert convert)
        {
            using Out = Result<Wire::Page<Row>>;
            if (!limit)
            {
                return Reject<Wire::Page<Row>>(ErrorCode::InvalidArguments);
            }
            const auto decoded = ReadCursor(actor, token);
            if (!decoded)
            {
                return Out::Failure(decoded.GetError());
            }
            auto first = inputs.begin();
            if (const auto& cursor = decoded.Value())
            {
                if (!SameView(*cursor, repo, key, revision) || !cursor->afterPath.empty())
                {
                    return Reject<Wire::Page<Row>>(ErrorCode::Conflict, "stale_cursor");
                }
                first = std::ranges::find(inputs, cursor->afterId, &Item::id);
                if (first == inputs.end() || !canRead(*first))
                {
                    return Reject<Wire::Page<Row>>(ErrorCode::NotFound);
                }
                ++first;
            }
            Wire::Page<Row> page;
            page.revision = std::to_string(revision);
            for (; first != inputs.end(); ++first)
            {
                if (!canRead(*first))
                {
                    continue;
                }
                if (page.items.size() == limit)
                {
                    page.cursor = Token(
                        actor, Cursor{std::string(repo), key, revision, page.items.back().id, {}});
                    break;
                }
                page.items.push_back(convert(*first));
            }
            return Out::Success(std::move(page));
        }

        Wire::ProfileInfo ProfileRow(const Vault::Profile& profile, std::uint64_t revision)
        {
            return {profile.id, profile.name, std::to_string(profile.source.value), profile.enabled,
                    std::to_string(revision)};
        }

        Wire::SnapshotInfo SnapshotRow(const Vault::Snapshot& snapshot)
        {
            return {snapshot.id,
                    snapshot.profile,
                    std::to_string(snapshot.files),
                    std::to_string(snapshot.directories),
                    std::to_string(snapshot.logicalBytes),
                    std::to_string(snapshot.storedBytes),
                    std::to_string(snapshot.created)};
        }

        Wire::EntryInfo EntryRow(const SnapshotEntry& entry)
        {
            return {entry.id,        RelativeName(entry.path),
                    entry.directory, std::to_string(entry.size),
                    entry.digest,    std::to_string(entry.lastWrite)};
        }

        Wire::JobInfo JobRow(const JobRecord& job)
        {
            constexpr std::array operation{"backup", "compare", "verify", "restore"};
            constexpr std::array status{"running", "cancelling", "succeeded",
                                        "failed",  "cancelled",  "interrupted"};
            constexpr std::array integrity{"none",         "catalog",      "missing_object",
                                           "wrong_length", "wrong_digest", "unavailable"};
            return {job.id,
                    operation.at(static_cast<std::size_t>(job.request.kind)),
                    status.at(static_cast<std::size_t>(job.status)),
                    std::to_string(job.progress.items),
                    std::to_string(job.progress.bytes),
                    job.resultId,
                    job.error ? std::to_string(static_cast<unsigned>(*job.error)) : std::string{},
                    integrity.at(static_cast<std::size_t>(job.integrity))};
        }

        Wire::ScheduleInfo ScheduleRow(const DailySchedule& schedule, std::uint64_t revision,
                                       bool profileEnabled)
        {
            using namespace std::chrono;
            const auto now = floor<seconds>(system_clock::now());
            auto day = floor<days>(now);
            if (day + minutes(schedule.utcMinute) <= now)
            {
                day += days{1};
            }
            day = (std::max)(day, sys_days(days(schedule.lastClaimedDay + 1)));
            const auto next = time_point_cast<seconds>(day + minutes(schedule.utcMinute));
            return {schedule.id,
                    schedule.profile,
                    schedule.utcMinute / 60,
                    schedule.utcMinute % 60,
                    schedule.enabled,
                    std::to_string(schedule.lastClaimedDay),
                    schedule.enabled && profileEnabled
                        ? std::to_string(next.time_since_epoch().count())
                        : "",
                    std::to_string(revision)};
        }
    } // namespace

    VaultSurface::VaultSurface(ActionAuthority& authority, VaultPolicy policy)
        : authority_(authority), policy_(std::move(policy)), grants_(authority)
    {
    }

    Result<ResourceLease> VaultSurface::ServiceRepository()
    {
        auto service = authority_.Issue(ServiceActor, {});
        auto scheduler = authority_.Issue(SchedulerActor, {});
        if (!service || !scheduler)
        {
            return Reject<ResourceLease>(ErrorCode::Conflict);
        }
        local_ = std::move(scheduler).TakeValue();
        service_ = std::move(service).TakeValue();
        auto repository = Acquire(service_, RepositoryResource, ResourcePurpose::RepositoryWrite);
        if (!repository)
        {
            return repository;
        }
        for (const auto& root : policy_.roots)
        {
            const auto checked = Acquire(service_, root.id, root.purpose);
            if (!checked)
            {
                return Reject<ResourceLease>(ErrorCode::InvalidArguments,
                                             "vault_invalid_grant_root");
            }
        }
        return repository;
    }

    void VaultSurface::Attach(JobService& jobs) noexcept
    {
        jobs_ = &jobs;
    }

    void VaultSurface::SetAgent(ActionPrincipal principal)
    {
        agent_ = std::move(principal);
    }

    void VaultSurface::RememberLocal(const ActionPrincipal& principal)
    {
        if (authority_.VerifiedId(principal) == LocalActor)
        {
            local_ = principal;
        }
    }

    const VaultPolicy& VaultSurface::Policy() const noexcept
    {
        return policy_;
    }

    Result<std::uint64_t> VaultSurface::CurrentRevision() const
    {
        return jobs_ ? Result<std::uint64_t>::Success(jobs_->Catalog().Generation())
                     : Reject<std::uint64_t>(ErrorCode::Unavailable);
    }

    Result<Wire::Admission> VaultSurface::Terminal(std::string_view job) const
    {
        const auto status = jobs_->Status(job);
        if (!status || status->actor != LocalActor)
        {
            return Reject<Wire::Admission>(ErrorCode::NotFound);
        }
        std::optional<Wire::JobInfo> terminal;
        if (status->status != JobStatus::Running && status->status != JobStatus::Cancelling)
        {
            terminal = JobRow(status.Value());
        }
        return Result<Wire::Admission>::Success(Wire::Admission{status->id, std::move(terminal)});
    }

    const RootPolicy* VaultSurface::PolicyFor(ResourceId id, ResourcePurpose purpose,
                                              std::string_view actor) const
    {
        const auto found = std::ranges::find_if(policy_.roots,
                                                [&](const RootPolicy& root)
                                                {
                                                    return root.id == id &&
                                                           root.purpose == purpose &&
                                                           (actor != AgentActor || root.agent);
                                                });
        return found == policy_.roots.end() ? nullptr : &*found;
    }

    Result<ResourceLease> VaultSurface::Acquire(const ActionPrincipal& principal, ResourceId id,
                                                ResourcePurpose purpose)
    {
        const auto actor = authority_.VerifiedId(principal);
        if (actor.empty())
        {
            return Reject<ResourceLease>(ErrorCode::NotFound);
        }
        const auto* root = PolicyFor(id, purpose, actor);
        const auto* path = root ? &root->path
                           : id == RepositoryResource && purpose == ResourcePurpose::RepositoryWrite
                               ? &policy_.repository
                               : nullptr;
        if (!path)
        {
            return Reject<ResourceLease>(ErrorCode::NotFound);
        }
        auto lease = grants_.Acquire(principal, id, purpose);
        if (lease)
        {
            return lease;
        }
        const auto granted = grants_.Grant(principal, id, purpose, *path);
        return granted ? grants_.Acquire(principal, id, purpose)
                       : Reject<ResourceLease>(ErrorCode::NotFound);
    }

    Result<void> VaultSurface::Available(const InvocationContext& context, bool backup,
                                         bool restore) const
    {
        const auto actor = authority_.VerifiedId(context.principal);
        if ((actor != LocalActor && actor != AgentActor) || (actor == AgentActor && !policy_.mcp) ||
            (backup && actor == AgentActor && !policy_.agentBackup) ||
            (restore && !(actor == AgentActor ? policy_.agentRestore : policy_.localRestore)))
        {
            return Reject<void>(ErrorCode::PermissionDenied, "vault_policy_denied");
        }
        return Result<void>::Success();
    }

    Result<void> VaultSurface::Approve(const ActionId& action,
                                       const InvocationContext& context) const
    {
        if (action.Text() == "snapshot.create")
        {
            return Available(context, true, false);
        }
        if (action.Text() == "snapshot.restore")
        {
            return Available(context, false, true);
        }
        return Reject<void>(ErrorCode::PermissionDenied, "vault_policy_denied");
    }

    Result<VaultSurface::Caller> VaultSurface::Check(const InvocationContext& context)
    {
        const auto available = Available(context, false, false);
        if (!jobs_)
        {
            return Reject<Caller>(ErrorCode::InvalidArguments, "vault_config_required");
        }
        if (!available)
        {
            return Reject<Caller>(ErrorCode::NotFound);
        }
        auto repo =
            Acquire(context.principal, RepositoryResource, ResourcePurpose::RepositoryWrite);
        if (!repo || !jobs_->Catalog().AllowsCaller(repo.Value()))
        {
            return Reject<Caller>(ErrorCode::NotFound);
        }
        RememberLocal(context.principal);
        return Result<Caller>::Success(Caller{context.principal,
                                              std::string(authority_.VerifiedId(context.principal)),
                                              std::move(repo).TakeValue()});
    }

    Result<JobService::ScheduledAccess> VaultSurface::ResolveSchedule(const DailySchedule& schedule,
                                                                      ResourceId source)
    {
        const bool agent = schedule.actor == AgentActor;
        if ((!agent && !schedule.actor.empty() && schedule.actor != LocalActor) ||
            (agent && !(policy_.mcp && policy_.agentWrite && policy_.agentBackup)))
        {
            return Reject<JobService::ScheduledAccess>(ErrorCode::NotFound);
        }
        const auto& principal = agent ? agent_ : local_;
        const auto* policy = PolicyFor(source, ResourcePurpose::Read, schedule.actor);
        const auto profile = jobs_->Catalog().GetProfile(schedule.profile);
        if (!policy || !profile ||
            !std::ranges::all_of(policy->exclusions,
                                 [&](const FilePath& path)
                                 {
                                     return std::ranges::find(profile->exclusions, path) !=
                                            profile->exclusions.end();
                                 }))
        {
            return Reject<JobService::ScheduledAccess>(ErrorCode::NotFound);
        }
        if (schedule.actor.empty())
        {
            auto legacy = Acquire(service_, source, ResourcePurpose::Read);
            return legacy ? Result<JobService::ScheduledAccess>::Success(
                                JobService::ScheduledAccess{std::move(legacy).TakeValue(), {}})
                          : Result<JobService::ScheduledAccess>::Failure(legacy.GetError());
        }
        auto repository = Acquire(principal, RepositoryResource, ResourcePurpose::RepositoryWrite);
        auto read = Acquire(principal, source, ResourcePurpose::Read);
        if (!read || !repository)
        {
            return Reject<JobService::ScheduledAccess>(ErrorCode::NotFound);
        }
        return Result<JobService::ScheduledAccess>::Success(JobService::ScheduledAccess{
            std::move(read).TakeValue(), std::move(repository).TakeValue()});
    }

    bool VaultSurface::CanRead(const Caller& caller, const Vault::Profile& profile) const
    {
        return PolicyFor(profile.source, ResourcePurpose::Read, caller.actor) != nullptr;
    }

    bool VaultSurface::CanReadSnapshot(const Caller& caller, std::string_view id) const
    {
        const auto snapshots = jobs_->Catalog().Snapshots();
        const auto snapshot = std::ranges::find(snapshots, id, &Vault::Snapshot::id);
        if (snapshot == snapshots.end())
        {
            return false;
        }
        const auto profile = jobs_->Catalog().GetProfile(snapshot->profile);
        return profile && CanRead(caller, profile.Value());
    }

    bool VaultSurface::CanReadJob(const Caller& caller, const JobRecord& job) const
    {
        if (caller.actor != job.actor &&
            !(caller.actor == LocalActor && (job.actor.empty() || policy_.operatorObserveAgent)))
        {
            return false;
        }
        if (job.request.kind == JobKind::Backup)
        {
            const auto profile = jobs_->Catalog().GetProfile(job.request.subject);
            return profile && CanRead(caller, profile.Value());
        }
        return CanReadSnapshot(caller, job.request.subject) &&
               (job.request.kind != JobKind::Compare ||
                CanReadSnapshot(caller, job.request.target));
    }

    bool VaultSurface::CanReadSchedule(const Caller& caller, const DailySchedule& schedule) const
    {
        const auto profile = jobs_->Catalog().GetProfile(schedule.profile);
        return profile && CanRead(caller, profile.Value()) &&
               (caller.actor == schedule.actor ||
                (caller.actor == LocalActor && schedule.actor.empty()));
    }

    Result<std::uint64_t> VaultSurface::Revision(std::string_view expected) const
    {
        const auto parsed = Decimal(expected);
        if (!parsed)
        {
            return Reject<std::uint64_t>(ErrorCode::InvalidArguments);
        }
        return *parsed == jobs_->Catalog().Generation()
                   ? Result<std::uint64_t>::Success(*parsed)
                   : Reject<std::uint64_t>(ErrorCode::Conflict, "stale_revision");
    }

    Result<Wire::Admission> VaultSurface::StartJob(const Caller& caller, JobRequest request,
                                                   std::optional<ResourceLease> resource)
    {
        auto issued =
            jobs_->Submit(std::move(request), std::move(resource), caller.repository, caller.actor);
        return issued ? Result<Wire::Admission>::Success(Wire::Admission{std::move(issued->id), {}})
                      : Result<Wire::Admission>::Failure(issued.GetError());
    }

    Result<Wire::RepoInfo> VaultSurface::Status(const InvocationContext& context, std::stop_token)
    {
        return WithCaller<Wire::RepoInfo>(
            context,
            [&](const Caller& caller)
            {
                auto& repo = jobs_->Catalog();
                const auto snapshots =
                    std::ranges::count_if(repo.Snapshots(),
                                          [&](const Vault::Snapshot& snapshot)
                                          {
                                              const auto profile =
                                                  repo.GetProfile(snapshot.profile);
                                              return profile && CanRead(caller, profile.Value());
                                          });
                return Result<Wire::RepoInfo>::Success(
                    Wire::RepoInfo{std::string(repo.Id()), 1, std::to_string(repo.Generation()),
                                   std::to_string(snapshots)});
            });
    }

    Result<Wire::ProfileInfo> VaultSurface::DefineProfile(const InvocationContext& context,
                                                          std::stop_token, std::string name,
                                                          std::string source, Paths exclusions,
                                                          std::string expectedRevision,
                                                          Maybe profile)
    {
        return WithCaller<Wire::ProfileInfo>(
            context,
            [&](const Caller& caller) -> Result<Wire::ProfileInfo>
            {
                const auto revision = Revision(expectedRevision);
                if (!revision)
                {
                    return Result<Wire::ProfileInfo>::Failure(revision.GetError());
                }
                const auto sourceId = Decimal(source);
                if (!sourceId || !*sourceId || exclusions.size() > 32 ||
                    !std::ranges::all_of(exclusions, SafeExclusion) ||
                    Json(exclusions).dump().size() > 3000)
                {
                    return Reject<Wire::ProfileInfo>(ErrorCode::InvalidArguments);
                }
                auto& repo = jobs_->Catalog();
                const auto* policy =
                    PolicyFor(ResourceId{*sourceId}, ResourcePurpose::Read, caller.actor);
                if (!policy)
                {
                    return Reject<Wire::ProfileInfo>(ErrorCode::NotFound);
                }
                auto lease = Acquire(caller.principal, policy->id, ResourcePurpose::Read);
                if (!lease)
                {
                    return Result<Wire::ProfileInfo>::Failure(lease.GetError());
                }
                for (const auto& mandatory : policy->exclusions)
                {
                    if (std::ranges::find(exclusions, mandatory) == exclusions.end())
                    {
                        exclusions.push_back(mandatory);
                    }
                }
                bool enabled = true;
                if (profile)
                {
                    const auto old = repo.GetProfile(*profile);
                    if (!old || !CanRead(caller, old.Value()))
                    {
                        return Reject<Wire::ProfileInfo>(ErrorCode::NotFound);
                    }
                    enabled = old->enabled;
                }
                const auto saved =
                    repo.SaveProfile(Vault::Profile{profile.value_or(""), std::move(name),
                                                    policy->id, std::move(exclusions), enabled},
                                     lease.Value(), revision.Value(), &caller.repository);
                return saved ? Result<Wire::ProfileInfo>::Success(
                                   ProfileRow(saved.Value(), repo.Generation()))
                             : Result<Wire::ProfileInfo>::Failure(saved.GetError());
            });
    }

    Result<Wire::Page<Wire::ProfileInfo>> VaultSurface::Profiles(const InvocationContext& context,
                                                                 std::stop_token, Maybe cursor,
                                                                 Limit limit)
    {
        return WithCaller<Wire::Page<Wire::ProfileInfo>>(
            context,
            [&](const Caller& caller)
            {
                auto& repo = jobs_->Catalog();
                return ScopedPage<Wire::ProfileInfo>(
                    repo.Profiles(), caller.actor, repo.Id(), "profiles", repo.Generation(), cursor,
                    PageSize(limit),
                    [&](const Vault::Profile& value)
                    {
                        return CanRead(caller, value);
                    },
                    [&](const Vault::Profile& value)
                    {
                        return ProfileRow(value, repo.Generation());
                    });
            });
    }

    Result<Wire::ProfileInfo> VaultSurface::Profile(const InvocationContext& context,
                                                    std::stop_token, std::string profile)
    {
        return WithCaller<Wire::ProfileInfo>(
            context,
            [&](const Caller& caller)
            {
                const auto& repo = jobs_->Catalog();
                const auto value = repo.GetProfile(profile);
                return value && CanRead(caller, value.Value())
                           ? Result<Wire::ProfileInfo>::Success(
                                 ProfileRow(value.Value(), repo.Generation()))
                           : Reject<Wire::ProfileInfo>(ErrorCode::NotFound);
            });
    }

    Result<Wire::ProfileInfo> VaultSurface::EnableProfile(const InvocationContext& context,
                                                          std::stop_token, std::string profile,
                                                          bool enabled,
                                                          std::string expectedRevision)
    {
        return WithCaller<Wire::ProfileInfo>(
            context,
            [&](const Caller& caller) -> Result<Wire::ProfileInfo>
            {
                const auto revision = Revision(expectedRevision);
                if (!revision)
                {
                    return Result<Wire::ProfileInfo>::Failure(revision.GetError());
                }
                auto& repo = jobs_->Catalog();
                auto value = repo.GetProfile(profile);
                if (!value || !CanRead(caller, value.Value()))
                {
                    return Reject<Wire::ProfileInfo>(ErrorCode::NotFound);
                }
                const auto source = Acquire(caller.principal, value->source, ResourcePurpose::Read);
                if (!source)
                {
                    return Result<Wire::ProfileInfo>::Failure(source.GetError());
                }
                value->enabled = enabled;
                const auto saved = repo.SaveProfile(std::move(value).TakeValue(), source.Value(),
                                                    revision.Value(), &caller.repository);
                return saved ? Result<Wire::ProfileInfo>::Success(
                                   ProfileRow(saved.Value(), repo.Generation()))
                             : Result<Wire::ProfileInfo>::Failure(saved.GetError());
            });
    }

    Result<Wire::Admission> VaultSurface::Capture(const InvocationContext& context, std::stop_token,
                                                  std::string profile)
    {
        return WithCaller<Wire::Admission>(
            context,
            [&](const Caller& caller) -> Result<Wire::Admission>
            {
                const auto allowed = Available(context, true, false);
                const auto found = jobs_->Catalog().GetProfile(profile);
                if (!allowed || !found || !CanRead(caller, found.Value()))
                {
                    return Reject<Wire::Admission>(ErrorCode::NotFound);
                }
                const auto* sourcePolicy =
                    PolicyFor(found->source, ResourcePurpose::Read, caller.actor);
                if (!std::ranges::all_of(sourcePolicy->exclusions,
                                         [&](const FilePath& path)
                                         {
                                             return std::ranges::find(found->exclusions, path) !=
                                                    found->exclusions.end();
                                         }))
                {
                    return Reject<Wire::Admission>(ErrorCode::Conflict, "source_policy_changed");
                }
                auto source = Acquire(caller.principal, found->source, ResourcePurpose::Read);
                return source ? StartJob(caller, {JobKind::Backup, std::move(profile), {}, {}},
                                         std::move(source).TakeValue())
                              : Result<Wire::Admission>::Failure(source.GetError());
            });
    }

    Result<Wire::Page<Wire::SnapshotInfo>> VaultSurface::Snapshots(const InvocationContext& context,
                                                                   std::stop_token,
                                                                   std::string profile,
                                                                   Maybe cursor, Limit limit)
    {
        using Out = Wire::Page<Wire::SnapshotInfo>;
        return WithCaller<Out>(context,
                               [&](const Caller& caller) -> Result<Out>
                               {
                                   auto& repo = jobs_->Catalog();
                                   const auto found = repo.GetProfile(profile);
                                   if (!found || !CanRead(caller, found.Value()))
                                   {
                                       return Reject<Out>(ErrorCode::NotFound);
                                   }
                                   return ScopedPage<Wire::SnapshotInfo>(
                                       repo.Snapshots(), caller.actor, repo.Id(),
                                       "snapshots/" + profile, repo.Generation(), cursor,
                                       PageSize(limit),
                                       [&](const Vault::Snapshot& value)
                                       {
                                           return value.profile == profile;
                                       },
                                       SnapshotRow);
                               });
    }

    Result<Wire::SnapshotInfo> VaultSurface::Snapshot(const InvocationContext& context,
                                                      std::stop_token, std::string snapshot)
    {
        return WithCaller<Wire::SnapshotInfo>(
            context,
            [&](const Caller& caller)
            {
                const auto snapshots = jobs_->Catalog().Snapshots();
                const auto found = std::ranges::find(snapshots, snapshot, &Vault::Snapshot::id);
                return found != snapshots.end() && CanReadSnapshot(caller, snapshot)
                           ? Result<Wire::SnapshotInfo>::Success(SnapshotRow(*found))
                           : Reject<Wire::SnapshotInfo>(ErrorCode::NotFound);
            });
    }

    Result<Wire::Page<Wire::EntryInfo>> VaultSurface::Entries(const InvocationContext& context,
                                                              std::stop_token, std::string snapshot,
                                                              Maybe cursor, Limit limit)
    {
        using Out = Wire::Page<Wire::EntryInfo>;
        return WithCaller<Out>(context,
                               [&](const Caller& caller) -> Result<Out>
                               {
                                   if (!CanReadSnapshot(caller, snapshot))
                                   {
                                       return Reject<Out>(ErrorCode::NotFound);
                                   }
                                   const auto decoded = ReadCursor(caller.actor, cursor);
                                   if (!decoded)
                                   {
                                       return Result<Out>::Failure(decoded.GetError());
                                   }
                                   if (!entryView_ || entryView_->Summary().id != snapshot)
                                   {
                                       auto view = jobs_->Catalog().LoadSnapshot(snapshot);
                                       if (!view)
                                       {
                                           return Result<Out>::Failure(view.GetError());
                                       }
                                       entryView_ = std::move(view).TakeValue();
                                   }
                                   const auto page =
                                       entryView_->Entries(decoded.Value(), PageSize(limit, 6));
                                   if (!page)
                                   {
                                       return Result<Out>::Failure(page.GetError());
                                   }
                                   Out reply;
                                   reply.revision = std::to_string(page->revision);
                                   if (page->next)
                                   {
                                       reply.cursor = Token(caller.actor, *page->next);
                                   }
                                   for (const auto& entry : page->items)
                                   {
                                       reply.items.push_back(EntryRow(entry));
                                   }
                                   return Result<Out>::Success(std::move(reply));
                               });
    }

    Result<Wire::Admission> VaultSurface::Compare(const InvocationContext& context, std::stop_token,
                                                  std::string before, std::string after)
    {
        return WithCaller<Wire::Admission>(
            context,
            [&](const Caller& caller)
            {
                return CanReadSnapshot(caller, before) && CanReadSnapshot(caller, after)
                           ? StartJob(caller,
                                      {JobKind::Compare, std::move(before), std::move(after), {}})
                           : Reject<Wire::Admission>(ErrorCode::NotFound);
            });
    }

    Result<Wire::Admission> VaultSurface::Verify(const InvocationContext& context, std::stop_token,
                                                 std::string snapshot)
    {
        return WithCaller<Wire::Admission>(
            context,
            [&](const Caller& caller)
            {
                return CanReadSnapshot(caller, snapshot)
                           ? StartJob(caller, {JobKind::Verify, std::move(snapshot), {}, {}})
                           : Reject<Wire::Admission>(ErrorCode::NotFound);
            });
    }

    Result<Wire::Admission> VaultSurface::Restore(const InvocationContext& context, std::stop_token,
                                                  std::string snapshot, std::string destination,
                                                  Ids entries)
    {
        return WithCaller<Wire::Admission>(
            context,
            [&](const Caller& caller) -> Result<Wire::Admission>
            {
                const auto id = Decimal(destination);
                if (!id || !*id || entries.empty() || entries.size() > 64)
                {
                    return Reject<Wire::Admission>(ErrorCode::InvalidArguments);
                }
                if (!Available(context, false, true) || !CanReadSnapshot(caller, snapshot))
                {
                    return Reject<Wire::Admission>(ErrorCode::NotFound);
                }
                auto write =
                    Acquire(caller.principal, ResourceId{*id}, ResourcePurpose::RestoreWrite);
                return write ? StartJob(
                                   caller,
                                   {JobKind::Restore, std::move(snapshot), {}, std::move(entries)},
                                   std::move(write).TakeValue())
                             : Result<Wire::Admission>::Failure(write.GetError());
            });
    }

    Result<Wire::Page<Wire::JobInfo>> VaultSurface::Jobs(const InvocationContext& context,
                                                         std::stop_token, Maybe cursor, Limit limit)
    {
        return WithCaller<Wire::Page<Wire::JobInfo>>(
            context,
            [&](const Caller& caller)
            {
                auto& repo = jobs_->Catalog();
                return ScopedPage<Wire::JobInfo>(
                    repo.Jobs(), caller.actor, repo.Id(), "jobs", repo.Generation(), cursor,
                    PageSize(limit),
                    [&](const JobRecord& item)
                    {
                        return CanReadJob(caller, item);
                    },
                    [&](const JobRecord& item)
                    {
                        const auto current = jobs_->Status(item.id);
                        return JobRow(current ? current.Value() : item);
                    });
            });
    }

    Result<Wire::JobInfo> VaultSurface::Job(const InvocationContext& context, std::stop_token,
                                            std::string job)
    {
        return WithCaller<Wire::JobInfo>(
            context,
            [&](const Caller& caller)
            {
                const auto value = jobs_->Status(job);
                return value && CanReadJob(caller, value.Value())
                           ? Result<Wire::JobInfo>::Success(JobRow(value.Value()))
                           : Reject<Wire::JobInfo>(ErrorCode::NotFound);
            });
    }

    Result<Wire::JobInfo> VaultSurface::Cancel(const InvocationContext& context, std::stop_token,
                                               std::string job)
    {
        return WithCaller<Wire::JobInfo>(
            context,
            [&](const Caller& caller) -> Result<Wire::JobInfo>
            {
                const auto value = jobs_->Status(job);
                if (!value || !CanReadJob(caller, value.Value()) ||
                    (value->actor != caller.actor &&
                     !(value->actor.empty() && caller.actor == LocalActor)))
                {
                    return Reject<Wire::JobInfo>(ErrorCode::NotFound);
                }
                const auto cancelled = jobs_->Cancel(job);
                if (!cancelled)
                {
                    return Result<Wire::JobInfo>::Failure(cancelled.GetError());
                }
                auto reply = JobRow(value.Value());
                reply.status = "cancelling";
                return Result<Wire::JobInfo>::Success(std::move(reply));
            });
    }

    Result<Wire::JobOutcome> VaultSurface::Outcome(const InvocationContext& context,
                                                   std::stop_token, std::string job, Maybe cursor,
                                                   Limit limit)
    {
        using Out = Result<Wire::JobOutcome>;
        return WithCaller<Wire::JobOutcome>(
            context,
            [&](const Caller& caller) -> Out
            {
                auto& repo = jobs_->Catalog();
                const auto found = jobs_->Status(job);
                if (!found || !CanReadJob(caller, found.Value()))
                {
                    return Reject<Wire::JobOutcome>(ErrorCode::NotFound);
                }
                if (found->status == JobStatus::Running || found->status == JobStatus::Cancelling)
                {
                    return Reject<Wire::JobOutcome>(ErrorCode::Unavailable, "job_pending");
                }
                Wire::JobOutcome reply{JobRow(found.Value()), {}, {}, {}};
                const auto decoded = ReadCursor(caller.actor, cursor);
                const auto count = PageSize(limit, 6);
                if (!count || !decoded)
                {
                    return Reject<Wire::JobOutcome>(ErrorCode::InvalidArguments);
                }
                if (found->request.kind == JobKind::Compare && !found->resultId.empty())
                {
                    if (!comparisonView_ || comparisonView_->Summary().id != found->resultId)
                    {
                        auto comparison = repo.LoadComparison(found->resultId);
                        if (!comparison)
                        {
                            return Out::Failure(comparison.GetError());
                        }
                        comparisonView_.emplace(std::move(comparison).TakeValue());
                    }
                    const auto rows = comparisonView_->Changes(decoded.Value(), count);
                    if (!rows)
                    {
                        return Out::Failure(rows.GetError());
                    }
                    constexpr std::array names{"added", "modified", "removed"};
                    for (const auto& change : rows->items)
                    {
                        reply.changes.push_back({names.at(static_cast<std::size_t>(change.kind)),
                                                 RelativeName(change.path), change.beforeId,
                                                 change.afterId});
                    }
                    if (rows->next)
                    {
                        reply.cursor = Token(caller.actor, *rows->next);
                    }
                }
                else if (found->request.kind == JobKind::Restore && !found->resultId.empty())
                {
                    const auto restore = repo.GetRestore(found->resultId);
                    if (!restore)
                    {
                        return Out::Failure(restore.GetError());
                    }
                    const auto key = "restore/" + job;
                    const auto& entries = restore->entries;
                    auto first = entries.begin();
                    if (const auto& prior = decoded.Value())
                    {
                        if (!SameView(*prior, repo.Id(), key, 0) || !prior->afterPath.empty())
                        {
                            return Reject<Wire::JobOutcome>(ErrorCode::Conflict, "stale_cursor");
                        }
                        first =
                            std::ranges::find(entries, prior->afterId, &RestoreEntryResult::entry);
                        if (first == entries.end())
                        {
                            return Reject<Wire::JobOutcome>(ErrorCode::NotFound);
                        }
                        ++first;
                    }
                    constexpr std::array names{"pending", "unconfirmed", "published", "failed"};
                    for (; first != entries.end(); ++first)
                    {
                        if (reply.restored.size() == count)
                        {
                            reply.cursor = Token(caller.actor, Cursor{std::string(repo.Id()),
                                                                      key,
                                                                      0,
                                                                      reply.restored.back().entry,
                                                                      {}});
                            break;
                        }
                        reply.restored.push_back(
                            {first->entry, names.at(static_cast<std::size_t>(first->disposition))});
                    }
                }
                else if (cursor)
                {
                    return Reject<Wire::JobOutcome>(ErrorCode::InvalidArguments);
                }
                return Out::Success(std::move(reply));
            });
    }

    Result<Wire::ScheduleInfo> VaultSurface::DefineSchedule(const InvocationContext& context,
                                                            std::stop_token, std::string profile,
                                                            std::uint32_t hour,
                                                            std::uint32_t minute,
                                                            std::string expectedRevision)
    {
        return WithCaller<Wire::ScheduleInfo>(
            context,
            [&](const Caller& caller) -> Result<Wire::ScheduleInfo>
            {
                const auto revision = Revision(expectedRevision);
                if (!revision)
                {
                    return Result<Wire::ScheduleInfo>::Failure(revision.GetError());
                }
                auto& repo = jobs_->Catalog();
                const auto permitted = repo.GetProfile(profile);
                if (!permitted || !CanRead(caller, permitted.Value()) ||
                    (caller.actor == AgentActor && !policy_.agentBackup))
                {
                    return Reject<Wire::ScheduleInfo>(ErrorCode::NotFound);
                }
                if (hour >= 24 || minute >= 60)
                {
                    return Reject<Wire::ScheduleInfo>(ErrorCode::InvalidArguments);
                }
                const auto all = repo.Schedules();
                const auto existing = std::ranges::find(all, profile, &DailySchedule::profile);
                if (existing != all.end() && !CanReadSchedule(caller, *existing))
                {
                    return Reject<Wire::ScheduleInfo>(ErrorCode::NotFound);
                }
                DailySchedule next =
                    existing == all.end()
                        ? DailySchedule{"", std::move(profile), 0, true, -1, caller.actor}
                        : *existing;
                next.utcMinute = hour * 60 + minute;
                const auto saved = repo.SaveSchedule(std::move(next), revision.Value());
                return saved ? Result<Wire::ScheduleInfo>::Success(ScheduleRow(
                                   saved.Value(), repo.Generation(), permitted->enabled))
                             : Result<Wire::ScheduleInfo>::Failure(saved.GetError());
            });
    }

    Result<Wire::Page<Wire::ScheduleInfo>> VaultSurface::Schedules(const InvocationContext& context,
                                                                   std::stop_token, Maybe cursor,
                                                                   Limit limit)
    {
        return WithCaller<Wire::Page<Wire::ScheduleInfo>>(
            context,
            [&](const Caller& caller)
            {
                const auto& repo = jobs_->Catalog();
                return ScopedPage<Wire::ScheduleInfo>(
                    repo.Schedules(), caller.actor, repo.Id(), "schedules", repo.Generation(),
                    cursor, PageSize(limit),
                    [&](const DailySchedule& value)
                    {
                        return CanReadSchedule(caller, value);
                    },
                    [&](const DailySchedule& value)
                    {
                        const auto profile = repo.GetProfile(value.profile);
                        return ScheduleRow(value, repo.Generation(), profile && profile->enabled);
                    });
            });
    }

    Result<Wire::ScheduleInfo> VaultSurface::Schedule(const InvocationContext& context,
                                                      std::stop_token, std::string schedule)
    {
        return WithCaller<Wire::ScheduleInfo>(
            context,
            [&](const Caller& caller)
            {
                auto& repo = jobs_->Catalog();
                const auto value = repo.GetSchedule(schedule);
                if (!value || !CanReadSchedule(caller, value.Value()))
                {
                    return Reject<Wire::ScheduleInfo>(ErrorCode::NotFound);
                }
                const auto profile = repo.GetProfile(value->profile);
                return Result<Wire::ScheduleInfo>::Success(
                    ScheduleRow(value.Value(), repo.Generation(), profile && profile->enabled));
            });
    }

    Result<Wire::ScheduleInfo> VaultSurface::EnableSchedule(const InvocationContext& context,
                                                            std::stop_token, std::string schedule,
                                                            bool enabled,
                                                            std::string expectedRevision)
    {
        return WithCaller<Wire::ScheduleInfo>(
            context,
            [&](const Caller& caller) -> Result<Wire::ScheduleInfo>
            {
                const auto revision = Revision(expectedRevision);
                if (!revision)
                {
                    return Result<Wire::ScheduleInfo>::Failure(revision.GetError());
                }
                auto& repo = jobs_->Catalog();
                auto value = repo.GetSchedule(schedule);
                if (!value || !CanReadSchedule(caller, value.Value()) ||
                    (enabled && caller.actor == AgentActor && !policy_.agentBackup))
                {
                    return Reject<Wire::ScheduleInfo>(ErrorCode::NotFound);
                }
                const auto profile = repo.GetProfile(value->profile);
                value->enabled = enabled;
                const auto saved =
                    repo.SaveSchedule(std::move(value).TakeValue(), revision.Value());
                return saved ? Result<Wire::ScheduleInfo>::Success(ScheduleRow(
                                   saved.Value(), repo.Generation(), profile && profile->enabled))
                             : Result<Wire::ScheduleInfo>::Failure(saved.GetError());
            });
    }
} // namespace Parity::Vault
