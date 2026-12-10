#ifndef PARITY_EXAMPLES_COUNTER_H
#define PARITY_EXAMPLES_COUNTER_H

#include <Parity/Actions/ActionRegistry.h>
#include <Parity/Core/Result.h>

#include <cstdint>
#include <string_view>
#include <vector>

namespace Parity::Examples
{
    using CounterValue = std::int64_t;
    using CounterMutation = CounterValue(CounterValue);
    using CounterNoArgumentAction = CounterValue();

    inline constexpr std::string_view CounterIncrement = "counter.increment";
    inline constexpr std::string_view CounterDecrement = "counter.decrement";
    inline constexpr std::string_view CounterReset = "counter.reset";
    inline constexpr std::string_view CounterQuery = "counter.query";

    class CounterService final
    {
    public:
        // Use on the dispatcher owner thread.
        [[nodiscard]] Result<CounterValue> Increment(CounterValue amount);
        [[nodiscard]] Result<CounterValue> Decrement(CounterValue amount);
        [[nodiscard]] Result<CounterValue> Reset();
        [[nodiscard]] CounterValue Value() const noexcept;
        [[nodiscard]] std::uint64_t Revision() const noexcept;

    private:
        [[nodiscard]] Result<CounterValue> Commit(CounterValue value);
        CounterValue value_ = 0;
        std::uint64_t revision_ = 0;
    };

    // Close or destroy the returned scope before releasing the service.
    [[nodiscard]] Result<ActionScope> BindCounter(ActionRegistry& registry,
                                                  CounterService& service);

    [[nodiscard]] Result<std::vector<ActionDescriptor>> DescribeCounterActions();
} // namespace Parity::Examples

#endif
