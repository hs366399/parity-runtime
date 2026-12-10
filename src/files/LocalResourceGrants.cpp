#include <Parity/Resources/LocalResourceGrants.h>

#include <algorithm>
#include <array>
#include <functional>
#include <utility>

namespace Parity
{
    namespace Detail
    {
        struct LocalGrant
        {
            std::thread::id owner;
            ActionPrincipal principal;
            ResourceId id;
            ResourcePurpose purpose;
            RootedFiles root;
            std::stop_token closing;
            std::stop_source revoked = {};

            bool Active() const noexcept
            {
                return !closing.stop_requested() && !revoked.stop_requested() &&
                       principal.IsActive();
            }
        };
    } // namespace Detail

    namespace
    {
        template <typename T> Result<T> Reject(ErrorCode code)
        {
            return Result<T>::Failure(Error::Builtin(code));
        }

        bool WritePurpose(ResourcePurpose purpose) noexcept
        {
            return purpose == ResourcePurpose::RepositoryWrite ||
                   purpose == ResourcePurpose::RestoreWrite;
        }
    } // namespace

    ResourceRepositoryLock::ResourceRepositoryLock(std::shared_ptr<Detail::LocalGrant> grant,
                                                   ReadFile file) noexcept
        : grant_(std::move(grant)), file_(std::move(file))
    {
    }

    PreparedResourceWrite::PreparedResourceWrite(std::shared_ptr<Detail::LocalGrant> grant,
                                                 RootedFiles::StagedFile file) noexcept
        : grant_(std::move(grant)), file_(std::move(file))
    {
    }

    Result<void> PreparedResourceWrite::Publish(std::stop_token stop)
    {
        if (!grant_ || grant_->owner != std::this_thread::get_id())
        {
            return Reject<void>(ErrorCode::Conflict);
        }
        auto staged = std::move(file_);
        // Grant and principal revocation share the owner's turn with publication.
        if (stop.stop_requested() || !grant_->Active())
        {
            return Reject<void>(ErrorCode::Cancelled);
        }
        return staged.Publish();
    }

    Result<void> PreparedResourceWrite::Append(std::span<const std::byte> bytes,
                                               std::stop_token stop)
    {
        if (!grant_ || !file_.IsStreaming())
        {
            return Reject<void>(ErrorCode::Conflict);
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            file_.Invalidate();
            return Reject<void>(ErrorCode::Cancelled);
        }
        const auto appended = file_.Append(bytes);
        if (!appended)
        {
            file_.Invalidate();
            return appended;
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            file_.Invalidate();
            return Reject<void>(ErrorCode::Cancelled);
        }
        return appended;
    }

    Result<void> PreparedResourceWrite::Flush(std::stop_token stop)
    {
        if (!grant_ || !file_.IsStreaming())
        {
            return Reject<void>(ErrorCode::Conflict);
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            file_.Invalidate();
            return Reject<void>(ErrorCode::Cancelled);
        }
        const auto synced = file_.Flush();
        if (!synced)
        {
            file_.Invalidate();
            return synced;
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            file_.Invalidate();
            return Reject<void>(ErrorCode::Cancelled);
        }
        return synced;
    }

    Result<void> PreparedResourceWrite::SetRestoreLastWrite(std::int64_t ticks,
                                                            std::stop_token stop)
    {
        if (!grant_ || grant_->purpose != ResourcePurpose::RestoreWrite || !file_.IsStreaming())
        {
            return Reject<void>(ErrorCode::NotFound);
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            file_.Invalidate();
            return Reject<void>(ErrorCode::Cancelled);
        }
        const auto set = file_.SetLastWrite(ticks);
        if (!set)
        {
            file_.Invalidate();
        }
        return set;
    }

    ResourceLease::ResourceLease(std::shared_ptr<Detail::LocalGrant> grant) noexcept
        : grant_(std::move(grant))
    {
    }

    std::stop_token ResourceLease::Revocation() const noexcept
    {
        return grant_ ? grant_->revoked.get_token() : std::stop_token{};
    }

    bool ResourceLease::Active() const noexcept
    {
        return grant_ && grant_->Active();
    }

    bool ResourceLease::Permits(ResourceId id, ResourcePurpose purpose) const noexcept
    {
        return Allows(purpose) && grant_->id == id;
    }

    bool ResourceLease::Allows(ResourcePurpose purpose) const noexcept
    {
        return Active() && grant_->purpose == purpose;
    }

    bool ResourceLease::SharesAuthority(const ResourceLease& other) const noexcept
    {
        return Active() && other.Active() && grant_->closing == other.grant_->closing &&
               grant_->principal == other.grant_->principal;
    }

    bool ResourceLease::SharesRepository(const ResourceLease& other) const noexcept
    {
        return Allows(ResourcePurpose::RepositoryWrite) &&
               other.Allows(ResourcePurpose::RepositoryWrite) &&
               grant_->closing == other.grant_->closing &&
               grant_->root.SameGrantRoot(other.grant_->root);
    }

    Result<std::vector<FileEntry>> ResourceLease::List(std::span<const std::string> path,
                                                       std::size_t limit,
                                                       std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose == ResourcePurpose::RestoreWrite)
        {
            return Reject<std::vector<FileEntry>>(ErrorCode::NotFound);
        }
        if (stop.stop_requested() || !Active())
        {
            return Reject<std::vector<FileEntry>>(ErrorCode::Cancelled);
        }
        std::stop_source cancellation;
        const auto requestStop = [&cancellation]() noexcept
        {
            cancellation.request_stop();
        };
        const std::stop_callback stopped(stop, requestStop);
        const std::stop_callback revoked(Revocation(), requestStop);
        auto entries = grant_->root.ListGranted(path, limit, cancellation.get_token());
        return stop.stop_requested() || !Active()
                   ? Reject<std::vector<FileEntry>>(ErrorCode::Cancelled)
                   : std::move(entries);
    }

    Result<FileReadInfo>
    ResourceLease::Stream(std::span<const std::string> path,
                          const Delegate<Result<void>(std::span<const std::byte>)>& consume,
                          std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose == ResourcePurpose::RestoreWrite)
        {
            return Reject<FileReadInfo>(ErrorCode::NotFound);
        }
        if (stop.stop_requested() || !Active())
        {
            return Reject<FileReadInfo>(ErrorCode::Cancelled);
        }
        std::uint64_t processed = 0;
        const auto readChunks = [&](ReadFile& file) -> Result<void>
        {
            std::array<std::byte, 64 * 1024> buffer;
            while (!stop.stop_requested() && Active())
            {
                const auto read = file.Read(buffer, stop);
                if (!read)
                {
                    return Result<void>::Failure(read.GetError());
                }
                if (stop.stop_requested() || !Active())
                {
                    break;
                }
                if (read.Value() == 0)
                {
                    return Result<void>::Success();
                }
                const auto next = consume(std::span(buffer).first(read.Value()));
                if (!next)
                {
                    return next;
                }
                processed += read.Value();
            }
            return Reject<void>(ErrorCode::Cancelled);
        };
        const auto info = grant_->root.StreamGranted(path, std::cref(readChunks), stop);
        if (stop.stop_requested() || !Active())
        {
            return Reject<FileReadInfo>(ErrorCode::Cancelled);
        }
        return info && info->size != processed ? Reject<FileReadInfo>(ErrorCode::Conflict) : info;
    }

    Result<FileReadInfo> ResourceLease::InspectRepositoryFile(std::span<const std::string> path,
                                                              std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose != ResourcePurpose::RepositoryWrite)
        {
            return Reject<FileReadInfo>(ErrorCode::NotFound);
        }
        if (!Active() || stop.stop_requested())
        {
            return Reject<FileReadInfo>(ErrorCode::Cancelled);
        }
        const auto inspect = [](ReadFile&)
        {
            return Result<void>::Success();
        };
        const auto info = grant_->root.StreamGranted(path, inspect, stop);
        return Active() && !stop.stop_requested() ? info
                                                  : Reject<FileReadInfo>(ErrorCode::Cancelled);
    }

    Result<ResourceRepositoryLock> ResourceLease::LockRepository(std::string_view leaf,
                                                                 bool initialize) const
    {
        if (!grant_ || grant_->purpose != ResourcePurpose::RepositoryWrite)
        {
            return Reject<ResourceRepositoryLock>(ErrorCode::NotFound);
        }
        if (!Active() || grant_->owner != std::this_thread::get_id())
        {
            return Reject<ResourceRepositoryLock>(ErrorCode::Conflict);
        }
        auto lock = grant_->root.LockGrantedRepository(leaf, initialize);
        return lock ? Result<ResourceRepositoryLock>::Success(
                          ResourceRepositoryLock(grant_, std::move(lock).TakeValue()))
                    : Result<ResourceRepositoryLock>::Failure(lock.GetError());
    }

    Result<PreparedResourceWrite>
    ResourceLease::BeginRepositoryFile(std::span<const std::string> path,
                                       std::stop_token stop) const
    {
        return BeginStream(path, ResourcePurpose::RepositoryWrite, stop);
    }

    Result<PreparedResourceWrite> ResourceLease::BeginRestoreFile(std::span<const std::string> path,
                                                                  std::stop_token stop) const
    {
        return BeginStream(path, ResourcePurpose::RestoreWrite, stop);
    }

    Result<void> ResourceLease::CheckRestoreTarget(std::span<const std::string> path,
                                                   std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose != ResourcePurpose::RestoreWrite)
        {
            return Reject<void>(ErrorCode::NotFound);
        }
        if (!Active() || stop.stop_requested())
        {
            return Reject<void>(ErrorCode::Cancelled);
        }
        const auto checked = grant_->root.CheckRestoreTarget(path, stop);
        return Active() && !stop.stop_requested() ? checked : Reject<void>(ErrorCode::Cancelled);
    }

    Result<void> ResourceLease::CreateRestoreDirectories(std::span<const std::string> path,
                                                         bool createLeaf,
                                                         std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose != ResourcePurpose::RestoreWrite)
        {
            return Reject<void>(ErrorCode::NotFound);
        }
        if (grant_->owner != std::this_thread::get_id())
        {
            return Reject<void>(ErrorCode::Conflict);
        }
        if (!Active() || stop.stop_requested())
        {
            return Reject<void>(ErrorCode::Cancelled);
        }
        return grant_->root.CreateRestoreDirectories(path, createLeaf, stop);
    }

    Result<PreparedResourceWrite> ResourceLease::BeginStream(std::span<const std::string> path,
                                                             ResourcePurpose purpose,
                                                             std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose != purpose)
        {
            return Reject<PreparedResourceWrite>(ErrorCode::NotFound);
        }
        if (!Active() || stop.stop_requested())
        {
            return Reject<PreparedResourceWrite>(ErrorCode::Cancelled);
        }
        const auto active = [&]() noexcept
        {
            return Active() && !stop.stop_requested();
        };
        auto file = grant_->root.BeginStage(path, Revocation(), std::cref(active), true);
        if (!file)
        {
            return Result<PreparedResourceWrite>::Failure(file.GetError());
        }
        if (!Active() || stop.stop_requested())
        {
            return Reject<PreparedResourceWrite>(ErrorCode::Cancelled);
        }
        return Result<PreparedResourceWrite>::Success(
            PreparedResourceWrite(grant_, std::move(file).TakeValue()));
    }

    Result<std::size_t> ResourceLease::Read(std::span<const std::string> path,
                                            std::span<std::byte> buffer, std::stop_token stop) const
    {
        if (!grant_ || grant_->purpose != ResourcePurpose::Read)
        {
            return Reject<std::size_t>(ErrorCode::NotFound);
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            return Reject<std::size_t>(ErrorCode::Cancelled);
        }
        auto file = grant_->root.OpenGrantedRead(path, Revocation());
        if (!file)
        {
            return Result<std::size_t>::Failure(file.GetError());
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            return Reject<std::size_t>(ErrorCode::Cancelled);
        }
        constexpr std::size_t chunk = 64 * 1024;
        auto result = file->Read(buffer.first((std::min)(buffer.size(), chunk)), stop);
        if (result && (stop.stop_requested() || !grant_->Active()))
        {
            std::ranges::fill(buffer.first(result.Value()), std::byte{});
            return Reject<std::size_t>(ErrorCode::Cancelled);
        }
        return result;
    }

    Result<PreparedResourceWrite> ResourceLease::PrepareNew(std::span<const std::string> path,
                                                            std::span<const std::byte> bytes,
                                                            std::stop_token stop) const
    {
        if (!grant_ || !WritePurpose(grant_->purpose))
        {
            return Reject<PreparedResourceWrite>(ErrorCode::NotFound);
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            return Reject<PreparedResourceWrite>(ErrorCode::Cancelled);
        }
        const auto active = [&]() noexcept
        {
            return !stop.stop_requested() && grant_->Active();
        };
        auto file = grant_->root.StageNew(path, bytes, Revocation(), std::cref(active));
        if (!file)
        {
            return Result<PreparedResourceWrite>::Failure(file.GetError());
        }
        if (stop.stop_requested() || !grant_->Active())
        {
            return Reject<PreparedResourceWrite>(ErrorCode::Cancelled);
        }
        return Result<PreparedResourceWrite>::Success(
            PreparedResourceWrite(grant_, std::move(file).TakeValue()));
    }

    LocalResourceGrants::LocalResourceGrants(ActionAuthority& authority) : authority_(authority)
    {
    }

    LocalResourceGrants::~LocalResourceGrants()
    {
        closing_.request_stop();
        auto closed = std::move(grants_);
        for (const auto& grant : closed)
        {
            grant->revoked.request_stop();
        }
    }

    Result<void> LocalResourceGrants::Grant(const ActionPrincipal& principal, ResourceId id,
                                            ResourcePurpose purpose, std::string_view absoluteRoot)
    {
        if (owner_ != std::this_thread::get_id() || closing_.stop_requested())
        {
            return Reject<void>(ErrorCode::Conflict);
        }
        if (id.value == 0 || (purpose != ResourcePurpose::Read && !WritePurpose(purpose)) ||
            !authority_.OwnsActivePrincipal(principal))
        {
            return Reject<void>(ErrorCode::InvalidArguments);
        }
        return Detail::GuardResult(
            [&]
            {
                if (std::ranges::any_of(grants_,
                                        [&](const auto& grant)
                                        {
                                            return grant->id == id && grant->principal == principal;
                                        }))
                {
                    return Reject<void>(ErrorCode::Conflict);
                }
                auto root = RootedFiles::OpenGrantRoot(absoluteRoot, WritePurpose(purpose));
                if (!root)
                {
                    return Result<void>::Failure(root.GetError());
                }
                for (const auto& grant : grants_)
                {
                    // Retired entries pin their roots until the session ends, since preparation
                    // and cleanup from an older lease can still be in flight on a worker.
                    if (grant->purpose != purpose && root->Overlaps(grant->root))
                    {
                        return Reject<void>(ErrorCode::Conflict);
                    }
                }
                grants_.push_back(std::make_shared<Detail::LocalGrant>(
                    Detail::LocalGrant{owner_, principal, id, purpose, std::move(root).TakeValue(),
                                       closing_.get_token()}));
                return Result<void>::Success();
            });
    }

    Result<ResourceLease> LocalResourceGrants::Acquire(const ActionPrincipal& principal,
                                                       ResourceId id, ResourcePurpose purpose) const
    {
        if (owner_ != std::this_thread::get_id() || closing_.stop_requested())
        {
            return Reject<ResourceLease>(ErrorCode::Conflict);
        }
        for (const auto& grant : grants_)
        {
            if (grant->id == id && grant->purpose == purpose && grant->principal == principal &&
                grant->Active())
            {
                return Result<ResourceLease>::Success(ResourceLease(grant));
            }
        }
        return Reject<ResourceLease>(ErrorCode::NotFound);
    }

    bool LocalResourceGrants::Revoke(const ActionPrincipal& principal, ResourceId id) noexcept
    {
        if (owner_ != std::this_thread::get_id() || closing_.stop_requested())
        {
            return false;
        }
        for (const auto& grant : grants_)
        {
            if (grant->id == id && grant->principal == principal)
            {
                const auto held = grant;
                return held->revoked.request_stop();
            }
        }
        return false;
    }
} // namespace Parity
