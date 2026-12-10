#include "CounterActions.h"
#include <limits>

namespace Parity::Examples
{
    namespace
    {
        Result<void> CheckAmount(CounterValue amount)
        {
            if (amount <= 0)
            {
                return Result<void>::Failure(
                    {ErrorCode::InvalidArguments, "Amount must be positive", {}});
            }
            return Result<void>::Success();
        }
    } // namespace

    Result<CounterValue> CounterService::Increment(CounterValue amount)
    {
        const auto valid = CheckAmount(amount);
        if (const auto* error = valid.TryError())
        {
            return Result<CounterValue>::Failure(*error);
        }
        if (value_ > (std::numeric_limits<CounterValue>::max)() - amount)
        {
            return Result<CounterValue>::Failure(
                {ErrorCode::Conflict, "Counter limit exceeded", {}});
        }
        return Commit(value_ + amount);
    }

    Result<CounterValue> CounterService::Decrement(CounterValue amount)
    {
        const auto valid = CheckAmount(amount);
        if (const auto* error = valid.TryError())
        {
            return Result<CounterValue>::Failure(*error);
        }
        if (value_ < (std::numeric_limits<CounterValue>::min)() + amount)
        {
            return Result<CounterValue>::Failure(
                {ErrorCode::Conflict, "Counter limit exceeded", {}});
        }
        return Commit(value_ - amount);
    }

    Result<CounterValue> CounterService::Reset()
    {
        return Commit(0);
    }

    CounterValue CounterService::Value() const noexcept
    {
        return value_;
    }

    std::uint64_t CounterService::Revision() const noexcept
    {
        return revision_;
    }

    Result<CounterValue> CounterService::Commit(CounterValue value)
    {
        if (value != value_)
        {
            if (revision_ == (std::numeric_limits<std::uint64_t>::max)())
            {
                return Result<CounterValue>::Failure(
                    {ErrorCode::Conflict, "Counter revision exhausted", {}, "revision_exhausted"});
            }
            value_ = value;
            ++revision_;
        }
        return Result<CounterValue>::Success(value_);
    }

    Result<ActionScope> BindCounter(ActionRegistry& registry, CounterService& service)
    {
        return RegisterActionBindings(registry, service, CounterActionDetails::bindings);
    }

    Result<std::vector<ActionDescriptor>> DescribeCounterActions()
    {
        return ExtractActionDescriptors(CounterActionDetails::bindings);
    }
} // namespace Parity::Examples
