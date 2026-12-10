#include <Parity/Actions/InvocationLedger.h>

#include <algorithm>
#include <array>
#include <mutex>
#include <new>
#include <utility>

namespace Parity
{
    namespace
    {
        using TimePoint = InvocationLedger::Clock::time_point;

        Result<InvocationAdmission> Reject(ErrorCode code, ErrorReason reason)
        {
            return Result<InvocationAdmission>::Failure(Error::Builtin(code, reason));
        }

        bool Fits(const InvocationOutcome& outcome) noexcept
        {
            if (const auto* value = outcome.TryValue())
            {
                return value->size() <= InvocationLedger::OutcomeBytes;
            }
            const auto& error = *outcome.TryError();
            const auto fields = std::array{
                error.Message(),
                error.Details().value_or(std::string_view{}),
                error.Reason().value_or(std::string_view{}),
            };
            std::size_t remaining = InvocationLedger::OutcomeBytes;
            for (const auto field : fields)
            {
                if (field.size() > remaining)
                {
                    return false;
                }
                remaining -= field.size();
            }
            return true;
        }
    } // namespace

    namespace Detail
    {
        struct InvocationLedgerState
        {
            template <std::size_t Capacity> struct BoundedBytes
            {
                std::array<char, Capacity> data;
                std::size_t size = 0;

                void Assign(std::string_view value) noexcept
                {
                    std::copy(value.begin(), value.end(), data.begin());
                    size = value.size();
                }

                std::string_view View() const noexcept
                {
                    return {data.data(), size};
                }
            };

            struct Entry
            {
                BoundedBytes<InvocationLedger::IdentifierBytes> principal;
                BoundedBytes<InvocationLedger::IdentifierBytes> invocation;
                BoundedBytes<ActionId::MaxLength> action;
                BoundedBytes<InvocationLedger::ArgumentBytes> arguments;
                InvocationReplay outcome;
                TimePoint completed{};

                bool Reusable(TimePoint now) const noexcept
                {
                    constexpr auto retention =
                        std::chrono::duration_cast<InvocationLedger::Clock::duration>(
                            InvocationLedger::Retention);
                    return principal.size == 0 ||
                           (outcome && completed <= TimePoint::max() - retention &&
                            now >= completed + retention);
                }
            };

            explicit InvocationLedgerState(InvocationLedger::ClockSource source)
                : clock(source ? source : &InvocationLedger::Clock::now),
                  unavailable(std::make_shared<const InvocationOutcome>(InvocationOutcome::Failure(
                      Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutcomeUnavailable))))
            {
            }

            TimePoint Observe(TimePoint now) noexcept
            {
                // Clock calls precede locking. Concurrent callers can sample in a different
                // order from the one in which they acquire the mutex.
                latest = std::max(latest, now);
                return latest;
            }

            const InvocationLedger::ClockSource clock;
            const InvocationReplay unavailable;
            std::mutex mutex;
            std::array<Entry, InvocationLedger::Capacity> entries;
            TimePoint latest = TimePoint::min();
            bool closed = false;
        };
    } // namespace Detail

    InvocationClaim::InvocationClaim(std::shared_ptr<Detail::InvocationLedgerState> state,
                                     std::size_t slot) noexcept
        : state_(std::move(state)), slot_(slot)
    {
    }

    InvocationClaim::~InvocationClaim()
    {
        if (state_)
        {
            Publish(state_->unavailable);
        }
    }

    InvocationReplay InvocationClaim::Complete(const InvocationOutcome& outcome) noexcept
    {
        if (!state_)
        {
            return {};
        }
        auto retained = state_->unavailable;
        if (Fits(outcome))
        {
            try
            {
                // Error construction snapshots the text, independent of caller-reserved capacity.
                retained = std::make_shared<const InvocationOutcome>(outcome);
            }
            catch (const std::bad_alloc&)
            {
                // The prebuilt fallback still seals the invocation.
            }
        }
        Publish(retained);
        return retained;
    }

    void InvocationClaim::Publish(InvocationReplay outcome) noexcept
    {
        const auto state = std::move(state_);
        {
            const std::lock_guard lock(state->mutex);
            auto& entry = state->entries[slot_];
            // Allow replay immediately and pin the slot until its expiry is finalized.
            entry.completed = TimePoint::max();
            entry.outcome = std::move(outcome);
        }
        const auto sampled = state->clock();
        const std::lock_guard lock(state->mutex);
        state->entries[slot_].completed = state->Observe(sampled);
    }

    InvocationLedger::InvocationLedger(ClockSource now)
        : state_(std::make_shared<Detail::InvocationLedgerState>(now))
    {
    }

    InvocationLedger::~InvocationLedger()
    {
        Close();
    }

    Result<InvocationAdmission> InvocationLedger::Admit(std::string_view principal,
                                                        std::string_view invocationId,
                                                        const ActionId& action,
                                                        std::string_view canonicalArguments)
    {
        using Admission = Result<InvocationAdmission>;
        if (principal.empty() || principal.size() > IdentifierBytes || invocationId.empty() ||
            invocationId.size() > IdentifierBytes || action.Text().empty())
        {
            return Reject(ErrorCode::InvalidArguments, ErrorReason::InvalidInvocationKey);
        }
        if (canonicalArguments.size() > ArgumentBytes)
        {
            return Reject(ErrorCode::InvalidArguments, ErrorReason::PayloadTooLarge);
        }

        const auto sampled = state_->clock();
        std::unique_lock lock(state_->mutex);
        if (state_->closed)
        {
            lock.unlock();
            return Reject(ErrorCode::Unavailable, ErrorReason::LedgerClosed);
        }
        const auto now = state_->Observe(sampled);
        std::size_t available = Capacity;
        for (std::size_t i = 0; i < Capacity; ++i)
        {
            const auto& entry = state_->entries[i];
            if (entry.Reusable(now))
            {
                if (available == Capacity)
                {
                    available = i;
                }
                continue;
            }
            if (entry.principal.View() != principal || entry.invocation.View() != invocationId)
            {
                continue;
            }
            if (entry.action.View() != action.Text() ||
                entry.arguments.View() != canonicalArguments)
            {
                lock.unlock();
                return Reject(ErrorCode::Conflict, ErrorReason::InvocationMismatch);
            }
            if (!entry.outcome)
            {
                lock.unlock();
                return Reject(ErrorCode::Unavailable, ErrorReason::InvocationInProgress);
            }
            return Admission::Success(std::in_place_type<InvocationReplay>, entry.outcome);
        }
        if (available == Capacity)
        {
            lock.unlock();
            return Reject(ErrorCode::Unavailable, ErrorReason::DedupCapacity);
        }

        auto& entry = state_->entries[available];
        // Release a previously retained outcome after unlocking.
        const auto retired = std::move(entry.outcome);
        entry.principal.Assign(principal);
        entry.invocation.Assign(invocationId);
        entry.action.Assign(action.Text());
        entry.arguments.Assign(canonicalArguments);
        lock.unlock();
        return Admission::Success(std::in_place_type<InvocationClaim>,
                                  InvocationClaim(state_, available));
    }

    void InvocationLedger::Close() noexcept
    {
        const std::lock_guard lock(state_->mutex);
        state_->closed = true;
    }
} // namespace Parity
