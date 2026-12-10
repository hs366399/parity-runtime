#ifndef PARITY_ACTIONS_ACTION_DECLARATION_H
#define PARITY_ACTIONS_ACTION_DECLARATION_H

#include <Parity/Actions/ActionRegistry.h>

#include <functional>
#include <span>
#include <string_view>

namespace Parity
{
    struct ActionParameter
    {
        std::string_view name;
        std::optional<ActionNumericRange> range = std::nullopt;
    };

    struct ActionSemanticDeclaration
    {
        ActionSemanticKind kind = ActionSemanticKind::None;
        std::span<const std::string_view> fileExtensions{};
    };

    // Text and parameter views are consumed synchronously. The installed descriptor owns copies.
    struct ActionDeclaration
    {
        std::string_view id;
        std::string_view description;
        ActionRisk risk = ActionRisk::Unspecified;
        std::span<const ActionParameter> parameters{};
        std::uint32_t schemaRevision = 1;
        ActionSemanticDeclaration semantics{};
    };

    namespace Detail
    {
        template <typename F> struct ActionCallableForm
        {
        };

        template <typename R, typename... Args> struct ActionCallableForm<R (*)(Args...)>
        {
            using Type = R(Args...);
        };

        template <typename R, typename... Args>
        struct ActionCallableForm<R (*)(Args...) noexcept> : ActionCallableForm<R (*)(Args...)>
        {
        };

        template <typename T, typename R, typename... Args>
        struct ActionCallableForm<R (T::*)(Args...)> : ActionCallableForm<R (*)(Args...)>
        {
        };

        template <typename T, typename R, typename... Args>
        struct ActionCallableForm<R (T::*)(Args...) const> : ActionCallableForm<R (*)(Args...)>
        {
        };

        template <typename T, typename R, typename... Args>
        struct ActionCallableForm<R (T::*)(Args...) noexcept> : ActionCallableForm<R (*)(Args...)>
        {
        };

        template <typename T, typename R, typename... Args>
        struct ActionCallableForm<R (T::*)(Args...) const noexcept>
            : ActionCallableForm<R (*)(Args...)>
        {
        };

        template <typename F>
            requires requires { &F::operator(); }
        struct ActionCallableForm<F> : ActionCallableForm<decltype(&F::operator())>
        {
        };

        template <typename F> struct DeclaredActionSignature
        {
        };

        template <typename F>
            requires requires { typename ActionCallableForm<F>::Type; }
        struct DeclaredActionSignature<F>
            : DeclaredActionSignature<typename ActionCallableForm<F>::Type>
        {
        };

        template <typename R, typename... Args>
            requires(std::is_void_v<R> || ActionCodecType<R>) &&
                    (ActionCodecType<std::remove_cvref_t<Args>> && ...)
        struct DeclaredActionSignature<Result<R>(Args...)>
        {
            using Signature = R(std::remove_cvref_t<Args>...);
        };

        template <typename T>
        Result<void> SetDeclaredType(ActionValueKind& kind,
                                     std::optional<ActionTypeSchema>& details)
        {
            if constexpr (std::is_void_v<T>)
            {
                kind = ActionValueKind::Void;
            }
            else
            {
                kind = CodecKind<T>();
                if constexpr (ScalarKind<T> == ActionValueKind::Invalid)
                {
                    auto type = DescribeActionType<T>();
                    if (const auto* error = type.TryError())
                    {
                        return Result<void>::Failure(*error);
                    }
                    details.emplace(std::move(type).TakeValue());
                }
            }
            return Result<void>::Success();
        }

        constexpr std::string_view DefaultSemanticParameter(ActionSemanticKind kind) noexcept
        {
            switch (kind)
            {
            case ActionSemanticKind::FileOpen:
                return "path";
            case ActionSemanticKind::SetNumber:
            case ActionSemanticKind::SetBool:
            case ActionSemanticKind::SetEnum:
                return "value";
            case ActionSemanticKind::Select:
                return "id";
            default:
                return {};
            }
        }

        template <typename R, typename... Args>
        Result<ActionDescriptor> MaterializeAction(std::type_identity<R(Args...)>,
                                                   const ActionDeclaration& declaration)
        {
            using Out = Result<ActionDescriptor>;
            return GuardResult(
                [&]() -> Out
                {
                    if (declaration.parameters.size() != sizeof...(Args))
                    {
                        return Out::Failure({ErrorCode::InvalidArguments,
                                             "Parameter metadata count does not match signature",
                                             {},
                                             "parameter_count_mismatch"});
                    }
                    const auto filters = declaration.semantics.fileExtensions;
                    if (filters.size() > ActionSemantics::MaxFileExtensions)
                    {
                        return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                    }
                    auto id = ActionId::Parse(declaration.id);
                    if (const auto* error = id.TryError())
                    {
                        return Out::Failure(*error);
                    }
                    ActionDescriptor descriptor{std::move(id).TakeValue(),
                                                declaration.schemaRevision,
                                                std::string(declaration.description),
                                                {},
                                                ActionValueKind::Invalid,
                                                declaration.risk};
                    descriptor.semantics.kind = declaration.semantics.kind;
                    descriptor.semantics.fileExtensions.reserve(filters.size());
                    for (const auto filter : filters)
                    {
                        if (filter.size() > ActionSemantics::MaxFileExtensionBytes)
                        {
                            return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                        }
                        descriptor.semantics.fileExtensions.emplace_back(filter);
                    }
                    const auto result =
                        SetDeclaredType<R>(descriptor.result, descriptor.resultDetails);
                    if (const auto* error = result.TryError())
                    {
                        return Out::Failure(*error);
                    }
                    descriptor.arguments.reserve(sizeof...(Args));
                    if constexpr (sizeof...(Args) != 0)
                    {
                        std::optional<Error> failure;
                        const auto add = [&]<typename T>()
                        {
                            const auto& parameter =
                                declaration.parameters[descriptor.arguments.size()];
                            const auto name =
                                parameter.name.empty() && sizeof...(Args) == 1
                                    ? DefaultSemanticParameter(declaration.semantics.kind)
                                    : parameter.name;
                            auto& argument = descriptor.arguments.emplace_back(std::string(name));
                            argument.range = parameter.range;
                            const auto supported =
                                SetDeclaredType<T>(argument.kind, argument.typeDetails);
                            if (const auto* error = supported.TryError())
                            {
                                failure.emplace(*error);
                                return false;
                            }
                            return true;
                        };
                        if (!(add.template operator()<Args>() && ...))
                        {
                            return Out::Failure(*failure);
                        }
                    }
                    return Out::Success(std::move(descriptor));
                });
        }

        template <typename R, typename... Args, typename Binder>
        Result<ActionRef<R(Args...)>>
        RegisterDeclaration(std::type_identity<R(Args...)> signature, ActionScope& scope,
                            const ActionDeclaration& declaration, Binder&& bind,
                            typename ActionRef<R(Args...)>::Validator validator,
                            ActionAvailability availability, ActionRevision revision)
        {
            using Registration = Result<ActionRef<R(Args...)>>;
            auto descriptor = MaterializeAction(signature, declaration);
            if (const auto* error = descriptor.TryError())
            {
                return Registration::Failure(*error);
            }
            return GuardResult(
                [&]
                {
                    return scope.RegisterDescribed<R(Args...)>(
                        std::move(descriptor).TakeValue(),
                        std::forward<Binder>(bind)(std::type_identity<R(Args...)>{}),
                        std::move(validator), std::move(availability), std::move(revision));
                });
        }
    } // namespace Detail

    template <typename Signature, typename F>
    [[nodiscard]] Result<ActionRef<Signature>>
    RegisterContextAction(ActionScope& scope, const ActionDeclaration& declaration, F&& callback,
                          typename ActionRef<Signature>::Validator validator = {},
                          ActionAvailability availability = {}, ActionRevision revision = {})
    {
        return Detail::RegisterDeclaration(
            std::type_identity<Signature>{}, scope, declaration,
            [&](auto)
            {
                return typename ActionRef<Signature>::Handler(std::forward<F>(callback));
            },
            std::move(validator), std::move(availability), std::move(revision));
    }

    template <typename F, typename Signature =
                              typename Detail::DeclaredActionSignature<std::decay_t<F>>::Signature>
    [[nodiscard]] Result<ActionRef<Signature>>
    RegisterAction(ActionScope& scope, const ActionDeclaration& declaration, F&& callback,
                   typename ActionRef<Signature>::Validator validator = {},
                   ActionAvailability availability = {}, ActionRevision revision = {})
    {
        return Detail::RegisterDeclaration(
            std::type_identity<Signature>{}, scope, declaration,
            [&]<typename R, typename... Args>(std::type_identity<R(Args...)>)
            {
                using Handler = typename ActionRef<Signature>::Handler;
                if constexpr (std::is_pointer_v<std::remove_cvref_t<F>> ||
                              requires { callback.operator bool(); })
                {
                    if (!static_cast<bool>(callback))
                    {
                        return Handler{};
                    }
                }
                return Handler(
                    [call = std::forward<F>(callback)](const InvocationContext&, std::stop_token,
                                                       Args&&... args) mutable
                    {
                        return std::invoke(call, std::move(args)...);
                    });
            },
            std::move(validator), std::move(availability), std::move(revision));
    }

    template <typename T, typename Method,
              typename Signature = typename Detail::DeclaredActionSignature<Method>::Signature>
        requires std::is_member_function_pointer_v<Method>
    [[nodiscard]] Result<ActionRef<Signature>>
    RegisterAction(ActionScope& scope, const ActionDeclaration& declaration, T& service,
                   Method method, typename ActionRef<Signature>::Validator validator = {},
                   ActionAvailability availability = {}, ActionRevision revision = {})
    {
        return Detail::RegisterDeclaration(
            std::type_identity<Signature>{}, scope, declaration,
            [&]<typename R, typename... Args>(std::type_identity<R(Args...)>)
            {
                using Handler = typename ActionRef<Signature>::Handler;
                if (!method)
                {
                    return Handler{};
                }
                return Handler(
                    [target = std::addressof(service), method](const InvocationContext&,
                                                               std::stop_token, Args&&... args)
                    {
                        return std::invoke(method, *target, std::move(args)...);
                    });
            },
            std::move(validator), std::move(availability), std::move(revision));
    }
} // namespace Parity

#endif
