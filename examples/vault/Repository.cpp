#include "Repository.h"

#include <Parity/Core/Detail/Utf8.h>

#include <Windows.h>
#include <algorithm>
#include <array>
#include <bcrypt.h>
#include <charconv>
#include <functional>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <thread>

namespace Parity::Vault
{
    namespace
    {
        using Json = nlohmann::json;
        constexpr unsigned Format = 1;
        constexpr std::size_t MaxRecord = 4 * 1024 * 1024;
        constexpr std::size_t MaxGeneration = 8192;
        constexpr std::size_t MaxRepositoryEntries = 65536;
        constexpr std::size_t MaxEntries = 16384;
        constexpr std::size_t MaxDepth = 48;
        constexpr std::size_t MaxPath = 2048;
        constexpr std::size_t MaxProfiles = 128;
        constexpr std::uint64_t MaxFile = std::uint64_t{1} << 40;
        constexpr std::uint64_t MaxLogicalBytes = std::uint64_t{1} << 50;
        constexpr std::size_t Chunk = 64 * 1024;
        constexpr std::string_view Marker = "vault.json";
        constexpr std::string_view Lock = "vault.lock";
        constexpr std::string_view StagePrefix = ".parity-stage-";
        constexpr std::string_view BlobPrefix = "blob-";
        constexpr std::string_view RecordPrefix = "commit-";

        template <typename T> Result<T> Fail(ErrorCode code)
        {
            return Result<T>::Failure(Error::Builtin(code));
        }

        bool Hex(std::string_view text, std::size_t size)
        {
            return text.size() == size && std::ranges::all_of(text,
                                                              [](char ch)
                                                              {
                                                                  return (ch >= '0' && ch <= '9') ||
                                                                         (ch >= 'a' && ch <= 'f');
                                                              });
        }

        std::string EncodeHex(std::span<const unsigned char> bytes)
        {
            constexpr std::string_view digits = "0123456789abcdef";
            std::string text;
            text.reserve(bytes.size() * 2);
            for (const auto byte : bytes)
            {
                text.push_back(digits[byte >> 4]);
                text.push_back(digits[byte & 15]);
            }
            return text;
        }

        Result<std::string> NewId(std::string_view prefix)
        {
            std::array<unsigned char, 16> bytes;
            if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                                BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
            {
                return Fail<std::string>(ErrorCode::InternalError);
            }
            return Result<std::string>::Success(std::string(prefix) + EncodeHex(bytes));
        }

        bool IsId(std::string_view id, std::string_view prefix)
        {
            return id.starts_with(prefix) && Hex(id.substr(prefix.size()), 32);
        }

        class Hash
        {
        public:
            Hash()
            {
                if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash_, nullptr, 0, nullptr, 0, 0) <
                    0)
                {
                    hash_ = nullptr;
                }
            }

            Hash(const Hash&) = delete;
            Hash& operator=(const Hash&) = delete;

            ~Hash()
            {
                if (hash_)
                {
                    BCryptDestroyHash(hash_);
                }
            }

            bool Add(std::span<const std::byte> bytes)
            {
                const auto data = reinterpret_cast<const unsigned char*>(bytes.data());
                return hash_ && BCryptHashData(hash_, const_cast<unsigned char*>(data),
                                               static_cast<ULONG>(bytes.size()), 0) >= 0;
            }

            Result<std::string> Finish()
            {
                std::array<unsigned char, 32> bytes;
                if (!hash_ ||
                    BCryptFinishHash(hash_, bytes.data(), static_cast<ULONG>(bytes.size()), 0) < 0)
                {
                    return Fail<std::string>(ErrorCode::InternalError);
                }
                return Result<std::string>::Success(EncodeHex(bytes));
            }

        private:
            BCRYPT_HASH_HANDLE hash_ = nullptr;
        };

        Result<std::string> Digest(std::string_view text)
        {
            Hash hash;
            if (!hash.Add(std::as_bytes(std::span(text))))
            {
                return Fail<std::string>(ErrorCode::InternalError);
            }
            return hash.Finish();
        }

        std::string CommitName(std::uint64_t generation)
        {
            return std::string(RecordPrefix) + std::to_string(generation) + ".json";
        }

        std::uint64_t CommitNumber(std::string_view name)
        {
            if (!name.starts_with(RecordPrefix) || !name.ends_with(".json"))
            {
                return 0;
            }
            name.remove_prefix(RecordPrefix.size());
            name.remove_suffix(5);
            std::uint64_t number = 0;
            const auto parsed = std::from_chars(name.data(), name.data() + name.size(), number);
            return parsed.ec == std::errc{} && parsed.ptr == name.data() + name.size() &&
                           !name.empty() && name.front() != '0' && number <= MaxGeneration
                       ? number
                       : 0;
        }

        bool SafePath(const FilePath& path)
        {
            std::size_t size = 0;
            if (path.empty() || path.size() > MaxDepth)
            {
                return false;
            }
            for (const auto& leaf : path)
            {
                if (leaf.empty() || leaf.size() > 1020 || leaf == "." || leaf == ".." ||
                    leaf.ends_with('.') || leaf.ends_with(' ') ||
                    leaf.find_first_of("\\\\/:*?\\\"<>|") != std::string::npos ||
                    !Detail::IsValidUtf8(leaf) ||
                    std::ranges::any_of(leaf,
                                        [](unsigned char ch)
                                        {
                                            return ch < 32;
                                        }))
                {
                    return false;
                }
                size += leaf.size() + 1;
            }
            return size <= MaxPath;
        }

        bool ValidProfile(const Profile& profile)
        {
            return IsId(profile.id, "p-") && profile.source.value != 0 && !profile.name.empty() &&
                   profile.name.size() <= 128 && Detail::IsValidUtf8(profile.name) &&
                   std::ranges::none_of(profile.name,
                                        [](unsigned char ch)
                                        {
                                            return ch < 32;
                                        }) &&
                   profile.exclusions.size() <= 32 &&
                   std::ranges::all_of(profile.exclusions, SafePath);
        }

        Json EncodeProfile(const Profile& profile)
        {
            return {{"id", profile.id},
                    {"name", profile.name},
                    {"source", profile.source.value},
                    {"exclusions", profile.exclusions},
                    {"enabled", profile.enabled}};
        }

        bool DecodeProfile(const Json& json, Profile& profile)
        {
            if (!json.is_object() || !json.contains("source") ||
                !json["source"].is_number_unsigned())
            {
                return false;
            }
            profile = {json.at("id").get<std::string>(),
                       json.at("name").get<std::string>(),
                       {json["source"].get<std::uint64_t>()},
                       json.at("exclusions").get<std::vector<FilePath>>(),
                       json.at("enabled").get<bool>()};
            return ValidProfile(profile) && EncodeProfile(profile) == json;
        }

        Result<Json> ReadRecord(const ResourceLease& repository, const std::string& name,
                                std::stop_token stop = {})
        {
            std::string text;
            const auto collect = [&](std::span<const std::byte> bytes)
            {
                if (bytes.size() > MaxRecord - text.size())
                {
                    return Fail<void>(ErrorCode::IoError);
                }
                text.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                return Result<void>::Success();
            };
            const auto read = repository.Stream(FilePath{name}, std::cref(collect), stop);
            if (!read)
            {
                return Result<Json>::Failure(read.GetError());
            }
            if (text.size() <= 65 || text[64] != '\n')
            {
                return Fail<Json>(ErrorCode::IoError);
            }
            const std::string_view body(text.data() + 65, text.size() - 65);
            const auto digest = Digest(body);
            if (!digest || digest.Value() != std::string_view(text).substr(0, 64))
            {
                return Fail<Json>(ErrorCode::IoError);
            }
            const auto limitDepth = [](int depth, Json::parse_event_t, Json&)
            {
                return depth <= 8;
            };
            auto json = Json::parse(body, limitDepth, false);
            if (!json.is_object() || json.dump() != body)
            {
                return Fail<Json>(ErrorCode::IoError);
            }
            return Result<Json>::Success(std::move(json));
        }

        Result<PreparedResourceWrite> StageRecord(const ResourceLease& repository,
                                                  const std::string& name, const Json& record,
                                                  std::stop_token stop = {})
        {
            const auto text = record.dump();
            if (text.size() > MaxRecord - 65)
            {
                return Fail<PreparedResourceWrite>(ErrorCode::Unavailable);
            }
            auto digest = Digest(text);
            if (!digest)
            {
                return Result<PreparedResourceWrite>::Failure(digest.GetError());
            }
            digest->push_back('\n');
            auto stage = repository.BeginRepositoryFile(FilePath{name}, stop);
            if (!stage)
            {
                return stage;
            }
            const auto wrote = stage->Append(std::as_bytes(std::span(digest.Value())), stop);
            if (!wrote)
            {
                return Result<PreparedResourceWrite>::Failure(wrote.GetError());
            }
            for (auto bytes = std::as_bytes(std::span(text)); !bytes.empty();)
            {
                const auto chunk = bytes.first((std::min)(bytes.size(), Chunk));
                const auto result = stage->Append(chunk, stop);
                if (!result)
                {
                    return Result<PreparedResourceWrite>::Failure(result.GetError());
                }
                bytes = bytes.subspan(chunk.size());
            }
            const auto synced = stage->Flush(stop);
            return synced ? std::move(stage)
                          : Result<PreparedResourceWrite>::Failure(synced.GetError());
        }

        using ManifestEntry = SnapshotEntry;

        Json EncodeSummary(const Snapshot& snapshot)
        {
            return {{"id", snapshot.id},
                    {"profile", snapshot.profile},
                    {"files", snapshot.files},
                    {"directories", snapshot.directories},
                    {"logicalBytes", snapshot.logicalBytes},
                    {"storedBytes", snapshot.storedBytes},
                    {"created", snapshot.created}};
        }

        Json EncodeEntry(const ManifestEntry& entry)
        {
            return {{"id", entry.id},         {"path", entry.path}, {"directory", entry.directory},
                    {"digest", entry.digest}, {"size", entry.size}, {"lastWrite", entry.lastWrite}};
        }

        Result<std::string> EntryId(std::string_view snapshot, const FilePath& path)
        {
            std::string identity(snapshot);
            for (const auto& leaf : path)
            {
                identity.push_back('/');
                identity.append(leaf);
            }
            auto digest = Digest(identity);
            if (!digest)
            {
                return digest;
            }
            digest->resize(32);
            return Result<std::string>::Success("e-" + std::move(digest).TakeValue());
        }

        Result<Snapshot> DecodeSnapshot(const ResourceLease& repository, const Json& value,
                                        std::uint64_t generation,
                                        std::map<std::string, std::uint64_t, std::less<>>* objects,
                                        std::vector<SnapshotEntry>* view = nullptr)
        {
            const auto& summary = value.at("summary");
            const auto& entries = value.at("entries");
            constexpr std::array counters{"files", "directories", "logicalBytes", "storedBytes",
                                          "created"};
            if (!std::ranges::all_of(counters,
                                     [&](const char* key)
                                     {
                                         return summary.at(key).is_number_unsigned();
                                     }) ||
                summary.at("created").get<std::uint64_t>() >
                    static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
            {
                return Fail<Snapshot>(ErrorCode::IoError);
            }
            Snapshot snapshot{summary.at("id").get<std::string>(),
                              summary.at("profile").get<std::string>(),
                              generation,
                              summary.at("files").get<std::uint64_t>(),
                              summary.at("directories").get<std::uint64_t>(),
                              summary.at("logicalBytes").get<std::uint64_t>(),
                              summary.at("storedBytes").get<std::uint64_t>(),
                              summary.at("created").get<std::int64_t>()};
            if (value.size() != 2 || EncodeSummary(snapshot) != summary ||
                !IsId(snapshot.id, "s-") || !IsId(snapshot.profile, "p-") ||
                snapshot.created <= 0 || !entries.is_array() || entries.size() > MaxEntries ||
                snapshot.storedBytes > snapshot.logicalBytes)
            {
                return Fail<Snapshot>(ErrorCode::IoError);
            }
            FilePath previous;
            std::set<FilePath> directories;
            std::uint64_t files = 0;
            std::uint64_t bytes = 0;
            for (const auto& json : entries)
            {
                if (!json.at("size").is_number_unsigned() ||
                    !json.at("lastWrite").is_number_unsigned() ||
                    json.at("lastWrite").get<std::uint64_t>() >
                        static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)()))
                {
                    return Fail<Snapshot>(ErrorCode::IoError);
                }
                ManifestEntry entry{
                    json.at("path").get<FilePath>(),          json.at("id").get<std::string>(),
                    json.at("digest").get<std::string>(),     json.at("size").get<std::uint64_t>(),
                    json.at("lastWrite").get<std::int64_t>(), json.at("directory").get<bool>()};
                if (EncodeEntry(entry) != json || !SafePath(entry.path) || entry.path <= previous)
                {
                    return Fail<Snapshot>(ErrorCode::IoError);
                }
                const auto id = EntryId(snapshot.id, entry.path);
                if (!id || id.Value() != entry.id)
                {
                    return Fail<Snapshot>(ErrorCode::IoError);
                }
                if (entry.path.size() > 1 &&
                    !directories.contains(FilePath(entry.path.begin(), entry.path.end() - 1)))
                {
                    return Fail<Snapshot>(ErrorCode::IoError);
                }
                previous = entry.path;
                if (entry.directory)
                {
                    if (!entry.digest.empty() || entry.size != 0 || entry.lastWrite != 0)
                    {
                        return Fail<Snapshot>(ErrorCode::IoError);
                    }
                    directories.insert(std::move(entry.path));
                    if (view)
                    {
                        entry.path = previous;
                        view->push_back(std::move(entry));
                    }
                    continue;
                }
                if (!Hex(entry.digest, 64) || entry.size > MaxFile ||
                    entry.size > MaxLogicalBytes - bytes || entry.lastWrite <= 0)
                {
                    return Fail<Snapshot>(ErrorCode::IoError);
                }
                if (objects)
                {
                    const auto found = objects->find(entry.digest);
                    if (found == objects->end())
                    {
                        const auto info = repository.InspectRepositoryFile(
                            FilePath{std::string(BlobPrefix) + entry.digest});
                        if (!info || info->size != entry.size)
                        {
                            return Fail<Snapshot>(ErrorCode::IoError);
                        }
                        objects->emplace(entry.digest, entry.size);
                    }
                    else if (found->second != entry.size)
                    {
                        return Fail<Snapshot>(ErrorCode::IoError);
                    }
                }
                ++files;
                bytes += entry.size;
                if (view)
                {
                    view->push_back(std::move(entry));
                }
            }
            if (files != snapshot.files || directories.size() != snapshot.directories ||
                bytes != snapshot.logicalBytes)
            {
                return Fail<Snapshot>(ErrorCode::IoError);
            }
            return Result<Snapshot>::Success(std::move(snapshot));
        }

        Json EncodeComparison(const Comparison& value)
        {
            return {
                {"id", value.id},       {"before", value.before},     {"after", value.after},
                {"added", value.added}, {"modified", value.modified}, {"removed", value.removed}};
        }

        bool DecodeComparison(const Json& json, Comparison& value)
        {
            value = {
                json.at("id").get<std::string>(),         json.at("before").get<std::string>(),
                json.at("after").get<std::string>(),      json.at("added").get<std::uint64_t>(),
                json.at("modified").get<std::uint64_t>(), json.at("removed").get<std::uint64_t>()};
            return IsId(value.id, "c-") && IsId(value.before, "s-") && IsId(value.after, "s-") &&
                   json.at("added").is_number_unsigned() &&
                   json.at("modified").is_number_unsigned() &&
                   json.at("removed").is_number_unsigned() && value.added <= MaxEntries &&
                   value.modified <= MaxEntries && value.removed <= MaxEntries &&
                   EncodeComparison(value) == json;
        }

        bool ValidCursor(const Cursor& cursor, std::string_view repository, std::string_view view,
                         std::uint64_t revision)
        {
            return cursor.repository == repository && cursor.view == view &&
                   cursor.revision == revision;
        }

        constexpr std::size_t MaxPage = 16;

        template <typename Item, typename Include>
        Result<Page<Item>> CatalogPage(std::span<const Item> items,
                                       const std::optional<Cursor>& cursor, std::size_t limit,
                                       std::string_view repository, std::string view,
                                       std::uint64_t revision, Include include)
        {
            if (limit == 0 || limit > MaxPage)
            {
                return Fail<Page<Item>>(ErrorCode::InvalidArguments);
            }
            auto first = items.begin();
            if (cursor)
            {
                if (!ValidCursor(*cursor, repository, view, revision) || !cursor->afterPath.empty())
                {
                    return Fail<Page<Item>>(ErrorCode::Conflict);
                }
                first = std::ranges::find(items, cursor->afterId, &Item::id);
                if (first == items.end() || !include(*first))
                {
                    return Fail<Page<Item>>(ErrorCode::InvalidArguments);
                }
                ++first;
            }
            Page<Item> page;
            page.revision = revision;
            for (; first != items.end(); ++first)
            {
                if (include(*first))
                {
                    if (page.items.size() == limit)
                    {
                        page.next = Cursor{std::string(repository),
                                           std::move(view),
                                           revision,
                                           page.items.back().id,
                                           {}};
                        break;
                    }
                    page.items.push_back(*first);
                }
            }
            return Result<Page<Item>>::Success(std::move(page));
        }

        template <typename Visit>
        void MergeChanges(std::span<const SnapshotEntry> before,
                          std::span<const SnapshotEntry> after, const FilePath& key, Visit visit,
                          std::stop_token stop = {})
        {
            auto old = std::ranges::upper_bound(before, key, {}, &SnapshotEntry::path);
            auto next = std::ranges::upper_bound(after, key, {}, &SnapshotEntry::path);
            while ((old != before.end() || next != after.end()) && !stop.stop_requested())
            {
                if (old == before.end() || (next != after.end() && next->path < old->path))
                {
                    if (!visit(ChangeKind::Added, next->path, std::string_view{},
                               std::string_view(next->id)))
                    {
                        return;
                    }
                    ++next;
                }
                else if (next == after.end() || old->path < next->path)
                {
                    if (!visit(ChangeKind::Removed, old->path, std::string_view(old->id),
                               std::string_view{}))
                    {
                        return;
                    }
                    ++old;
                }
                else
                {
                    const bool modified = old->directory != next->directory ||
                                          old->size != next->size || old->digest != next->digest ||
                                          old->lastWrite != next->lastWrite;
                    if (modified && !visit(ChangeKind::Modified, next->path,
                                           std::string_view(old->id), std::string_view(next->id)))
                    {
                        return;
                    }
                    ++old;
                    ++next;
                }
            }
        }

        bool ApplyRestoreRecord(std::map<std::string, RestoreReport, std::less<>>& reports,
                                const std::set<std::string, std::less<>>& snapshots,
                                std::string_view kind, const Json& value)
        {
            const auto id = value.at("id").get<std::string>();
            if (!IsId(id, "rstr-") && !IsId(id, "j-"))
            {
                return false;
            }
            if (kind == "restore.begin")
            {
                const auto snapshot = value.at("snapshot").get<std::string>();
                const auto& selected = value.at("entries");
                if (value.size() != 3 || !snapshots.contains(snapshot) || !selected.is_array() ||
                    selected.empty() || selected.size() > 64)
                {
                    return false;
                }
                RestoreReport report{id, snapshot, {}, false, {}};
                for (const auto& item : selected)
                {
                    auto entry = item.get<std::string>();
                    if (!IsId(entry, "e-") ||
                        std::ranges::find(report.entries, entry, &RestoreEntryResult::entry) !=
                            report.entries.end())
                    {
                        return false;
                    }
                    report.entries.push_back({std::move(entry), RestoreDisposition::Pending});
                }
                return reports.emplace(id, std::move(report)).second;
            }

            const auto found = reports.find(id);
            if (found == reports.end() || found->second.finished)
            {
                return false;
            }
            auto& report = found->second;
            const auto current =
                std::ranges::find_if(report.entries,
                                     [](const RestoreEntryResult& e)
                                     {
                                         return e.disposition != RestoreDisposition::Published;
                                     });
            if (kind == "restore.finish")
            {
                const auto& error = value.at("error");
                if (value.size() != 2 || (error.is_null() && current != report.entries.end()) ||
                    (!error.is_null() &&
                     (!error.is_number_unsigned() || error.get<unsigned>() < 1 ||
                      error.get<unsigned>() > static_cast<unsigned>(ErrorCode::IoError))))
                {
                    return false;
                }
                report.finished = true;
                if (!error.is_null())
                {
                    report.error = static_cast<ErrorCode>(error.get<unsigned>());
                }
                return true;
            }
            if (current == report.entries.end() || value.at("entry") != current->entry)
            {
                return false;
            }
            if (kind == "restore.intent" && value.size() == 2 &&
                current->disposition == RestoreDisposition::Pending)
            {
                current->disposition = RestoreDisposition::Unconfirmed;
                return true;
            }
            if (kind == "restore.item" && value.size() == 3 &&
                current->disposition == RestoreDisposition::Unconfirmed &&
                value.at("published").is_boolean())
            {
                current->disposition = value.at("published").get<bool>()
                                           ? RestoreDisposition::Published
                                           : RestoreDisposition::Failed;
                return true;
            }
            return false;
        }

        Json EncodeRequest(const JobRequest& request)
        {
            return {{"operation", static_cast<unsigned>(request.kind)},
                    {"subject", request.subject},
                    {"target", request.target},
                    {"selection", request.selection}};
        }

        bool ValidRequest(const JobRequest& request)
        {
            if (request.kind == JobKind::Backup)
            {
                return IsId(request.subject, "p-") && request.target.empty() &&
                       request.selection.empty();
            }
            if (!IsId(request.subject, "s-"))
            {
                return false;
            }
            switch (request.kind)
            {
            case JobKind::Compare:
                return IsId(request.target, "s-") && request.selection.empty();
            case JobKind::Verify:
                return request.target.empty() && request.selection.empty();
            case JobKind::Restore:
                return request.target.empty() && !request.selection.empty() &&
                       request.selection.size() <= 64 &&
                       std::ranges::all_of(request.selection,
                                           [](const auto& id)
                                           {
                                               return IsId(id, "e-");
                                           });
            default:
                return false;
            }
        }

        bool DecodeRequest(const Json& value, JobRequest& request)
        {
            const auto& kind = value.at("operation");
            if (!kind.is_number_unsigned() ||
                kind.get<std::uint64_t>() > static_cast<unsigned>(JobKind::Restore))
            {
                return false;
            }
            request = {static_cast<JobKind>(kind.get<unsigned>()),
                       value.at("subject").get<std::string>(),
                       value.at("target").get<std::string>(),
                       value.at("selection").get<std::vector<std::string>>()};
            return ValidRequest(request) && value == EncodeRequest(request);
        }

        bool Terminal(JobStatus status)
        {
            return status == JobStatus::Succeeded || status == JobStatus::Failed ||
                   status == JobStatus::Cancelled || status == JobStatus::Interrupted;
        }

        Json EncodeOutcome(const JobRecord& record)
        {
            const auto error =
                record.error ? Json(static_cast<unsigned>(*record.error)) : Json(nullptr);
            return {{"id", record.id},
                    {"status", static_cast<unsigned>(record.status)},
                    {"result", record.resultId},
                    {"error", error},
                    {"integrity", static_cast<unsigned>(record.integrity)},
                    {"items", record.progress.items},
                    {"bytes", record.progress.bytes}};
        }

        bool DecodeOutcome(const Json& value, JobRecord& record)
        {
            constexpr std::array numbers{"status", "integrity", "items", "bytes"};
            if (!std::ranges::all_of(numbers,
                                     [&](const char* field)
                                     {
                                         return value.at(field).is_number_unsigned();
                                     }) ||
                value.at("status").get<std::uint64_t>() >
                    static_cast<unsigned>(JobStatus::Interrupted) ||
                value.at("integrity").get<std::uint64_t>() >
                    static_cast<unsigned>(IntegrityIssue::Unavailable))
            {
                return false;
            }
            record.status = static_cast<JobStatus>(value.at("status").get<unsigned>());
            record.integrity = static_cast<IntegrityIssue>(value.at("integrity").get<unsigned>());
            record.resultId = value.at("result").get<std::string>();
            record.progress = {value.at("items").get<std::uint64_t>(),
                               value.at("bytes").get<std::uint64_t>()};
            const auto& error = value.at("error");
            if (!error.is_null())
            {
                if (!error.is_number_unsigned() || error.get<std::uint64_t>() < 1 ||
                    error.get<std::uint64_t>() > static_cast<unsigned>(ErrorCode::IoError))
                {
                    return false;
                }
                record.error = static_cast<ErrorCode>(error.get<unsigned>());
            }
            return Terminal(record.status) && value == EncodeOutcome(record);
        }

        Json EncodeSchedule(const DailySchedule& schedule)
        {
            Json fields{{"id", schedule.id},
                        {"profile", schedule.profile},
                        {"utcMinute", schedule.utcMinute},
                        {"enabled", schedule.enabled},
                        {"lastDay", schedule.lastClaimedDay}};
            if (!schedule.actor.empty())
            {
                fields["actor"] = schedule.actor;
            }
            return fields;
        }

        bool DecodeSchedule(const Json& value, DailySchedule& schedule)
        {
            if (!value.at("utcMinute").is_number_unsigned() || value.at("utcMinute") >= 1440 ||
                !value.at("lastDay").is_number_integer() || value.at("lastDay") < -1 ||
                value.at("lastDay") > 3000000)
            {
                return false;
            }
            schedule = {
                value.at("id").get<std::string>(),       value.at("profile").get<std::string>(),
                value.at("utcMinute").get<unsigned>(),   value.at("enabled").get<bool>(),
                value.at("lastDay").get<std::int64_t>(), value.value("actor", std::string{})};
            return IsId(schedule.id, "sc-") && IsId(schedule.profile, "p-") &&
                   (schedule.actor.empty() || Detail::IsSafeActionIdentity(schedule.actor)) &&
                   value == EncodeSchedule(schedule);
        }

        bool SameLeaf(std::string_view left, std::string_view right)
        {
            std::array<wchar_t, 1020> leftWide;
            std::array<wchar_t, 1020> rightWide;
            const auto copy = [](std::string_view name, std::span<wchar_t> output)
            {
                return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(),
                                           static_cast<int>(name.size()), output.data(),
                                           static_cast<int>(output.size()));
            };
            const auto leftSize = copy(left, leftWide);
            const auto rightSize = copy(right, rightWide);
            return leftSize != 0 && rightSize != 0 &&
                   CompareStringOrdinal(leftWide.data(), leftSize, rightWide.data(), rightSize,
                                        TRUE) == CSTR_EQUAL;
        }

        struct Content
        {
            FileReadInfo info;
            std::string digest;
        };

        Result<Content> ReadContent(const ResourceLease& grant, const FilePath& path,
                                    std::stop_token stop, PreparedResourceWrite* stage = nullptr,
                                    std::optional<std::uint64_t> expected = {})
        {
            Hash hash;
            std::uint64_t size = 0;
            const auto consume = [&](std::span<const std::byte> bytes) -> Result<void>
            {
                if (bytes.size() > expected.value_or(MaxFile) - size)
                {
                    if (expected)
                    {
                        return Result<void>::Failure(
                            Error::Builtin(ErrorCode::IoError, ErrorReason::PayloadTooLarge));
                    }
                    return Fail<void>(ErrorCode::Unavailable);
                }
                if (!hash.Add(bytes))
                {
                    return Fail<void>(ErrorCode::InternalError);
                }
                size += bytes.size();
                return stage ? stage->Append(bytes, stop) : Result<void>::Success();
            };
            const auto info = grant.Stream(path, std::cref(consume), stop);
            if (!info)
            {
                return Result<Content>::Failure(info.GetError());
            }
            auto digest = hash.Finish();
            return digest ? Result<Content>::Success(
                                Content{info.Value(), std::move(digest).TakeValue()})
                          : Result<Content>::Failure(digest.GetError());
        }

        template <typename Control> struct BackupScan
        {
            const ResourceLease& repository;
            const ResourceLease& source;
            const Profile& profile;
            Snapshot& snapshot;
            std::stop_token stop;
            const Control& operation;
            Json entries = Json::array();
            std::size_t visited = 0;
            std::size_t remainingObjects = 0;
            std::map<std::string, std::uint64_t, std::less<>> verified;

            Result<void> Capture(const FilePath& path, const FileEntry& child)
            {
                auto id = EntryId(snapshot.id, path);
                if (!id)
                {
                    return Result<void>::Failure(id.GetError());
                }
                ManifestEntry entry{path, std::move(id).TakeValue(), {}, 0, 0, child.directory};
                if (child.directory)
                {
                    ++snapshot.directories;
                    entries.push_back(EncodeEntry(entry));
                    return Walk(path);
                }

                auto content = ReadContent(source, path, stop);
                if (!content)
                {
                    return Result<void>::Failure(content.GetError());
                }
                if (content->info.size > MaxLogicalBytes - snapshot.logicalBytes ||
                    content->info.lastWrite <= 0)
                {
                    return Fail<void>(ErrorCode::Unavailable);
                }
                const auto found = verified.find(content->digest);
                if (found != verified.end() && found->second != content->info.size)
                {
                    return Fail<void>(ErrorCode::IoError);
                }
                if (found == verified.end())
                {
                    const auto stored = Store(path, content.Value());
                    if (!stored)
                    {
                        return stored;
                    }
                    verified.emplace(content->digest, content->info.size);
                }
                ++snapshot.files;
                snapshot.logicalBytes += content->info.size;
                entry.size = content->info.size;
                entry.lastWrite = content->info.lastWrite;
                entry.digest = std::move(content->digest);
                entries.push_back(EncodeEntry(entry));
                operation.Report({snapshot.files + snapshot.directories, snapshot.logicalBytes});
                return Result<void>::Success();
            }

            Result<void> Store(const FilePath& path, const Content& expected)
            {
                const FilePath object{std::string(BlobPrefix) + expected.digest};
                const auto present =
                    ReadContent(repository, object, stop, nullptr, expected.info.size);
                if (present)
                {
                    return present->digest == expected.digest &&
                                   present->info.size == expected.info.size
                               ? Result<void>::Success()
                               : Fail<void>(ErrorCode::IoError);
                }
                if (present.GetError().Code() != ErrorCode::NotFound)
                {
                    return Result<void>::Failure(present.GetError());
                }
                if (remainingObjects == 0)
                {
                    return Fail<void>(ErrorCode::Unavailable);
                }
                auto stage = repository.BeginRepositoryFile(object, stop);
                if (!stage)
                {
                    return Result<void>::Failure(stage.GetError());
                }
                const auto copied = ReadContent(source, path, stop, &stage.Value());
                if (!copied)
                {
                    return Result<void>::Failure(copied.GetError());
                }
                if (copied->digest != expected.digest || copied->info != expected.info)
                {
                    return Fail<void>(ErrorCode::Conflict);
                }
                const auto flush = stage->Flush(stop);
                if (!flush)
                {
                    return flush;
                }
                if (!source.Permits(profile.source, ResourcePurpose::Read) ||
                    !operation.Authorised())
                {
                    return Fail<void>(ErrorCode::Cancelled);
                }
                const auto publish = operation.Commit(
                    [&]() -> Result<void>
                    {
                        if (!source.Permits(profile.source, ResourcePurpose::Read) ||
                            !operation.Authorised())
                        {
                            return Fail<void>(ErrorCode::Cancelled);
                        }
                        return stage->Publish(stop);
                    });
                if (publish)
                {
                    snapshot.storedBytes += expected.info.size;
                    --remainingObjects;
                }
                return publish;
            }

            Result<void> Walk(const FilePath& directory)
            {
                auto children = source.List(directory, MaxEntries - visited, stop);
                if (!children)
                {
                    return Result<void>::Failure(children.GetError());
                }
                visited += children->size();
                std::ranges::sort(children.Value(), {}, &FileEntry::name);
                if (std::ranges::adjacent_find(children.Value(), {}, &FileEntry::name) !=
                    children->end())
                {
                    return Fail<void>(ErrorCode::Conflict);
                }
                FilePath path = directory;
                path.emplace_back();
                for (const auto& child : children.Value())
                {
                    if (stop.stop_requested() || !source.Active())
                    {
                        return Fail<void>(ErrorCode::Cancelled);
                    }
                    path.back() = child.name;
                    if (!SafePath(path))
                    {
                        return Fail<void>(ErrorCode::Unavailable);
                    }
                    const bool excluded =
                        std::ranges::any_of(profile.exclusions,
                                            [&](const FilePath& rule)
                                            {
                                                return std::ranges::equal(path, rule, SameLeaf);
                                            });
                    if (!excluded)
                    {
                        const auto captured = Capture(path, child);
                        if (!captured)
                        {
                            return captured;
                        }
                    }
                }
                return Result<void>::Success();
            }
        };
    } // namespace

    struct Repository::State
    {
        ResourceLease grant;
        ResourceRepositoryLock lock;
        std::thread::id owner = std::this_thread::get_id();
        std::string id;
        std::uint64_t generation = 0;
        std::vector<Profile> profiles;
        std::vector<Snapshot> snapshots;
        std::set<std::string, std::less<>> snapshotIds;
        std::vector<Comparison> comparisons;
        std::map<std::string, RestoreReport, std::less<>> restorations;
        std::vector<JobRecord> jobs;
        std::vector<DailySchedule> schedules;
        bool managedActive = false;

        State(ResourceLease repository, ResourceRepositoryLock held)
            : grant(std::move(repository)), lock(std::move(held))
        {
        }

        Result<void> Reserve(std::size_t records, std::stop_token stop = {}) const
        {
            if (records > MaxGeneration - generation || records > MaxRepositoryEntries)
            {
                return Fail<void>(ErrorCode::Unavailable);
            }
            const auto files = grant.List({}, MaxRepositoryEntries - records, stop);
            return files ? Result<void>::Success() : Result<void>::Failure(files.GetError());
        }

        Result<void> Append(std::string_view kind, Json value, std::stop_token stop = {})
        {
            if (owner != std::this_thread::get_id() || generation == MaxGeneration)
            {
                return Fail<void>(ErrorCode::Conflict);
            }
            const auto next = generation + 1;
            auto stage = StageRecord(grant, CommitName(next),
                                     {{"format", Format},
                                      {"repository", id},
                                      {"generation", next},
                                      {"kind", kind},
                                      {"value", std::move(value)}},
                                     stop);
            if (!stage)
            {
                return Result<void>::Failure(stage.GetError());
            }
            const auto published = stage->Publish(stop);
            if (published)
            {
                generation = next;
            }
            return published;
        }

        bool Link(std::string_view jobId, JobKind kind, std::string_view subject,
                  std::string result)
        {
            const auto job = std::ranges::find(jobs, jobId, &JobRecord::id);
            if (job == jobs.end() || Terminal(job->status) || !job->resultId.empty() ||
                job->request.kind != kind || job->request.subject != subject)
            {
                return false;
            }
            job->resultId = std::move(result);
            return true;
        }

        JobRecord Recovered(JobRecord job) const
        {
            if (!Terminal(job.status))
            {
                job.status = JobStatus::Interrupted;
                if (!job.resultId.empty())
                {
                    job.status = JobStatus::Succeeded;
                }
                if (job.request.kind == JobKind::Restore)
                {
                    const auto restore = restorations.find(job.id);
                    if (restore != restorations.end())
                    {
                        job.resultId = job.id;
                        if (restore->second.finished)
                        {
                            job.error = restore->second.error;
                            job.status = !job.error                           ? JobStatus::Succeeded
                                         : *job.error == ErrorCode::Cancelled ? JobStatus::Cancelled
                                                                              : JobStatus::Failed;
                        }
                    }
                }
            }
            return job;
        }
    };

    Repository::Repository(std::unique_ptr<State> state) noexcept : state_(std::move(state))
    {
    }

    Repository::Repository(Repository&&) noexcept = default;
    Repository::~Repository() = default;

    std::string_view Repository::Id() const noexcept
    {
        return state_->id;
    }

    std::uint64_t Repository::Generation() const noexcept
    {
        return state_->generation;
    }

    std::span<const Profile> Repository::Profiles() const noexcept
    {
        return state_->profiles;
    }

    std::span<const Snapshot> Repository::Snapshots() const noexcept
    {
        return state_->snapshots;
    }

    std::span<const JobRecord> Repository::Jobs() const noexcept
    {
        return state_->jobs;
    }

    std::span<const DailySchedule> Repository::Schedules() const noexcept
    {
        return state_->schedules;
    }

    Result<Repository> Repository::Initialize(ResourceLease repository)
    {
        return Load(std::move(repository), true);
    }

    Result<Repository> Repository::Open(ResourceLease repository)
    {
        return Load(std::move(repository), false);
    }

    Result<Repository> Repository::Load(ResourceLease repository, bool initialize,
                                        bool checkObjects, std::stop_token stop)
    {
        return Detail::GuardResult(
            [&]() -> Result<Repository>
            {
                const auto unexpected = [](const FileEntry& entry)
                {
                    return entry.directory ||
                           (entry.name != Lock && !entry.name.starts_with(StagePrefix));
                };
                if (initialize)
                {
                    const auto listing = repository.List({}, MaxRepositoryEntries - 2);
                    if (!listing)
                    {
                        return Result<Repository>::Failure(listing.GetError());
                    }
                    if (std::ranges::any_of(listing.Value(), unexpected))
                    {
                        return Fail<Repository>(ErrorCode::Conflict);
                    }
                }
                auto lock = repository.LockRepository(Lock, initialize);
                if (!lock)
                {
                    return Result<Repository>::Failure(lock.GetError());
                }
                auto state =
                    std::make_unique<State>(std::move(repository), std::move(lock).TakeValue());
                const auto files = state->grant.List(
                    {}, initialize ? MaxRepositoryEntries - 1 : MaxRepositoryEntries, stop);
                if (!files)
                {
                    return Result<Repository>::Failure(files.GetError());
                }
                if (initialize)
                {
                    if (std::ranges::any_of(files.Value(), unexpected))
                    {
                        return Fail<Repository>(ErrorCode::Conflict);
                    }
                    auto id = NewId("r-");
                    if (!id)
                    {
                        return Result<Repository>::Failure(id.GetError());
                    }
                    state->id = std::move(id).TakeValue();
                    auto staged = StageRecord(state->grant, std::string(Marker),
                                              {{"format", Format}, {"repository", state->id}});
                    if (!staged)
                    {
                        return Result<Repository>::Failure(staged.GetError());
                    }
                    const auto publish = staged->Publish();
                    return publish ? Result<Repository>::Success(Repository(std::move(state)))
                                   : Result<Repository>::Failure(publish.GetError());
                }

                try
                {
                    const auto marker = ReadRecord(state->grant, std::string(Marker), stop);
                    if (!marker)
                    {
                        return Result<Repository>::Failure(marker.GetError());
                    }
                    state->id = marker->at("repository").get<std::string>();
                    if (!IsId(state->id, "r-") || !marker->at("format").is_number_unsigned() ||
                        marker.Value() != Json{{"format", Format}, {"repository", state->id}})
                    {
                        return Fail<Repository>(ErrorCode::IoError);
                    }
                    std::vector<std::pair<std::uint64_t, std::string_view>> commits;
                    for (const auto& entry : files.Value())
                    {
                        if (entry.directory)
                        {
                            return Fail<Repository>(ErrorCode::IoError);
                        }
                        if (entry.name == Marker || entry.name == Lock ||
                            entry.name.starts_with(StagePrefix) ||
                            (entry.name.starts_with(BlobPrefix) &&
                             Hex(std::string_view(entry.name).substr(BlobPrefix.size()), 64)))
                        {
                            continue;
                        }
                        const auto generation = CommitNumber(entry.name);
                        if (generation == 0)
                        {
                            return Fail<Repository>(ErrorCode::IoError);
                        }
                        commits.emplace_back(generation, entry.name);
                    }

                    std::ranges::sort(commits);
                    std::map<std::string, std::uint64_t, std::less<>> objects;
                    for (const auto& [generation, name] : commits)
                    {
                        if (generation != state->generation + 1)
                        {
                            return Fail<Repository>(ErrorCode::IoError);
                        }
                        const auto record = ReadRecord(state->grant, std::string(name), stop);
                        if (!record)
                        {
                            return Result<Repository>::Failure(record.GetError());
                        }
                        if (record->size() != 5 || !record->at("format").is_number_unsigned() ||
                            !record->at("generation").is_number_unsigned() ||
                            record->at("format") != Format ||
                            record->at("repository") != state->id ||
                            record->at("generation") != generation)
                        {
                            return Fail<Repository>(ErrorCode::IoError);
                        }
                        if (record->at("kind") == "profile")
                        {
                            Profile profile;
                            if (!DecodeProfile(record->at("value"), profile))
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            const auto existing =
                                std::ranges::find(state->profiles, profile.id, &Profile::id);
                            if (existing != state->profiles.end())
                            {
                                if (existing->source != profile.source)
                                {
                                    return Fail<Repository>(ErrorCode::IoError);
                                }
                                *existing = std::move(profile);
                            }
                            else if (state->profiles.size() < MaxProfiles)
                            {
                                state->profiles.push_back(std::move(profile));
                            }
                            else
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                        }
                        else if (record->at("kind") == "snapshot" ||
                                 record->at("kind") == "snapshot.job")
                        {
                            const bool job = record->at("kind") == "snapshot.job";
                            const auto& value = record->at("value");
                            const auto snapshot =
                                DecodeSnapshot(state->grant, job ? value.at("snapshot") : value,
                                               generation, checkObjects ? &objects : nullptr);
                            if (!snapshot ||
                                std::ranges::find(state->profiles, snapshot->profile,
                                                  &Profile::id) == state->profiles.end() ||
                                !state->snapshotIds.insert(snapshot->id).second)
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            if (job &&
                                (value.size() != 2 ||
                                 !state->Link(value.at("job").get_ref<const std::string&>(),
                                              JobKind::Backup, snapshot->profile, snapshot->id)))
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            state->snapshots.push_back(snapshot.Value());
                        }
                        else if (record->at("kind") == "comparison" ||
                                 record->at("kind") == "comparison.job")
                        {
                            const bool job = record->at("kind") == "comparison.job";
                            const auto& value = record->at("value");
                            Comparison comparison;
                            if (!DecodeComparison(job ? value.at("comparison") : value,
                                                  comparison) ||
                                !state->snapshotIds.contains(comparison.before) ||
                                !state->snapshotIds.contains(comparison.after) ||
                                std::ranges::find(state->comparisons, comparison.id,
                                                  &Comparison::id) != state->comparisons.end())
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            if (job &&
                                (value.size() != 2 ||
                                 !state->Link(value.at("job").get_ref<const std::string&>(),
                                              JobKind::Compare, comparison.before, comparison.id)))
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            if (job)
                            {
                                const auto linked = std::ranges::find(
                                    state->jobs, value.at("job").get_ref<const std::string&>(),
                                    &JobRecord::id);
                                if (linked->request.target != comparison.after)
                                {
                                    return Fail<Repository>(ErrorCode::IoError);
                                }
                            }
                            state->comparisons.push_back(std::move(comparison));
                        }
                        else if (record->at("kind").is_string() &&
                                 record->at("kind").get_ref<const std::string&>().starts_with(
                                     "restore."))
                        {
                            if (!ApplyRestoreRecord(
                                    state->restorations, state->snapshotIds,
                                    record->at("kind").get_ref<const std::string&>(),
                                    record->at("value")))
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                        }
                        else if (record->at("kind") == "schedule")
                        {
                            DailySchedule schedule;
                            if (!DecodeSchedule(record->at("value"), schedule) ||
                                std::ranges::find(state->profiles, schedule.profile,
                                                  &Profile::id) == state->profiles.end())
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            const auto previous = std::ranges::find(
                                state->schedules, schedule.profile, &DailySchedule::profile);
                            if (previous == state->schedules.end())
                            {
                                if (schedule.lastClaimedDay != -1 ||
                                    std::ranges::find(state->schedules, schedule.id,
                                                      &DailySchedule::id) != state->schedules.end())
                                {
                                    return Fail<Repository>(ErrorCode::IoError);
                                }
                                state->schedules.push_back(std::move(schedule));
                            }
                            else if (previous->id == schedule.id &&
                                     previous->actor == schedule.actor &&
                                     previous->lastClaimedDay == schedule.lastClaimedDay)
                            {
                                *previous = std::move(schedule);
                            }
                            else
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                        }
                        else if (record->at("kind") == "job.begin")
                        {
                            const auto& value = record->at("value");
                            JobRecord job;
                            job.id = value.at("id").get<std::string>();
                            const auto scheduleId = value.at("schedule").get<std::string>();
                            job.actor = value.value("actor", std::string{});
                            if (value.size() != (value.contains("actor") ? 5 : 4) ||
                                !IsId(job.id, "j-") ||
                                (!job.actor.empty() && !Detail::IsSafeActionIdentity(job.actor)) ||
                                !DecodeRequest(value.at("request"), job.request) ||
                                !value.at("day").is_number_integer() ||
                                std::ranges::find(state->jobs, job.id, &JobRecord::id) !=
                                    state->jobs.end())
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            const auto day = value.at("day").get<std::int64_t>();
                            if (!scheduleId.empty())
                            {
                                const auto schedule = std::ranges::find(
                                    state->schedules, scheduleId, &DailySchedule::id);
                                if (schedule == state->schedules.end() || !schedule->enabled ||
                                    job.request.kind != JobKind::Backup ||
                                    schedule->actor != job.actor ||
                                    job.request.subject != schedule->profile ||
                                    day <= schedule->lastClaimedDay || day > 3000000)
                                {
                                    return Fail<Repository>(ErrorCode::IoError);
                                }
                                schedule->lastClaimedDay = day;
                            }
                            else if (day != -1)
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            state->jobs.push_back(std::move(job));
                        }
                        else if (record->at("kind") == "job.finish")
                        {
                            const auto& value = record->at("value");
                            const auto job = std::ranges::find(
                                state->jobs, value.at("id").get_ref<const std::string&>(),
                                &JobRecord::id);
                            if (job == state->jobs.end() || Terminal(job->status))
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                            const auto proven = state->Recovered(*job);
                            if (!DecodeOutcome(value, *job) || job->resultId != proven.resultId ||
                                (proven.status != JobStatus::Interrupted &&
                                 job->status != proven.status) ||
                                (job->request.kind != JobKind::Verify &&
                                 proven.status == JobStatus::Interrupted &&
                                 job->status == JobStatus::Succeeded))
                            {
                                return Fail<Repository>(ErrorCode::IoError);
                            }
                        }
                        else
                        {
                            return Fail<Repository>(ErrorCode::IoError);
                        }
                        state->generation = generation;
                    }
                }
                catch (const Json::exception&)
                {
                    return Fail<Repository>(ErrorCode::IoError);
                }
                return Result<Repository>::Success(Repository(std::move(state)));
            });
    }

    Result<Profile> Repository::SaveProfile(Profile profile, const ResourceLease& source,
                                            std::uint64_t expectedGeneration,
                                            const ResourceLease* caller)
    {
        return Detail::GuardResult(
            [&]() -> Result<Profile>
            {
                auto& state = *state_;
                if (state.owner != std::this_thread::get_id() || state.managedActive ||
                    state.generation != expectedGeneration || state.generation == MaxGeneration)
                {
                    return Fail<Profile>(ErrorCode::Conflict);
                }
                if (!source.Permits(profile.source, ResourcePurpose::Read) ||
                    !Allows(source, ResourcePurpose::Read, caller))
                {
                    return Fail<Profile>(ErrorCode::NotFound);
                }
                auto old = std::ranges::find(state.profiles, profile.id, &Profile::id);
                const bool insert = profile.id.empty();
                if (insert)
                {
                    if (state.profiles.size() == MaxProfiles)
                    {
                        return Fail<Profile>(ErrorCode::Unavailable);
                    }
                    auto id = NewId("p-");
                    if (!id)
                    {
                        return Result<Profile>::Failure(id.GetError());
                    }
                    profile.id = std::move(id).TakeValue();
                    if (std::ranges::find(state.profiles, profile.id, &Profile::id) !=
                        state.profiles.end())
                    {
                        return Fail<Profile>(ErrorCode::Conflict);
                    }
                }
                else if (old == state.profiles.end())
                {
                    return Fail<Profile>(ErrorCode::NotFound);
                }
                else if (old->source != profile.source)
                {
                    return Fail<Profile>(ErrorCode::Conflict);
                }
                if (!ValidProfile(profile))
                {
                    return Fail<Profile>(ErrorCode::InvalidArguments);
                }
                const auto capacity = state.grant.List({}, MaxRepositoryEntries - 1);
                if (!capacity)
                {
                    return Result<Profile>::Failure(capacity.GetError());
                }
                auto output = Result<Profile>::Success(profile);
                if (insert)
                {
                    state.profiles.reserve(state.profiles.size() + 1);
                }
                const auto next = state.generation + 1;
                auto stage = StageRecord(state.grant, CommitName(next),
                                         {{"format", Format},
                                          {"repository", state.id},
                                          {"generation", next},
                                          {"kind", "profile"},
                                          {"value", EncodeProfile(profile)}});
                if (!stage)
                {
                    return Result<Profile>::Failure(stage.GetError());
                }
                if (!source.Permits(profile.source, ResourcePurpose::Read) ||
                    !Allows(source, ResourcePurpose::Read, caller))
                {
                    return Fail<Profile>(ErrorCode::Cancelled);
                }
                const auto publish = stage->Publish();
                if (!publish)
                {
                    return Result<Profile>::Failure(publish.GetError());
                }
                if (insert)
                {
                    state.profiles.push_back(std::move(profile));
                }
                else
                {
                    *old = std::move(profile);
                }
                state.generation = next;
                return output;
            });
    }

    Result<Snapshot> Repository::Backup(std::string_view profile, const ResourceLease& source,
                                        std::uint64_t expectedGeneration, std::stop_token stop)
    {
        return BackupImpl(profile, source, expectedGeneration, Operation{stop, {}, {}, {}});
    }

    Result<Snapshot> Repository::BackupImpl(std::string_view profile, const ResourceLease& source,
                                            std::uint64_t expectedGeneration,
                                            const Operation& operation)
    {
        const auto stop = operation.stop;
        return Detail::GuardResult(
            [&]() -> Result<Snapshot>
            {
                auto& state = *state_;
                if ((!operation.owner &&
                     (state.owner != std::this_thread::get_id() || state.managedActive)) ||
                    state.generation != expectedGeneration || state.generation == MaxGeneration)
                {
                    return Fail<Snapshot>(ErrorCode::Conflict);
                }
                const auto active = std::ranges::find(state.profiles, profile, &Profile::id);
                if (active == state.profiles.end() || !active->enabled ||
                    !source.Permits(active->source, ResourcePurpose::Read) ||
                    !Allows(source, ResourcePurpose::Read, operation.caller))
                {
                    return Fail<Snapshot>(ErrorCode::NotFound);
                }
                if (stop.stop_requested() || !state.grant.Active())
                {
                    return Fail<Snapshot>(ErrorCode::Cancelled);
                }
                const auto reserved = operation.job.empty() ? 1U : 3U;
                const auto capacity = state.grant.List({}, MaxRepositoryEntries - reserved, stop);
                if (!capacity)
                {
                    return Result<Snapshot>::Failure(capacity.GetError());
                }
                auto id = NewId("s-");
                if (!id)
                {
                    return Result<Snapshot>::Failure(id.GetError());
                }
                FILETIME now{};
                GetSystemTimePreciseAsFileTime(&now);
                const auto created = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) |
                                     static_cast<std::uint64_t>(now.dwLowDateTime);
                Snapshot snapshot{std::move(id).TakeValue(), active->id, state.generation + 1};
                snapshot.created = static_cast<std::int64_t>(created);
                BackupScan scan{state.grant,
                                source,
                                *active,
                                snapshot,
                                stop,
                                operation,
                                Json::array(),
                                0,
                                MaxRepositoryEntries - reserved - capacity->size(),
                                {}};
                const auto captured = scan.Walk({});
                if (!captured)
                {
                    return Result<Snapshot>::Failure(captured.GetError());
                }
                Json details{{"summary", EncodeSummary(snapshot)},
                             {"entries", std::move(scan.entries)}};
                if (!operation.job.empty())
                {
                    details = {{"job", operation.job}, {"snapshot", std::move(details)}};
                }
                auto stage =
                    StageRecord(state.grant, CommitName(snapshot.generation),
                                {{"format", Format},
                                 {"repository", state.id},
                                 {"generation", snapshot.generation},
                                 {"kind", operation.job.empty() ? "snapshot" : "snapshot.job"},
                                 {"value", std::move(details)}},
                                stop);
                if (!stage)
                {
                    return Result<Snapshot>::Failure(stage.GetError());
                }
                auto output = Result<Snapshot>::Success(snapshot);
                auto durableId = operation.job.empty() ? std::string{} : snapshot.id;
                const auto committed = operation.Commit(
                    [&]() -> Result<void>
                    {
                        const auto job =
                            std::ranges::find(state.jobs, operation.job, &JobRecord::id);
                        if (!operation.job.empty() && job == state.jobs.end())
                        {
                            return Fail<void>(ErrorCode::Conflict);
                        }
                        state.snapshots.reserve(state.snapshots.size() + 1);
                        const auto [position, inserted] = state.snapshotIds.insert(snapshot.id);
                        if (!inserted)
                        {
                            return Fail<void>(ErrorCode::Conflict);
                        }
                        if (!source.Permits(active->source, ResourcePurpose::Read) ||
                            !operation.Authorised() || stop.stop_requested())
                        {
                            state.snapshotIds.erase(position);
                            return Fail<void>(ErrorCode::Cancelled);
                        }
                        const auto publish = stage->Publish(stop);
                        if (!publish)
                        {
                            state.snapshotIds.erase(position);
                            return publish;
                        }
                        state.generation = snapshot.generation;
                        state.snapshots.push_back(std::move(snapshot));
                        if (job != state.jobs.end())
                        {
                            job->resultId = std::move(durableId);
                        }
                        return Result<void>::Success();
                    });
                return committed ? std::move(output)
                                 : Result<Snapshot>::Failure(committed.GetError());
            });
    }

    SnapshotView::SnapshotView(ResourceLease grant, std::string repository, Snapshot summary,
                               std::vector<SnapshotEntry> entries)
        : grant_(std::move(grant)), repository_(std::move(repository)),
          summary_(std::move(summary)), entries_(std::move(entries))
    {
    }

    const Snapshot& SnapshotView::Summary() const noexcept
    {
        return summary_;
    }

    Result<Page<SnapshotEntry>> SnapshotView::Entries(const std::optional<Cursor>& cursor,
                                                      std::size_t limit) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Page<SnapshotEntry>>
            {
                if (!grant_.Active())
                {
                    return Fail<Page<SnapshotEntry>>(ErrorCode::NotFound);
                }
                if (limit == 0 || limit > MaxPage)
                {
                    return Fail<Page<SnapshotEntry>>(ErrorCode::InvalidArguments);
                }
                auto first = entries_.begin();
                if (cursor)
                {
                    if (!ValidCursor(*cursor, repository_, summary_.id, summary_.generation))
                    {
                        return Fail<Page<SnapshotEntry>>(ErrorCode::Conflict);
                    }
                    first = std::ranges::lower_bound(entries_, cursor->afterPath, {},
                                                     &SnapshotEntry::path);
                    if (first == entries_.end() || first->path != cursor->afterPath ||
                        first->id != cursor->afterId)
                    {
                        return Fail<Page<SnapshotEntry>>(ErrorCode::InvalidArguments);
                    }
                    ++first;
                }
                Page<SnapshotEntry> page;
                page.revision = summary_.generation;
                const auto count =
                    (std::min)(limit, static_cast<std::size_t>(entries_.end() - first));
                const auto last = first + static_cast<std::ptrdiff_t>(count);
                page.items.assign(first, last);
                if (last != entries_.end())
                {
                    page.next = Cursor{repository_, summary_.id, summary_.generation,
                                       page.items.back().id, page.items.back().path};
                }
                return Result<Page<SnapshotEntry>>::Success(std::move(page));
            });
    }

    ComparisonView::ComparisonView(Comparison summary, std::shared_ptr<const SnapshotView> before,
                                   std::shared_ptr<const SnapshotView> after) noexcept
        : summary_(std::move(summary)), before_(std::move(before)), after_(std::move(after))
    {
    }

    const Comparison& ComparisonView::Summary() const noexcept
    {
        return summary_;
    }

    Result<Page<SnapshotChange>> ComparisonView::Changes(const std::optional<Cursor>& cursor,
                                                         std::size_t limit) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Page<SnapshotChange>>
            {
                if (!before_->grant_.Active() || !after_->grant_.Active())
                {
                    return Fail<Page<SnapshotChange>>(ErrorCode::NotFound);
                }
                if (limit == 0 || limit > MaxPage)
                {
                    return Fail<Page<SnapshotChange>>(ErrorCode::InvalidArguments);
                }
                Page<SnapshotChange> page;
                FilePath key;
                if (cursor)
                {
                    if (!ValidCursor(*cursor, before_->repository_, summary_.id, 0))
                    {
                        return Fail<Page<SnapshotChange>>(ErrorCode::Conflict);
                    }
                    if (!SafePath(cursor->afterPath) || !cursor->afterId.empty())
                    {
                        return Fail<Page<SnapshotChange>>(ErrorCode::InvalidArguments);
                    }
                    key = cursor->afterPath;
                }
                MergeChanges(
                    before_->entries_, after_->entries_, key,
                    [&](ChangeKind kind, const FilePath& path, std::string_view old,
                        std::string_view next)
                    {
                        if (page.items.size() == limit)
                        {
                            page.next = Cursor{
                                before_->repository_, summary_.id, 0, {}, page.items.back().path};
                            return false;
                        }
                        page.items.push_back({kind, path, std::string(old), std::string(next)});
                        return true;
                    });
                return Result<Page<SnapshotChange>>::Success(std::move(page));
            });
    }

    Result<Profile> Repository::GetProfile(std::string_view id) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Profile>
            {
                const auto found = std::ranges::find(state_->profiles, id, &Profile::id);
                return state_->grant.Active() && found != state_->profiles.end()
                           ? Result<Profile>::Success(*found)
                           : Fail<Profile>(ErrorCode::NotFound);
            });
    }

    Result<Page<Profile>> Repository::ListProfiles(const std::optional<Cursor>& cursor,
                                                   std::size_t limit) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Page<Profile>>
            {
                if (!state_->grant.Active())
                {
                    return Fail<Page<Profile>>(ErrorCode::NotFound);
                }
                return CatalogPage(Profiles(), cursor, limit, state_->id, "profiles",
                                   state_->generation,
                                   [](const Profile&)
                                   {
                                       return true;
                                   });
            });
    }

    Result<Page<Snapshot>> Repository::ListSnapshots(std::string_view profile,
                                                     const std::optional<Cursor>& cursor,
                                                     std::size_t limit) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Page<Snapshot>>
            {
                if (!state_->grant.Active() ||
                    std::ranges::find(state_->profiles, profile, &Profile::id) ==
                        state_->profiles.end())
                {
                    return Fail<Page<Snapshot>>(ErrorCode::NotFound);
                }
                return CatalogPage(Snapshots(), cursor, limit, state_->id,
                                   "snapshots/" + std::string(profile), state_->generation,
                                   [&](const Snapshot& item)
                                   {
                                       return item.profile == profile;
                                   });
            });
    }

    Result<std::shared_ptr<const SnapshotView>> Repository::LoadSnapshot(std::string_view id) const
    {
        using Out = Result<std::shared_ptr<const SnapshotView>>;
        return Detail::GuardResult(
            [&]() -> Out
            {
                const auto wanted = std::ranges::find(state_->snapshots, id, &Snapshot::id);
                if (!state_->grant.Active() || wanted == state_->snapshots.end())
                {
                    return Fail<std::shared_ptr<const SnapshotView>>(ErrorCode::NotFound);
                }
                const auto record = ReadRecord(state_->grant, CommitName(wanted->generation));
                if (!record)
                {
                    return Out::Failure(record.GetError());
                }
                try
                {
                    std::vector<SnapshotEntry> entries;
                    const bool job = record->at("kind") == "snapshot.job";
                    if ((!job && record->at("kind") != "snapshot") ||
                        record->at("format") != Format ||
                        record->at("generation") != wanted->generation ||
                        record->at("repository") != state_->id)
                    {
                        return Fail<std::shared_ptr<const SnapshotView>>(ErrorCode::IoError);
                    }
                    const auto& value = record->at("value");
                    auto summary = DecodeSnapshot(state_->grant, job ? value.at("snapshot") : value,
                                                  wanted->generation, nullptr, &entries);
                    if (!summary || EncodeSummary(summary.Value()) != EncodeSummary(*wanted))
                    {
                        return Fail<std::shared_ptr<const SnapshotView>>(ErrorCode::IoError);
                    }
                    return Out::Success(std::shared_ptr<const SnapshotView>(
                        new SnapshotView(state_->grant, state_->id, std::move(summary).TakeValue(),
                                         std::move(entries))));
                }
                catch (const Json::exception&)
                {
                    return Fail<std::shared_ptr<const SnapshotView>>(ErrorCode::IoError);
                }
            });
    }

    Result<ComparisonView> Repository::Compare(std::string_view before, std::string_view after,
                                               std::stop_token stop)
    {
        return CompareImpl(before, after, Operation{stop, {}, {}, {}});
    }

    Result<ComparisonView> Repository::CompareImpl(std::string_view before, std::string_view after,
                                                   const Operation& operation)
    {
        const auto stop = operation.stop;
        return Detail::GuardResult(
            [&]() -> Result<ComparisonView>
            {
                if (!operation.owner &&
                    (state_->owner != std::this_thread::get_id() || state_->managedActive))
                {
                    return Fail<ComparisonView>(ErrorCode::Conflict);
                }
                const auto reserved = state_->Reserve(operation.job.empty() ? 1 : 3, stop);
                if (!reserved)
                {
                    return Result<ComparisonView>::Failure(reserved.GetError());
                }
                auto old = LoadSnapshot(before);
                auto next = before == after ? old : LoadSnapshot(after);
                if (!old || !next)
                {
                    return Result<ComparisonView>::Failure(!old ? old.GetError() : next.GetError());
                }
                auto id = NewId("c-");
                if (!id)
                {
                    return Result<ComparisonView>::Failure(id.GetError());
                }
                Comparison result{std::move(id).TakeValue(), std::string(before),
                                  std::string(after)};
                MergeChanges(
                    old.Value()->entries_, next.Value()->entries_, {},
                    [&](ChangeKind kind, const FilePath&, std::string_view, std::string_view)
                    {
                        if (kind == ChangeKind::Added)
                        {
                            ++result.added;
                        }
                        else if (kind == ChangeKind::Removed)
                        {
                            ++result.removed;
                        }
                        else
                        {
                            ++result.modified;
                        }
                        return true;
                    },
                    stop);
                if (stop.stop_requested())
                {
                    return Fail<ComparisonView>(ErrorCode::Cancelled);
                }
                ComparisonView output(result, std::move(old).TakeValue(),
                                      std::move(next).TakeValue());
                auto durableId = operation.job.empty() ? std::string{} : result.id;
                const auto published = operation.Commit(
                    [&]
                    {
                        if (!operation.Authorised())
                        {
                            return Fail<void>(ErrorCode::Cancelled);
                        }
                        const auto job =
                            std::ranges::find(state_->jobs, operation.job, &JobRecord::id);
                        if (!operation.job.empty() && job == state_->jobs.end())
                        {
                            return Fail<void>(ErrorCode::Conflict);
                        }
                        state_->comparisons.reserve(state_->comparisons.size() + 1);
                        const auto committed =
                            operation.job.empty()
                                ? state_->Append("comparison", EncodeComparison(result), stop)
                                : state_->Append("comparison.job",
                                                 {{"job", operation.job},
                                                  {"comparison", EncodeComparison(result)}},
                                                 stop);
                        if (committed)
                        {
                            state_->comparisons.push_back(std::move(result));
                            if (job != state_->jobs.end())
                            {
                                job->resultId = std::move(durableId);
                            }
                        }
                        return committed;
                    });
                if (!published)
                {
                    return Result<ComparisonView>::Failure(published.GetError());
                }
                return Result<ComparisonView>::Success(std::move(output));
            });
    }

    Result<ComparisonView> Repository::LoadComparison(std::string_view id) const
    {
        return Detail::GuardResult(
            [&]() -> Result<ComparisonView>
            {
                const auto found = std::ranges::find(state_->comparisons, id, &Comparison::id);
                if (!state_->grant.Active() || found == state_->comparisons.end())
                {
                    return Fail<ComparisonView>(ErrorCode::NotFound);
                }
                auto old = LoadSnapshot(found->before);
                auto next = found->before == found->after ? old : LoadSnapshot(found->after);
                if (!old || !next)
                {
                    return Result<ComparisonView>::Failure(!old ? old.GetError() : next.GetError());
                }
                return Result<ComparisonView>::Success(ComparisonView(
                    *found, std::move(old).TakeValue(), std::move(next).TakeValue()));
            });
    }

    Result<IntegrityReport> SnapshotView::Verify(std::stop_token stop,
                                                 const Delegate<void(JobProgress)>& progress) const
    {
        return Detail::GuardResult(
            [&]() -> Result<IntegrityReport>
            {
                if (!grant_.Active())
                {
                    return Fail<IntegrityReport>(ErrorCode::NotFound);
                }
                IntegrityReport report;
                std::map<std::string_view, std::uint64_t> verified;
                for (const auto& entry : entries_)
                {
                    if (stop.stop_requested() || !grant_.Active())
                    {
                        return Fail<IntegrityReport>(ErrorCode::Cancelled);
                    }
                    if (entry.directory)
                    {
                        continue;
                    }
                    const auto reused = verified.find(entry.digest);
                    if (reused != verified.end())
                    {
                        if (reused->second == entry.size)
                        {
                            continue;
                        }
                        report.issue = IntegrityIssue::WrongLength;
                    }
                    else
                    {
                        const auto actual =
                            ReadContent(grant_, FilePath{std::string(BlobPrefix) + entry.digest},
                                        stop, nullptr, entry.size);
                        if (!actual)
                        {
                            const auto code = actual.GetError().Code();
                            if (code == ErrorCode::Cancelled)
                            {
                                return Result<IntegrityReport>::Failure(actual.GetError());
                            }
                            const auto reason = actual.GetError().Reason();
                            report.issue =
                                reason == "payload_too_large" ? IntegrityIssue::WrongLength
                                : code == ErrorCode::NotFound ? IntegrityIssue::MissingObject
                                                              : IntegrityIssue::Unavailable;
                        }
                        else if (actual->info.size != entry.size)
                        {
                            report.issue = IntegrityIssue::WrongLength;
                        }
                        else if (actual->digest != entry.digest)
                        {
                            report.issue = IntegrityIssue::WrongDigest;
                        }
                        else
                        {
                            verified.emplace(entry.digest, entry.size);
                            ++report.objects;
                            report.bytes += entry.size;
                            if (progress)
                            {
                                progress({report.objects, report.bytes});
                            }
                        }
                    }
                    if (report.issue != IntegrityIssue::None)
                    {
                        report.entry = entry.id;
                        break;
                    }
                }
                return Result<IntegrityReport>::Success(std::move(report));
            });
    }

    Result<IntegrityReport> Repository::Diagnose(ResourceLease repository,
                                                 std::string_view snapshot, std::stop_token stop)
    {
        if (stop.stop_requested())
        {
            return Fail<IntegrityReport>(ErrorCode::Cancelled);
        }
        auto store = Load(std::move(repository), false, false, stop);
        if (!store)
        {
            if (store.GetError().Code() != ErrorCode::IoError)
            {
                return Result<IntegrityReport>::Failure(store.GetError());
            }
            return Result<IntegrityReport>::Success(
                IntegrityReport{IntegrityIssue::Catalog, {}, 0, 0});
        }
        const auto view = store->LoadSnapshot(snapshot);
        if (!view)
        {
            return Result<IntegrityReport>::Failure(view.GetError());
        }
        return view.Value()->Verify(stop);
    }

    Result<RestoreReport> Repository::GetRestore(std::string_view id) const
    {
        return Detail::GuardResult(
            [&]() -> Result<RestoreReport>
            {
                const auto found = state_->restorations.find(id);
                return state_->grant.Active() && found != state_->restorations.end()
                           ? Result<RestoreReport>::Success(found->second)
                           : Fail<RestoreReport>(ErrorCode::NotFound);
            });
    }

    Result<RestoreReport> Repository::Restore(std::string_view snapshot,
                                              std::span<const std::string> selection,
                                              const ResourceLease& destination,
                                              std::stop_token stop)
    {
        return RestoreImpl(snapshot, selection, destination, Operation{stop, {}, {}, {}});
    }

    Result<RestoreReport> Repository::RestoreImpl(std::string_view snapshot,
                                                  std::span<const std::string> selection,
                                                  const ResourceLease& destination,
                                                  const Operation& operation)
    {
        const auto stop = operation.stop;
        return Detail::GuardResult(
            [&]() -> Result<RestoreReport>
            {
                if (!operation.owner &&
                    (state_->owner != std::this_thread::get_id() || state_->managedActive))
                {
                    return Fail<RestoreReport>(ErrorCode::Conflict);
                }
                if (selection.empty() || selection.size() > 64)
                {
                    return Fail<RestoreReport>(ErrorCode::InvalidArguments);
                }
                if (!Allows(destination, ResourcePurpose::RestoreWrite, operation.caller))
                {
                    return Fail<RestoreReport>(ErrorCode::NotFound);
                }
                const auto snapshotView = LoadSnapshot(snapshot);
                if (!snapshotView)
                {
                    return Result<RestoreReport>::Failure(snapshotView.GetError());
                }
                const auto& entries = snapshotView.Value()->entries_;
                std::vector<const SnapshotEntry*> targets;
                targets.reserve(selection.size());
                for (const auto& id : selection)
                {
                    const auto item = std::ranges::find(entries, id, &SnapshotEntry::id);
                    if (item == entries.end())
                    {
                        return Fail<RestoreReport>(ErrorCode::NotFound);
                    }
                    if (std::ranges::any_of(
                            targets,
                            [&](const SnapshotEntry* other)
                            {
                                const auto first = std::span(other->path);
                                const auto second = std::span(item->path);
                                const auto common = (std::min)(first.size(), second.size());
                                return std::ranges::equal(first.first(common), second.first(common),
                                                          SameLeaf) &&
                                       (first.size() == second.size() ||
                                        (first.size() < second.size() ? !other->directory
                                                                      : !item->directory));
                            }))
                    {
                        return Fail<RestoreReport>(ErrorCode::Conflict);
                    }
                    const auto preflight = destination.CheckRestoreTarget(item->path, stop);
                    if (!preflight)
                    {
                        return Result<RestoreReport>::Failure(preflight.GetError());
                    }
                    targets.push_back(&*item);
                }
                std::ranges::sort(targets, {}, &SnapshotEntry::path);
                const auto space =
                    state_->Reserve((operation.job.empty() ? 2 : 4) + targets.size() * 2, stop);
                if (!space)
                {
                    return Result<RestoreReport>::Failure(space.GetError());
                }
                auto restoreId = operation.job.empty()
                                     ? NewId("rstr-")
                                     : Result<std::string>::Success(std::string(operation.job));
                if (!restoreId)
                {
                    return Result<RestoreReport>::Failure(restoreId.GetError());
                }

                std::vector<std::string> ordered;
                RestoreReport result{restoreId.Value(), std::string(snapshot), {}, false, {}};
                for (const auto* target : targets)
                {
                    ordered.push_back(target->id);
                    result.entries.push_back({target->id, RestoreDisposition::Pending});
                }
                const auto admission = operation.Commit(
                    [&]() -> Result<void>
                    {
                        const auto [position, inserted] =
                            state_->restorations.emplace(result.id, result);
                        if (!inserted)
                        {
                            return Fail<void>(ErrorCode::Conflict);
                        }
                        const auto committed = state_->Append("restore.begin",
                                                              {{"id", result.id},
                                                               {"snapshot", result.snapshot},
                                                               {"entries", ordered}},
                                                              stop);
                        if (!committed)
                        {
                            state_->restorations.erase(position);
                        }
                        return committed;
                    });
                if (!admission)
                {
                    return Result<RestoreReport>::Failure(admission.GetError());
                }

                const auto restoreFile = [&](const SnapshotEntry& target) -> Result<void>
                {
                    if (stop.stop_requested() ||
                        !Allows(destination, ResourcePurpose::RestoreWrite, operation.caller))
                    {
                        return Fail<void>(ErrorCode::Cancelled);
                    }
                    const auto path = std::span(target.path);
                    const auto directories = operation.Commit(
                        [&]() -> Result<void>
                        {
                            if (!Allows(destination, ResourcePurpose::RestoreWrite,
                                        operation.caller))
                            {
                                return Fail<void>(ErrorCode::Cancelled);
                            }
                            return destination.CreateRestoreDirectories(
                                target.directory ? path : path.first(path.size() - 1),
                                target.directory, stop);
                        });
                    if (!directories || target.directory)
                    {
                        return directories;
                    }
                    auto stage = destination.BeginRestoreFile(path, stop);
                    if (!stage)
                    {
                        return Result<void>::Failure(stage.GetError());
                    }
                    const auto content = ReadContent(
                        state_->grant, FilePath{std::string(BlobPrefix) + target.digest}, stop,
                        &stage.Value(), target.size);
                    if (!content)
                    {
                        return Result<void>::Failure(content.GetError());
                    }
                    if (content->info.size != target.size || content->digest != target.digest)
                    {
                        return Fail<void>(ErrorCode::IoError);
                    }
                    const auto timestamp = stage->SetRestoreLastWrite(target.lastWrite, stop);
                    if (!timestamp)
                    {
                        return timestamp;
                    }
                    const auto flushed = stage->Flush(stop);
                    if (!flushed)
                    {
                        return flushed;
                    }
                    return operation.Commit(
                        [&]() -> Result<void>
                        {
                            if (!Allows(destination, ResourcePurpose::RestoreWrite,
                                        operation.caller))
                            {
                                return Fail<void>(ErrorCode::Cancelled);
                            }
                            return stage->Publish(stop);
                        });
                };

                for (std::size_t index = 0; index < targets.size(); ++index)
                {
                    auto& item = result.entries[index];
                    const auto intent = operation.Commit(
                        [&]
                        {
                            const auto committed = state_->Append(
                                "restore.intent", {{"id", result.id}, {"entry", item.entry}}, stop);
                            if (committed)
                            {
                                state_->restorations.at(result.id).entries[index].disposition =
                                    RestoreDisposition::Unconfirmed;
                            }
                            return committed;
                        });
                    if (!intent)
                    {
                        result.error = intent.GetError().Code();
                        break;
                    }
                    item.disposition = RestoreDisposition::Unconfirmed;
                    const auto written = restoreFile(*targets[index]);
                    const auto receipt = operation.Commit(
                        [&]
                        {
                            const auto committed =
                                state_->Append("restore.item", {{"id", result.id},
                                                                {"entry", item.entry},
                                                                {"published", bool(written)}});
                            if (committed)
                            {
                                state_->restorations.at(result.id).entries[index].disposition =
                                    written ? RestoreDisposition::Published
                                            : RestoreDisposition::Failed;
                            }
                            return committed;
                        });
                    if (!receipt)
                    {
                        return Result<RestoreReport>::Failure(receipt.GetError());
                    }
                    item.disposition =
                        written ? RestoreDisposition::Published : RestoreDisposition::Failed;
                    if (!written)
                    {
                        result.error = written.GetError().Code();
                        break;
                    }
                    operation.Report({index + 1, 0});
                }
                const Json error =
                    result.error ? Json(static_cast<unsigned>(*result.error)) : Json(nullptr);
                const auto done = operation.Commit(
                    [&]
                    {
                        const auto committed =
                            state_->Append("restore.finish", {{"id", result.id}, {"error", error}});
                        if (committed)
                        {
                            auto& stored = state_->restorations.at(result.id);
                            stored.error = result.error;
                            stored.finished = true;
                        }
                        return committed;
                    });
                if (!done)
                {
                    return Result<RestoreReport>::Failure(done.GetError());
                }
                result.finished = true;
                return Result<RestoreReport>::Success(std::move(result));
            });
    }

    Result<JobRecord> Repository::GetJob(std::string_view id) const
    {
        return Detail::GuardResult(
            [&]() -> Result<JobRecord>
            {
                const auto found = std::ranges::find(state_->jobs, id, &JobRecord::id);
                if (!state_->grant.Active() || found == state_->jobs.end())
                {
                    return Fail<JobRecord>(ErrorCode::NotFound);
                }
                return Result<JobRecord>::Success(
                    state_->managedActive ? *found : state_->Recovered(*found));
            });
    }

    Result<Page<JobRecord>> Repository::ListJobs(const std::optional<Cursor>& cursor,
                                                 std::size_t limit) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Page<JobRecord>>
            {
                if (!state_->grant.Active())
                {
                    return Fail<Page<JobRecord>>(ErrorCode::NotFound);
                }
                auto page = CatalogPage(std::span<const JobRecord>(state_->jobs), cursor, limit,
                                        state_->id, "jobs", state_->generation,
                                        [](const JobRecord&)
                                        {
                                            return true;
                                        });
                if (page && !state_->managedActive)
                {
                    for (auto& item : page->items)
                    {
                        item = state_->Recovered(std::move(item));
                    }
                }
                return page;
            });
    }

    Result<DailySchedule> Repository::SaveSchedule(DailySchedule schedule,
                                                   std::uint64_t expectedGeneration)
    {
        return Detail::GuardResult(
            [&]() -> Result<DailySchedule>
            {
                auto& state = *state_;
                if (state.owner != std::this_thread::get_id() || state.managedActive ||
                    state.generation != expectedGeneration)
                {
                    return Fail<DailySchedule>(ErrorCode::Conflict);
                }
                if (schedule.utcMinute >= 1440)
                {
                    return Fail<DailySchedule>(ErrorCode::InvalidArguments);
                }
                if (!schedule.actor.empty() && !Detail::IsSafeActionIdentity(schedule.actor))
                {
                    return Fail<DailySchedule>(ErrorCode::InvalidArguments);
                }
                const auto profile =
                    std::ranges::find(state.profiles, schedule.profile, &Profile::id);
                if (profile == state.profiles.end())
                {
                    return Fail<DailySchedule>(ErrorCode::NotFound);
                }
                const auto old =
                    std::ranges::find(state.schedules, schedule.profile, &DailySchedule::profile);
                const bool insert = old == state.schedules.end();
                if (insert)
                {
                    if (!schedule.id.empty())
                    {
                        return Fail<DailySchedule>(ErrorCode::InvalidArguments);
                    }
                    auto id = NewId("sc-");
                    if (!id)
                    {
                        return Result<DailySchedule>::Failure(id.GetError());
                    }
                    schedule.id = std::move(id).TakeValue();
                    schedule.lastClaimedDay = -1;
                    state.schedules.reserve(state.schedules.size() + 1);
                }
                else
                {
                    if (schedule.id != old->id)
                    {
                        return Fail<DailySchedule>(ErrorCode::Conflict);
                    }
                    schedule.lastClaimedDay = old->lastClaimedDay;
                    if (schedule.actor != old->actor)
                    {
                        return Fail<DailySchedule>(ErrorCode::NotFound);
                    }
                }
                const auto available = state.Reserve(1);
                if (!available)
                {
                    return Result<DailySchedule>::Failure(available.GetError());
                }
                auto output = Result<DailySchedule>::Success(schedule);
                const auto written = state.Append("schedule", EncodeSchedule(schedule));
                if (!written)
                {
                    return Result<DailySchedule>::Failure(written.GetError());
                }
                if (insert)
                {
                    state.schedules.push_back(std::move(schedule));
                }
                else
                {
                    *old = std::move(schedule);
                }
                return output;
            });
    }

    Result<DailySchedule> Repository::GetSchedule(std::string_view id) const
    {
        return Detail::GuardResult(
            [&]() -> Result<DailySchedule>
            {
                const auto found = std::ranges::find(state_->schedules, id, &DailySchedule::id);
                return state_->grant.Active() && found != state_->schedules.end()
                           ? Result<DailySchedule>::Success(*found)
                           : Fail<DailySchedule>(ErrorCode::NotFound);
            });
    }

    Result<Page<DailySchedule>> Repository::ListSchedules(const std::optional<Cursor>& cursor,
                                                          std::size_t limit) const
    {
        return Detail::GuardResult(
            [&]() -> Result<Page<DailySchedule>>
            {
                if (!state_->grant.Active())
                {
                    return Fail<Page<DailySchedule>>(ErrorCode::NotFound);
                }
                return CatalogPage(std::span<const DailySchedule>(state_->schedules), cursor, limit,
                                   state_->id, "schedules", state_->generation,
                                   [](const DailySchedule&)
                                   {
                                       return true;
                                   });
            });
    }

    Result<std::vector<DailySchedule>> Repository::Due(std::chrono::sys_seconds now,
                                                       std::chrono::sys_seconds started) const
    {
        return Detail::GuardResult(
            [&]() -> Result<std::vector<DailySchedule>>
            {
                using namespace std::chrono;
                const auto day = floor<days>(now);
                const auto ordinal = day.time_since_epoch().count();
                std::vector<DailySchedule> result;
                for (const auto& schedule : state_->schedules)
                {
                    const auto deadline = day + minutes(schedule.utcMinute);
                    if (schedule.enabled && ordinal > schedule.lastClaimedDay &&
                        deadline >= started && now >= deadline && now < deadline + minutes(1))
                    {
                        result.push_back(schedule);
                    }
                }
                std::ranges::sort(result, {}, &DailySchedule::id);
                return Result<std::vector<DailySchedule>>::Success(std::move(result));
            });
    }

    Result<JobRecord> Repository::Admit(JobRequest request, std::string_view scheduleId,
                                        std::int64_t utcDay, std::string actor)
    {
        return Detail::GuardResult(
            [&]() -> Result<JobRecord>
            {
                auto& state = *state_;
                if (state.owner != std::this_thread::get_id() || state.managedActive)
                {
                    return Fail<JobRecord>(ErrorCode::Conflict);
                }
                if (!ValidRequest(request) ||
                    (!actor.empty() && !Detail::IsSafeActionIdentity(actor)))
                {
                    return Fail<JobRecord>(ErrorCode::InvalidArguments);
                }
                if (request.kind == JobKind::Backup)
                {
                    const auto profile =
                        std::ranges::find(state.profiles, request.subject, &Profile::id);
                    if (profile == state.profiles.end() || !profile->enabled)
                    {
                        return Fail<JobRecord>(ErrorCode::NotFound);
                    }
                }
                else if (!state.snapshotIds.contains(request.subject) ||
                         (request.kind == JobKind::Compare &&
                          !state.snapshotIds.contains(request.target)))
                {
                    return Fail<JobRecord>(ErrorCode::NotFound);
                }
                auto schedule = state.schedules.end();
                if (!scheduleId.empty())
                {
                    schedule = std::ranges::find(state.schedules, scheduleId, &DailySchedule::id);
                    if (schedule == state.schedules.end() || !schedule->enabled ||
                        request.kind != JobKind::Backup || request.subject != schedule->profile ||
                        schedule->actor != actor || utcDay <= schedule->lastClaimedDay ||
                        utcDay > 3000000)
                    {
                        return Fail<JobRecord>(ErrorCode::Conflict);
                    }
                }
                const std::size_t records = request.kind == JobKind::Restore
                                                ? 5 + request.selection.size() * 2
                                            : request.kind == JobKind::Verify ? 3
                                                                              : 4;
                const auto available = state.Reserve(records);
                if (!available)
                {
                    return Result<JobRecord>::Failure(available.GetError());
                }
                auto id = NewId("j-");
                if (!id)
                {
                    return Result<JobRecord>::Failure(id.GetError());
                }
                JobRecord job;
                job.id = std::move(id).TakeValue();
                job.request = std::move(request);
                job.actor = std::move(actor);
                state.jobs.reserve(state.jobs.size() + 1);
                auto output = Result<JobRecord>::Success(job);
                const auto admitted =
                    state.Append("job.begin", {{"id", job.id},
                                               {"request", EncodeRequest(job.request)},
                                               {"schedule", scheduleId},
                                               {"day", utcDay},
                                               {"actor", job.actor}});
                if (!admitted)
                {
                    return Result<JobRecord>::Failure(admitted.GetError());
                }
                if (schedule != state.schedules.end())
                {
                    schedule->lastClaimedDay = utcDay;
                }
                state.jobs.push_back(std::move(job));
                state.managedActive = true;
                return output;
            });
    }

    Result<void> Repository::Finish(JobRecord outcome)
    {
        return Detail::GuardResult(
            [&]() -> Result<void>
            {
                auto& state = *state_;
                const auto job = std::ranges::find(state.jobs, outcome.id, &JobRecord::id);
                if (!Terminal(outcome.status) || job == state.jobs.end() || Terminal(job->status))
                {
                    return Fail<void>(ErrorCode::Conflict);
                }
                if (job->request.kind == JobKind::Restore && state.restorations.contains(job->id))
                {
                    outcome.resultId = job->id;
                    const auto& restore = state.restorations.at(job->id);
                    if (restore.finished)
                    {
                        const auto recovered = state.Recovered(*job);
                        outcome.status = recovered.status;
                        outcome.error = recovered.error;
                    }
                }
                else if (!job->resultId.empty())
                {
                    outcome.resultId = job->resultId;
                    outcome.status = JobStatus::Succeeded;
                    outcome.error.reset();
                }
                const auto committed = state.Append("job.finish", EncodeOutcome(outcome));
                if (committed)
                {
                    *job = std::move(outcome);
                    state.managedActive = false;
                }
                return committed;
            });
    }

    Result<void> Repository::RecoverJobs()
    {
        return Detail::GuardResult(
            [&]() -> Result<void>
            {
                for (const auto& job : state_->jobs)
                {
                    if (!Terminal(job.status))
                    {
                        const auto space = state_->Reserve(1);
                        if (!space)
                        {
                            return space;
                        }
                        const auto finished = Finish(state_->Recovered(job));
                        if (!finished)
                        {
                            return finished;
                        }
                    }
                }
                return Result<void>::Success();
            });
    }

    bool Repository::AllowsCaller(const ResourceLease& caller) const noexcept
    {
        return state_->grant.SharesRepository(caller);
    }

    bool Repository::Allows(const ResourceLease& lease, ResourcePurpose purpose,
                            const ResourceLease* caller) const noexcept
    {
        return lease.Allows(purpose) &&
               (caller ? AllowsCaller(*caller) && caller->SharesAuthority(lease)
                       : state_->grant.SharesAuthority(lease));
    }
} // namespace Parity::Vault
