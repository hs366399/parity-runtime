#include <Parity/Actions/ActionAudit.h>
#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/Core/Log.h>

#include <algorithm>
#include <limits>

namespace Parity
{
    namespace
    {
        template <std::size_t N>
        void CopyId(std::array<char, N>& destination, std::string_view source) noexcept
        {
            if (source.size() < N && Detail::IsSafeActionIdentity(source))
            {
                std::ranges::copy(source, destination.begin());
            }
        }
    } // namespace

    Result<ActionAuditSnapshot> ActionAudit::Read() const
    {
        using Snapshot = Result<ActionAuditSnapshot>;
        if (!Detail::CheckOwnerThread(owner_))
        {
            return Snapshot::Failure(Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        return Detail::GuardResult(
            [&]
            {
                ActionAuditSnapshot snapshot{{}, overwritten_};
                snapshot.records.reserve(count_);
                for (std::size_t i = 0; i < count_; ++i)
                {
                    snapshot.records.push_back(records_[(first_ + i) % Capacity]);
                }
                return Snapshot::Success(std::move(snapshot));
            });
    }

    void ActionAudit::Append(const InvocationContext& context, std::string_view action,
                             std::string_view principal, std::optional<ErrorCode> error) noexcept
    {
        if (!Detail::CheckOwnerThread(owner_))
        {
            return;
        }
        ActionAuditRecord record{std::chrono::system_clock::now(), context.origin, error};
        CopyId(record.invocationId, context.invocationId);
        CopyId(record.principalId, principal);
        CopyId(record.actionId, action);
        records_[(first_ + count_) % Capacity] = record;
        if (count_ < Capacity)
        {
            ++count_;
            return;
        }
        first_ = (first_ + 1) % Capacity;
        if (overwritten_ < (std::numeric_limits<std::uint64_t>::max)())
        {
            ++overwritten_;
        }
        if (overwritten_ == 1)
        {
            PR_LOG_WARN("Action audit capacity exceeded. Overwrite count is available in the audit "
                        "snapshot.");
        }
    }

    void Detail::ActionAuditTag::Record(const InvocationContext& context,
                                        std::optional<ErrorCode> error) const noexcept
    {
        const auto issuer = authority.lock();
        audit->Append(context, id.Text(), issuer ? issuer->VerifiedId(context.principal) : "",
                      error);
    }
} // namespace Parity
