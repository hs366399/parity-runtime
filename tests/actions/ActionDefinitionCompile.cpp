#include <Parity/Actions/ActionBindings.h>

namespace
{
    using namespace Parity;
    constexpr ActionDefinition<std::int64_t(std::int64_t)> definition{
        "probe.number",
        "Check the exact handler signature",
        ActionRisk::Read,
        {ActionParameter{"number"}}};

    struct Receiver
    {
        Result<std::int64_t> WithContext(const InvocationContext&, std::stop_token,
                                         const std::int64_t& number) const
        {
            return Result<std::int64_t>::Success(number);
        }
    };

#if defined(PARITY_ACTION_PROBE_UNSUPPORTED)
    struct Unsupported
    {
    };
    constexpr ActionDefinition<void(Unsupported)> unsupported{"probe.unsupported",
                                                              "Check for an unsupported codec",
                                                              ActionRisk::Read,
                                                              {ActionParameter{"value"}}};
#elif defined(PARITY_ACTION_PROBE_WRONG_NUMBER)
    [[maybe_unused]] auto Bind(ActionScope& scope)
    {
        return RegisterAction(scope, definition,
                              [](std::int32_t input)
                              {
                                  return Result<std::int64_t>::Success(input);
                              });
    }
#elif defined(PARITY_ACTION_PROBE_MUTABLE_REFERENCE)
    [[maybe_unused]] auto Bind(ActionScope& scope)
    {
        return RegisterAction(scope, definition,
                              [](std::int64_t& input)
                              {
                                  return Result<std::int64_t>::Success(input);
                              });
    }
#elif defined(PARITY_ACTION_PROBE_WRONG_CONTEXT)
    [[maybe_unused]] auto Bind(ActionScope& scope)
    {
        return RegisterContextAction(scope, definition,
                                     [](InvocationContext context, std::stop_token, std::int64_t)
                                     {
                                         return Result<std::int64_t>::Success(!context.deadline);
                                     });
    }
#elif defined(PARITY_ACTION_PROBE_WRONG_RECEIVER_ARGUMENT)
    [[maybe_unused]] auto Bind(ActionRegistry& registry, Receiver& service)
    {
        return RegisterActionBindings(
            registry, service,
            MakeActionBindings(BindAction(definition,
                                          [](Receiver&, std::int32_t number)
                                          {
                                              return Result<std::int64_t>::Success(number);
                                          })));
    }
#elif defined(PARITY_ACTION_PROBE_WRONG_RECEIVER_CONTEXT)
    [[maybe_unused]] auto Bind(ActionRegistry& registry, Receiver& service)
    {
        return RegisterActionBindings(
            registry, service,
            MakeActionBindings(BindContextAction(
                definition,
                [](Receiver&, InvocationContext, std::stop_token, std::int64_t number)
                {
                    return Result<std::int64_t>::Success(number);
                })));
    }
#else
    [[maybe_unused]] auto Bind(ActionScope& scope)
    {
        return RegisterAction(scope, definition,
                              [](const std::int64_t& input)
                              {
                                  return Result<std::int64_t>::Success(input);
                              });
    }

    [[maybe_unused]] auto BindInventory(ActionRegistry& registry, Receiver& service)
    {
        return RegisterActionBindings(
            registry, service,
            MakeActionBindings(BindContextAction(definition, &Receiver::WithContext)));
    }

    [[maybe_unused]] auto BindReceiverFirst(ActionRegistry& registry, Receiver& service)
    {
        return RegisterActionBindings(
            registry, service,
            MakeActionBindings(
                BindContextAction(definition,
                                  [](const Receiver& receiver, const InvocationContext& context,
                                     std::stop_token stop, const std::int64_t& number)
                                  {
                                      return receiver.WithContext(context, std::move(stop), number);
                                  })));
    }
#endif
} // namespace
