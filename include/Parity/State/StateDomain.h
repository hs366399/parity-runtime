#ifndef PARITY_STATE_STATE_DOMAIN_H
#define PARITY_STATE_STATE_DOMAIN_H

#include <Parity/State/Property.h>

namespace Parity
{
    // One authoritative, single-writer revision domain per application service.
    class StateDomain final
    {
    public:
        explicit PARITY_STATE_API StateDomain(StateDomainLimits limits = {});
        PARITY_STATE_API ~StateDomain();
        StateDomain(const StateDomain&) = delete;
        StateDomain& operator=(const StateDomain&) = delete;

        [[nodiscard]] PARITY_STATE_API Result<std::uint64_t> Revision() const;
        [[nodiscard]] PARITY_STATE_API Result<std::size_t> Flush();

        template <std::equality_comparable T>
            requires std::move_constructible<T>
        [[nodiscard]] Result<Property<T>> CreateProperty(T initial)
        {
            return Create(std::move(initial), std::nullopt);
        }

        template <std::equality_comparable T>
            requires std::move_constructible<T>
        [[nodiscard]] Result<Property<T>> CreateTelemetry(T initial,
                                                          StateClock::time_point timestamp)
        {
            return Create(std::move(initial), timestamp);
        }

    private:
        friend class ManagedApplicationModule;

        // Stop before the next dirty property. The predicate only reads owner stop state.
        [[nodiscard]] PARITY_STATE_API Result<std::size_t>
        FlushUntil(const Delegate<bool()>& stopRequested);

        template <typename T>
        [[nodiscard]] Result<Property<T>> Create(T&& initial,
                                                 std::optional<StateClock::time_point> timestamp)
        {
            using Out = Result<Property<T>>;
            const auto state = state_;
            const auto ready = state->CanEdit();
            if (const auto* error = ready.TryError())
            {
                return Out::Failure(*error);
            }
            const Detail::StateEditGuard guard(*state);
            return Detail::GuardResult(
                [&]
                {
                    auto cell = std::make_shared<Detail::PropertyCell<T>>(state, std::move(initial),
                                                                          timestamp);
                    const auto attached = state->Attach(*cell);
                    if (const auto* error = attached.TryError())
                    {
                        return Out::Failure(*error);
                    }
                    return Out::Success(Property<T>(std::move(cell)));
                });
        }

        std::shared_ptr<Detail::StateDomainData> state_;
    };
} // namespace Parity

#endif
