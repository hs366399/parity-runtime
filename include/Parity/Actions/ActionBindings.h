#ifndef PARITY_ACTIONS_ACTION_BINDINGS_H
#define PARITY_ACTIONS_ACTION_BINDINGS_H

#include <Parity/Actions/ActionDefinition.h>

#include <functional>
#include <tuple>
#include <type_traits>
#include <utility>

namespace Parity
{
    template <typename Signature> struct ActionBindingOptions
    {
        typename ActionRef<Signature>::Validator validator;
        ActionAvailability availability;
        ActionRevision revision;
    };

    namespace Detail
    {
        struct NoActionBindingOptions
        {
        };

        template <typename Signature, typename Handler, typename Factory, bool Contextual>
        struct ActionBinding
        {
            ActionDefinition<Signature> definition;
            Handler handler;
            Factory makeOptions;
        };

        template <typename Signature, typename Service, typename Form, bool Contextual>
        inline constexpr bool MatchesReceiverAction = false;

        template <typename Signature, typename Service, typename R, typename First,
                  typename... Args, bool Contextual>
        inline constexpr bool
            MatchesReceiverAction<Signature, Service, Result<R>(First, Args...), Contextual> =
                (std::same_as<First, Service&> ||
                 std::same_as<First, const std::remove_const_t<Service>&>) &&
                MatchesActionCallable<Signature, Result<R>(Args...), Contextual>;

        template <typename Signature, typename Service, typename Handler, bool Contextual>
        concept ReceiverAction =
            requires { typename ActionCallableForm<Handler>::Type; } &&
            MatchesReceiverAction<Signature, Service, typename ActionCallableForm<Handler>::Type,
                                  Contextual>;

        template <typename R, typename... Args, typename Service, typename Handler,
                  typename Factory, bool Contextual>
        Result<void>
        RegisterBinding(ActionScope& scope, Service& service,
                        const ActionBinding<R(Args...), Handler, Factory, Contextual>& entry)
        {
            using Signature = R(Args...);
            constexpr bool member = std::is_member_function_pointer_v<Handler>;
            constexpr bool receiverFirst = ReceiverAction<Signature, Service, Handler, Contextual>;
            constexpr bool exact = ActionCallableFor<Handler, Signature, Contextual>;
            constexpr bool withReceiver = member || receiverFirst;
            constexpr auto invocable = []<typename... Prefix>(std::type_identity<Prefix>...)
            {
                if constexpr (Contextual)
                {
                    return std::invocable<Handler&, Prefix..., const InvocationContext&,
                                          std::stop_token, Args&&...>;
                }
                else
                {
                    return std::invocable<Handler&, Prefix..., Args&&...>;
                }
            };
            constexpr bool invokes =
                withReceiver ? invocable(std::type_identity<Service&>{}) : invocable();
            constexpr bool valid = (member ? exact : exact || receiverFirst) && invokes &&
                                   std::copy_constructible<Handler>;
            static_assert(valid,
                          "Action binding handler must match the declared signature and receiver");
            if constexpr (valid)
            {
                const auto& handler = entry.handler;
                if constexpr (member || std::is_pointer_v<Handler> ||
                              requires { handler.operator bool(); })
                {
                    if (!static_cast<bool>(handler))
                    {
                        return Result<void>::Failure(
                            {ErrorCode::InvalidArguments, "Missing action ID or handler", {}});
                    }
                }

                ActionBindingOptions<Signature> options{};
                if constexpr (!std::same_as<Factory, NoActionBindingOptions>)
                {
                    const auto& makeOptions = entry.makeOptions;
                    static_assert(
                        requires {
                            {
                                std::invoke(makeOptions, service)
                            } -> std::same_as<ActionBindingOptions<Signature>>;
                        }, "Action binding options factory must accept the receiver and return "
                           "typed options");
                    if constexpr (std::is_pointer_v<Factory> || std::is_member_pointer_v<Factory> ||
                                  requires { makeOptions.operator bool(); })
                    {
                        if (!static_cast<bool>(makeOptions))
                        {
                            return Result<void>::Failure({ErrorCode::InvalidArguments,
                                                          "Missing action binding options factory",
                                                          {}});
                        }
                    }
                    options = std::invoke(makeOptions, service);
                }

                auto registered = [&]
                {
                    if constexpr (!withReceiver && Contextual)
                    {
                        return RegisterContextAction(
                            scope, entry.definition, handler, std::move(options.validator),
                            std::move(options.availability), std::move(options.revision));
                    }
                    else if constexpr (!withReceiver)
                    {
                        return RegisterAction(
                            scope, entry.definition, handler, std::move(options.validator),
                            std::move(options.availability), std::move(options.revision));
                    }
                    else if constexpr (member && !Contextual)
                    {
                        return RegisterAction(
                            scope, entry.definition, service, handler, std::move(options.validator),
                            std::move(options.availability), std::move(options.revision));
                    }
                    else
                    {
                        auto callback = [&service, call = handler](const InvocationContext& context,
                                                                   std::stop_token stop,
                                                                   Args&&... args) mutable
                        {
                            if constexpr (Contextual)
                            {
                                return std::invoke(call, service, context, std::move(stop),
                                                   std::move(args)...);
                            }
                            else
                            {
                                return std::invoke(call, service, std::move(args)...);
                            }
                        };
                        return RegisterContextAction<Signature>(
                            scope, entry.definition.Declaration(), std::move(callback),
                            std::move(options.validator), std::move(options.availability),
                            std::move(options.revision));
                    }
                }();
                if (const auto* error = registered.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                return Result<void>::Success();
            }
        }
    } // namespace Detail

    template <typename Signature, typename Handler,
              typename Factory = Detail::NoActionBindingOptions>
    [[nodiscard]] constexpr auto BindAction(ActionDefinition<Signature> definition, Handler handler,
                                            Factory makeOptions = {})
    {
        return Detail::ActionBinding<Signature, Handler, Factory, false>{
            definition, std::move(handler), std::move(makeOptions)};
    }

    template <typename Signature, typename Handler,
              typename Factory = Detail::NoActionBindingOptions>
    [[nodiscard]] constexpr auto BindContextAction(ActionDefinition<Signature> definition,
                                                   Handler handler, Factory makeOptions = {})
    {
        return Detail::ActionBinding<Signature, Handler, Factory, true>{
            definition, std::move(handler), std::move(makeOptions)};
    }

    template <typename... Entries> class ActionBindings final
    {
    public:
        explicit constexpr ActionBindings(Entries... entries) : entries_(std::move(entries)...)
        {
        }

        [[nodiscard]] constexpr const auto& EntriesInOrder() const noexcept
        {
            return entries_;
        }

    private:
        std::tuple<Entries...> entries_;
    };

    template <typename... Entries>
    [[nodiscard]] constexpr auto MakeActionBindings(Entries... entries)
    {
        return ActionBindings<Entries...>{std::move(entries)...};
    }

    // The caller owns the receiver until the returned scope has closed.
    template <typename Service, typename... Entries>
    [[nodiscard]] Result<ActionScope>
    RegisterActionBindings(ActionRegistry& registry, Service& service,
                           const ActionBindings<Entries...>& bindings)
    {
        return Detail::GuardResult(
            [&]() -> Result<ActionScope>
            {
                auto created = registry.CreateScope();
                auto* scope = created.TryValue();
                if (!scope)
                {
                    return created;
                }
                std::optional<Error> failure;
                const auto append = [&](const auto& entry)
                {
                    const auto registered = Detail::RegisterBinding(*scope, service, entry);
                    if (const auto* error = registered.TryError())
                    {
                        failure.emplace(*error);
                        return false;
                    }
                    return true;
                };
                const bool complete = std::apply(
                    [&](const auto&... entry)
                    {
                        return (append(entry) && ...);
                    },
                    bindings.EntriesInOrder());
                if (!complete)
                {
                    return Result<ActionScope>::Failure(*failure);
                }
                return created;
            });
    }

    template <typename... Entries>
    [[nodiscard]] Result<std::vector<ActionDescriptor>>
    ExtractActionDescriptors(const ActionBindings<Entries...>& bindings)
    {
        return std::apply(
            [](const auto&... entry)
            {
                return ExtractActionDescriptors(entry.definition...);
            },
            bindings.EntriesInOrder());
    }
} // namespace Parity

#endif
