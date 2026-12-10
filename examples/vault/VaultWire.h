#ifndef PARITY_EXAMPLES_VAULT_WIRE_H
#define PARITY_EXAMPLES_VAULT_WIRE_H

#include <Parity/Actions/ActionCodec.h>

#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace Parity::Vault::Wire
{
    struct RepoInfo
    {
        static constexpr std::string_view PageId = "vault.repo.info.page";
        std::string id;
        std::uint32_t format = 0;
        std::string revision;
        std::string snapshots;
    };

    struct ProfileInfo
    {
        static constexpr std::string_view PageId = "vault.profile.info.page";
        std::string id;
        std::string name;
        std::string source;
        bool enabled = false;
        std::string revision;
    };

    struct SnapshotInfo
    {
        static constexpr std::string_view PageId = "vault.snapshot.info.page";
        std::string id;
        std::string profile;
        std::string files;
        std::string directories;
        std::string logicalBytes;
        std::string storedBytes;
        std::string created;
    };

    struct EntryInfo
    {
        static constexpr std::string_view PageId = "vault.entry.info.page";
        std::string id;
        std::string name;
        bool directory = false;
        std::string size;
        std::string digest;
        std::string lastWrite;
    };

    struct JobInfo
    {
        static constexpr std::string_view PageId = "vault.job.info.page";
        std::string id;
        std::string operation;
        std::string status;
        std::string items;
        std::string bytes;
        std::string result;
        std::string error;
        std::string integrity;
    };

    struct Admission
    {
        static constexpr std::string_view PageId = "vault.admission.page";
        std::string job;
        std::optional<JobInfo> terminal;
    };

    struct ScheduleInfo
    {
        static constexpr std::string_view PageId = "vault.schedule.info.page";
        std::string id;
        std::string profile;
        std::uint32_t hour = 0;
        std::uint32_t minute = 0;
        bool enabled = false;
        std::string lastClaimedUtcDay;
        std::string nextUtc;
        std::string revision;
    };

    struct ChangeInfo
    {
        static constexpr std::string_view PageId = "vault.change.info.page";
        std::string kind;
        std::string name;
        std::string before;
        std::string after;
    };

    struct RestoreInfo
    {
        static constexpr std::string_view PageId = "vault.restore.info.page";
        std::string entry;
        std::string disposition;
    };

    struct JobOutcome
    {
        static constexpr std::string_view PageId = "vault.job.outcome.page";
        JobInfo job;
        std::vector<ChangeInfo> changes;
        std::vector<RestoreInfo> restored;
        std::optional<std::string> cursor;
    };

    template <typename Row> struct Page
    {
        std::vector<Row> items;
        std::optional<std::string> cursor;
        std::string revision;
    };
} // namespace Parity::Vault::Wire

namespace Parity
{
    template <> struct ActionRecordTraits<Vault::Wire::RepoInfo>
    {
        using Value = Vault::Wire::RepoInfo;
        static constexpr std::string_view Id = "vault.repo.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Value::id},
            ActionMember{"format", &Value::format},
            ActionMember{"revision", &Value::revision},
            ActionMember{"snapshots", &Value::snapshots},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::ProfileInfo>
    {
        using Value = Vault::Wire::ProfileInfo;
        static constexpr std::string_view Id = "vault.profile.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Value::id},
            ActionMember{"name", &Value::name},
            ActionMember{"source", &Value::source},
            ActionMember{"enabled", &Value::enabled},
            ActionMember{"revision", &Value::revision},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::SnapshotInfo>
    {
        using Value = Vault::Wire::SnapshotInfo;
        static constexpr std::string_view Id = "vault.snapshot.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Value::id},
            ActionMember{"profile", &Value::profile},
            ActionMember{"files", &Value::files},
            ActionMember{"directories", &Value::directories},
            ActionMember{"logicalBytes", &Value::logicalBytes},
            ActionMember{"storedBytes", &Value::storedBytes},
            ActionMember{"created", &Value::created},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::EntryInfo>
    {
        using Value = Vault::Wire::EntryInfo;
        static constexpr std::string_view Id = "vault.entry.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Value::id},
            ActionMember{"name", &Value::name},
            ActionMember{"directory", &Value::directory},
            ActionMember{"size", &Value::size},
            ActionMember{"digest", &Value::digest},
            ActionMember{"lastWrite", &Value::lastWrite},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::JobInfo>
    {
        using Value = Vault::Wire::JobInfo;
        static constexpr std::string_view Id = "vault.job.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Value::id},         ActionMember{"operation", &Value::operation},
            ActionMember{"status", &Value::status}, ActionMember{"items", &Value::items},
            ActionMember{"bytes", &Value::bytes},   ActionMember{"result", &Value::result},
            ActionMember{"error", &Value::error},   ActionMember{"integrity", &Value::integrity},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::Admission>
    {
        using Value = Vault::Wire::Admission;
        static constexpr std::string_view Id = "vault.admission";
        static constexpr auto Fields = std::tuple{
            ActionMember{"job", &Value::job},
            ActionMember{"terminal", &Value::terminal},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::ScheduleInfo>
    {
        using Value = Vault::Wire::ScheduleInfo;
        static constexpr std::string_view Id = "vault.schedule.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"id", &Value::id},
            ActionMember{"profile", &Value::profile},
            ActionMember{"hour", &Value::hour},
            ActionMember{"minute", &Value::minute},
            ActionMember{"enabled", &Value::enabled},
            ActionMember{"lastClaimedUtcDay", &Value::lastClaimedUtcDay},
            ActionMember{"nextUtc", &Value::nextUtc},
            ActionMember{"revision", &Value::revision},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::ChangeInfo>
    {
        using Value = Vault::Wire::ChangeInfo;
        static constexpr std::string_view Id = "vault.change.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"kind", &Value::kind},
            ActionMember{"name", &Value::name},
            ActionMember{"before", &Value::before},
            ActionMember{"after", &Value::after},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::RestoreInfo>
    {
        using Value = Vault::Wire::RestoreInfo;
        static constexpr std::string_view Id = "vault.restore.info";
        static constexpr auto Fields = std::tuple{
            ActionMember{"entry", &Value::entry},
            ActionMember{"disposition", &Value::disposition},
        };
    };

    template <> struct ActionRecordTraits<Vault::Wire::JobOutcome>
    {
        using Value = Vault::Wire::JobOutcome;
        static constexpr std::string_view Id = "vault.job.outcome";
        static constexpr auto Fields = std::tuple{
            ActionMember{"job", &Value::job},
            ActionMember{"changes", &Value::changes},
            ActionMember{"restored", &Value::restored},
            ActionMember{"cursor", &Value::cursor},
        };
    };

    template <typename Row> struct ActionRecordTraits<Vault::Wire::Page<Row>>
    {
        using Value = Vault::Wire::Page<Row>;
        static constexpr std::string_view Id = Row::PageId;
        static constexpr auto Fields =
            std::tuple{ActionMember{"items", &Value::items}, ActionMember{"cursor", &Value::cursor},
                       ActionMember{"revision", &Value::revision}};
    };
} // namespace Parity

#endif
