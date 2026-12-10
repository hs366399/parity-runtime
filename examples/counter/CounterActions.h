#ifndef PARITY_EXAMPLES_COUNTER_ACTIONS_H
#define PARITY_EXAMPLES_COUNTER_ACTIONS_H

#include <Parity/Actions/ActionBindings.h>

#include "Counter.h"
#include <array>
#include <limits>

namespace Parity::Examples
{
    namespace CounterActionDetails
    {
        inline constexpr std::array amountParameter{ActionParameter{
            "amount",
            ActionNumericRange{CounterValue{1}, (std::numeric_limits<CounterValue>::max)()}}};
        inline constexpr ActionDefinition<CounterMutation> increment{
            CounterIncrement, "Increase the counter by a positive amount",
            ActionRisk::MutateReversible, amountParameter};
        inline constexpr ActionDefinition<CounterMutation> decrement{
            CounterDecrement, "Decrease the counter by a positive amount",
            ActionRisk::MutateReversible, amountParameter};
        inline constexpr ActionDefinition<CounterNoArgumentAction> reset{
            CounterReset, "Discard the current value and reset the counter to zero",
            ActionRisk::MutateDestructive};
        inline constexpr ActionDefinition<CounterNoArgumentAction> query{
            CounterQuery,
            "Read the current counter value",
            ActionRisk::Read,
            {},
            {ActionSemanticKind::Query}};

        template <typename Signature>
        ActionBindingOptions<Signature> WithRevision(const CounterService& service)
        {
            return {{},
                    {},
                    [&service]
                    {
                        return Result<std::uint64_t>::Success(service.Revision());
                    }};
        }

        inline constexpr auto bindings = MakeActionBindings(
            BindAction(increment, &CounterService::Increment, WithRevision<CounterMutation>),
            BindAction(decrement, &CounterService::Decrement, WithRevision<CounterMutation>),
            BindAction(reset, &CounterService::Reset, WithRevision<CounterNoArgumentAction>),
            BindAction(
                query,
                [](const CounterService& service)
                {
                    return Result<CounterValue>::Success(service.Value());
                },
                WithRevision<CounterNoArgumentAction>));
    } // namespace CounterActionDetails
} // namespace Parity::Examples

#endif
