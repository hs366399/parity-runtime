#ifndef PARITY_ACTIONS_ACTION_DEFINITION_H
#define PARITY_ACTIONS_ACTION_DEFINITION_H

#include <Parity/Actions/ActionDeclaration.h>

#include <algorithm>
#include <array>
#include <type_traits>
#include <utility>
#include <vector>

namespace Parity
{
    namespace Detail
    {
        template <typename T>
        concept DeclaredActionParameter = std::same_as<T, std::remove_cvref_t<T>> ||
                                          std::same_as<T, const std::remove_cvref_t<T>&>;

        template <typename Signature, typename Form, bool Contextual>
        inline constexpr bool MatchesActionCallable = false;

        template <typename Signature, typename R, typename... Args>
        inline constexpr bool MatchesActionCallable<Signature, Result<R>(Args...), false> =
            std::same_as<Signature, R(std::remove_cvref_t<Args>...)> &&
            (DeclaredActionParameter<Args> && ...);

        template <typename Signature, typename R, typename... Args>
        inline constexpr bool MatchesActionCallable<
            Signature, Result<R>(const InvocationContext&, std::stop_token, Args...), true> =
            MatchesActionCallable<Signature, Result<R>(Args...), false>;

        template <typename F, typename Signature, bool Contextual = false>
        concept ActionCallableFor =
            requires { typename ActionCallableForm<std::decay_t<F>>::Type; } &&
            MatchesActionCallable<Signature, typename ActionCallableForm<std::decay_t<F>>::Type,
                                  Contextual>;
    } // namespace Detail

    template <typename Signature> class ActionDefinition;

    // Keep the text and optional filter views in static storage. Parameter slots are owned.
    template <typename R, typename... Args> class ActionDefinition<R(Args...)> final
    {
        static_assert(std::is_void_v<R> || ActionCodecType<R>, "Unsupported action result codec");
        static_assert((ActionCodecType<Args> && ...), "Unsupported action argument codec");

    public:
        consteval ActionDefinition(std::string_view id, std::string_view description,
                                   ActionRisk risk,
                                   std::array<ActionParameter, sizeof...(Args)> parameters = {},
                                   ActionSemanticDeclaration semantics = {},
                                   std::uint32_t schemaRevision = 1)
            : id_(id), description_(description), risk_(risk), parameters_(parameters),
              semantics_(semantics), schemaRevision_(schemaRevision)
        {
            if (!ActionId::IsQualified(id) || description.empty() || schemaRevision == 0)
            {
                throw "Action definitions require a qualified ID, description and positive "
                      "revision";
            }
        }

        [[nodiscard]] constexpr ActionDeclaration Declaration() const& noexcept
        {
            return {id_, description_, risk_, parameters_, schemaRevision_, semantics_};
        }
        ActionDeclaration Declaration() const&& = delete;

        [[nodiscard]] Result<ActionDescriptor> Describe() const
        {
            auto descriptor =
                Detail::MaterializeAction(std::type_identity<R(Args...)>{}, Declaration());
            if (descriptor && !Detail::ActionRecord::HasValidDescriptor(*descriptor))
            {
                return Result<ActionDescriptor>::Failure(
                    Error::Builtin(ErrorCode::InvalidArguments));
            }
            return descriptor;
        }

    private:
        std::string_view id_;
        std::string_view description_;
        ActionRisk risk_;
        std::array<ActionParameter, sizeof...(Args)> parameters_;
        ActionSemanticDeclaration semantics_;
        std::uint32_t schemaRevision_;
    };

    template <typename Signature, typename F>
    [[nodiscard]] Result<ActionRef<Signature>>
    RegisterAction(ActionScope& scope, const ActionDefinition<Signature>& definition, F&& callback,
                   typename ActionRef<Signature>::Validator validator = {},
                   ActionAvailability availability = {}, ActionRevision revision = {})
    {
        constexpr bool matches = Detail::ActionCallableFor<F, Signature> &&
                                 std::copy_constructible<std::decay_t<F>> &&
                                 !std::is_member_function_pointer_v<std::decay_t<F>>;
        static_assert(matches, "Action handler must match the declared signature");
        if constexpr (matches)
        {
            return RegisterAction(scope, definition.Declaration(), std::forward<F>(callback),
                                  std::move(validator), std::move(availability),
                                  std::move(revision));
        }
    }

    template <typename R, typename... Args, typename T, typename Method>
        requires std::is_member_function_pointer_v<Method>
    [[nodiscard]] Result<ActionRef<R(Args...)>>
    RegisterAction(ActionScope& scope, const ActionDefinition<R(Args...)>& definition, T& service,
                   Method method, typename ActionRef<R(Args...)>::Validator validator = {},
                   ActionAvailability availability = {}, ActionRevision revision = {})
    {
        constexpr bool matches =
            Detail::ActionCallableFor<Method, R(Args...)> && std::invocable<Method, T&, Args&&...>;
        static_assert(matches, "Action member must match the declared signature and receiver");
        if constexpr (matches)
        {
            return RegisterAction(scope, definition.Declaration(), service, method,
                                  std::move(validator), std::move(availability),
                                  std::move(revision));
        }
    }

    template <typename Signature, typename F>
    [[nodiscard]] Result<ActionRef<Signature>>
    RegisterContextAction(ActionScope& scope, const ActionDefinition<Signature>& definition,
                          F&& callback, typename ActionRef<Signature>::Validator validator = {},
                          ActionAvailability availability = {}, ActionRevision revision = {})
    {
        constexpr bool matches = Detail::ActionCallableFor<F, Signature, true> &&
                                 std::copy_constructible<std::decay_t<F>> &&
                                 !std::is_member_function_pointer_v<std::decay_t<F>>;
        static_assert(matches, "Context action handler must match the declared signature");
        if constexpr (matches)
        {
            return RegisterContextAction<Signature>(scope, definition.Declaration(),
                                                    std::forward<F>(callback), std::move(validator),
                                                    std::move(availability), std::move(revision));
        }
    }

    // The supplied definitions are the application's inventory. No handlers or services are used.
    template <typename... Signatures>
    [[nodiscard]] Result<std::vector<ActionDescriptor>>
    ExtractActionDescriptors(const ActionDefinition<Signatures>&... definitions)
    {
        using Out = Result<std::vector<ActionDescriptor>>;
        return Detail::GuardResult(
            [&]
            {
                std::vector<ActionDescriptor> catalog;
                if constexpr (sizeof...(Signatures) != 0)
                {
                    catalog.reserve(sizeof...(Signatures));
                    std::optional<Error> error;
                    const auto append = [&](const auto& definition)
                    {
                        auto descriptor = definition.Describe();
                        if (const auto* failure = descriptor.TryError())
                        {
                            error.emplace(*failure);
                            return false;
                        }
                        catalog.push_back(std::move(descriptor).TakeValue());
                        return true;
                    };
                    if (!(append(definitions) && ...))
                    {
                        return Out::Failure(*error);
                    }
                    const auto id = [](const ActionDescriptor& descriptor)
                    {
                        return descriptor.id.Text();
                    };
                    std::ranges::sort(catalog, {}, id);
                    if (std::ranges::adjacent_find(catalog, {}, id) != catalog.end())
                    {
                        return Out::Failure({ErrorCode::Conflict,
                                             "Duplicate action ID in definitions",
                                             {},
                                             "duplicate_action_id"});
                    }
                }
                return Out::Success(std::move(catalog));
            });
    }
} // namespace Parity

#endif
