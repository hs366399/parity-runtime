#ifndef PARITY_STATE_PROPERTY_H
#define PARITY_STATE_PROPERTY_H

#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/Core/Event.h>
#include <Parity/State/Detail/StateDomainData.h>
#include <Parity/State/StateEntity.h>

#include <chrono>
#include <concepts>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace Parity
{
    using StateClock = std::chrono::steady_clock;

    namespace Detail
    {
        template <typename T> struct PropertyCell;
    }

    template <typename T> class PropertySnapshot final
    {
    public:
        [[nodiscard]] const T& Value() const& noexcept
        {
            return *value_;
        }
        const T& Value() const&& = delete;

        [[nodiscard]] std::uint64_t Revision() const noexcept
        {
            return revision_;
        }

        [[nodiscard]] std::optional<StateClock::time_point> Timestamp() const noexcept
        {
            return timestamp_;
        }

    private:
        friend struct Detail::PropertyCell<T>;
        PropertySnapshot(std::shared_ptr<const T> value, std::uint64_t revision,
                         std::optional<StateClock::time_point> timestamp) noexcept
            : value_(std::move(value)), revision_(revision), timestamp_(timestamp)
        {
        }

        std::shared_ptr<const T> value_;
        std::uint64_t revision_;
        std::optional<StateClock::time_point> timestamp_;
    };

    template <typename T> using CollectionSnapshot = PropertySnapshot<std::vector<StateEntity<T>>>;

    namespace Detail
    {
        template <typename T> struct PropertyCell final : StatePropertyCell
        {
            PropertyCell(const std::shared_ptr<StateDomainData>& state, T&& initial,
                         std::optional<StateClock::time_point> time)
                : StatePropertyCell(state), value(std::make_shared<const T>(std::move(initial))),
                  timestamp(time)
            {
            }

            [[nodiscard]] PropertySnapshot<T> Capture(std::uint64_t revision) const noexcept
            {
                return PropertySnapshot<T>(value, revision, timestamp);
            }

            void Deliver(std::uint64_t revision) override
            {
                if (changed)
                {
                    const auto snapshot = Capture(revision);
                    (void)changed->Broadcast(snapshot);
                }
            }

            void DisconnectObservers() noexcept override
            {
                changed.reset();
            }

            std::shared_ptr<const T> value;
            std::optional<StateClock::time_point> timestamp;
            std::unique_ptr<Event<const PropertySnapshot<T>&>> changed;
        };

        template <typename T>
        [[nodiscard]] Result<std::shared_ptr<StateDomainData>>
        FindPropertyDomain(const std::shared_ptr<PropertyCell<T>>& cell)
        {
            using Domain = Result<std::shared_ptr<StateDomainData>>;
            auto state = cell ? cell->domain.lock() : nullptr;
            if (!state)
            {
                return Domain::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            if (!CheckOwnerThread(state->owner))
            {
                return Domain::Failure(
                    Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
            }
            if (state->closed || !cell->active)
            {
                return Domain::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            return Domain::Success(std::move(state));
        }
    } // namespace Detail

    // A binding is an owner-thread view. Pass a captured, immutable snapshot to workers.
    template <typename T> class PropertyBinding final
    {
    public:
        using Observer = Delegate<void(const PropertySnapshot<T>&)>;
        PropertyBinding() noexcept = default;

        [[nodiscard]] Result<PropertySnapshot<T>> Snapshot() const
        {
            const auto cell = cell_.lock();
            const auto domain = Detail::FindPropertyDomain(cell);
            if (const auto* error = domain.TryError())
            {
                return Result<PropertySnapshot<T>>::Failure(*error);
            }
            return Result<PropertySnapshot<T>>::Success(cell->Capture(domain.Value()->revision));
        }

        [[nodiscard]] Result<Connection> Subscribe(Observer observer) const
        {
            const auto cell = cell_.lock();
            const auto domain = Detail::FindPropertyDomain(cell);
            if (const auto* error = domain.TryError())
            {
                return Result<Connection>::Failure(*error);
            }
            if (!observer)
            {
                return Result<Connection>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
            }
            return Detail::GuardResult(
                [&]
                {
                    if (!cell->changed)
                    {
                        cell->changed = std::make_unique<Event<const PropertySnapshot<T>&>>();
                    }
                    return cell->changed->ConnectBounded(
                        [weak = cell_,
                         observer = std::move(observer)](const PropertySnapshot<T>& update)
                        {
                            const auto cell = weak.lock();
                            const auto owner = cell ? cell->domain.lock() : nullptr;
                            if (!owner || owner->closed || !cell->active)
                            {
                                return;
                            }
                            try
                            {
                                observer(update);
                            }
                            catch (...)
                            {
                                // Isolate observers so a later subscriber still receives the
                                // update.
                            }
                        },
                        domain.Value()->limits.subscribersPerProperty);
                });
        }

    private:
        template <typename> friend class Property;
        explicit PropertyBinding(const std::shared_ptr<Detail::PropertyCell<T>>& cell) noexcept
            : cell_(cell)
        {
        }
        std::weak_ptr<Detail::PropertyCell<T>> cell_;
    };

    template <typename T> class Property final
    {
    public:
        Property(Property&&) noexcept = default;
        Property(const Property&) = delete;
        Property& operator=(const Property&) = delete;
        Property& operator=(Property&&) = delete;

        ~Property()
        {
            if (const auto state = cell_ ? cell_->domain.lock() : nullptr)
            {
                state->Detach(*cell_);
            }
        }

        [[nodiscard]] PropertyBinding<T> ReadOnly() const noexcept
        {
            return PropertyBinding<T>(cell_);
        }

        [[nodiscard]] Result<bool> Set(T value)
        {
            return Change(std::move(value), std::nullopt);
        }

        [[nodiscard]] Result<bool> Publish(T value, StateClock::time_point timestamp)
        {
            return Change(std::move(value), timestamp);
        }

    private:
        friend class StateDomain;
        explicit Property(std::shared_ptr<Detail::PropertyCell<T>> cell) noexcept
            : cell_(std::move(cell))
        {
        }

        [[nodiscard]] Result<bool> Change(T&& value,
                                          std::optional<StateClock::time_point> timestamp)
        {
            using Out = Result<bool>;
            const auto cell = cell_;
            const auto domain = Detail::FindPropertyDomain(cell);
            if (const auto* error = domain.TryError())
            {
                return Out::Failure(*error);
            }
            const auto& state = domain.Value();
            const auto ready = state->CanEdit();
            if (const auto* error = ready.TryError())
            {
                return Out::Failure(*error);
            }
            if (timestamp.has_value() != cell->timestamp.has_value() || timestamp < cell->timestamp)
            {
                return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
            }
            const Detail::StateEditGuard guard(*state);
            return Detail::GuardResult(
                [&]
                {
                    const bool same = *cell->value == value;
                    if (state->closed || !cell->active)
                    {
                        return Out::Failure(Error::Builtin(ErrorCode::NotFound));
                    }
                    if (same && timestamp == cell->timestamp)
                    {
                        return Out::Success(false);
                    }
                    if (!timestamp &&
                        state->revision == (std::numeric_limits<std::uint64_t>::max)())
                    {
                        return Out::Failure(Error::Builtin(ErrorCode::Unavailable));
                    }
                    auto replacement =
                        same ? cell->value : std::make_shared<const T>(std::move(value));
                    if (state->closed || !cell->active)
                    {
                        return Out::Failure(Error::Builtin(ErrorCode::NotFound));
                    }
                    cell->value.swap(replacement);
                    cell->timestamp = timestamp;
                    if (!timestamp)
                    {
                        ++state->revision;
                    }
                    state->MarkDirty(*cell);
                    return Out::Success(true);
                });
        }

        std::shared_ptr<Detail::PropertyCell<T>> cell_;
    };
} // namespace Parity

#endif
