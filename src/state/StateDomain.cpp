#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/State/StateDomain.h>

#include <exception>

namespace Parity
{
    namespace Detail
    {
        Result<void> StateDomainData::CanEdit() const
        {
            if (!CheckOwnerThread(owner))
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
            }
            if (closed)
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            if (busy)
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::Conflict, ErrorReason::NestedCall));
            }
            return Result<void>::Success();
        }

        Result<void> StateDomainData::Attach(StatePropertyCell& property)
        {
            if (closed)
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            if (live >= limits.properties)
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
            }
            ++live;
            property.active = true;
            property.nextLive = firstLive;
            if (firstLive)
            {
                firstLive->previousLive = &property;
            }
            firstLive = &property;
            return Result<void>::Success();
        }

        void StateDomainData::Unlink(StatePropertyCell& property) noexcept
        {
            if (!property.dirty)
            {
                return;
            }
            if (property.previous)
            {
                property.previous->next = property.next;
            }
            else
            {
                first = property.next;
            }
            if (property.next)
            {
                property.next->previous = property.previous;
            }
            else
            {
                last = property.previous;
            }
            property.previous = nullptr;
            property.next = nullptr;
            property.dirty = false;
        }

        void StateDomainData::Detach(StatePropertyCell& property) noexcept
        {
            if (!CheckOwnerThread(owner))
            {
                std::terminate();
            }
            if (!property.active)
            {
                return;
            }
            property.active = false;
            Unlink(property);
            if (property.previousLive)
            {
                property.previousLive->nextLive = property.nextLive;
            }
            else
            {
                firstLive = property.nextLive;
            }
            if (property.nextLive)
            {
                property.nextLive->previousLive = property.previousLive;
            }
            property.previousLive = nullptr;
            property.nextLive = nullptr;
            --live;
            property.DisconnectObservers();
        }

        void StateDomainData::MarkDirty(StatePropertyCell& property) noexcept
        {
            property.pendingRevision = revision;
            if (property.dirty)
            {
                return;
            }
            property.dirty = true;
            property.previous = last;
            if (last)
            {
                last->next = &property;
            }
            else
            {
                first = &property;
            }
            last = &property;
        }

        Result<std::size_t> StateDomainData::Flush(const Delegate<bool()>& stopRequested)
        {
            const auto ready = CanEdit();
            if (const auto* error = ready.TryError())
            {
                return Result<std::size_t>::Failure(*error);
            }
            const StateEditGuard guard(*this);
            std::size_t delivered = 0;
            while (first && !closed && !(stopRequested && stopRequested()))
            {
                const auto property = first->weak_from_this().lock();
                Unlink(*first);
                ++delivered;
                property->Deliver(property->pendingRevision);
            }
            return Result<std::size_t>::Success(delivered);
        }

        void StateDomainData::Close() noexcept
        {
            if (!CheckOwnerThread(owner))
            {
                std::terminate();
            }
            closed = true;
            while (firstLive)
            {
                const auto property = firstLive->weak_from_this().lock();
                Detach(*property);
            }
        }
    } // namespace Detail

    StateDomain::StateDomain(StateDomainLimits limits)
        : state_(std::make_shared<Detail::StateDomainData>(limits))
    {
    }

    StateDomain::~StateDomain()
    {
        state_->Close();
    }

    Result<std::uint64_t> StateDomain::Revision() const
    {
        if (!Detail::CheckOwnerThread(state_->owner))
        {
            return Result<std::uint64_t>::Failure(
                Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        return Result<std::uint64_t>::Success(state_->revision);
    }

    Result<std::size_t> StateDomain::Flush()
    {
        return FlushUntil({});
    }

    Result<std::size_t> StateDomain::FlushUntil(const Delegate<bool()>& stopRequested)
    {
        const auto state = state_;
        return state->Flush(stopRequested);
    }
} // namespace Parity
