#ifndef PARITY_ACTIONS_DETAIL_NAMED_ACTION_CODEC_H
#define PARITY_ACTIONS_DETAIL_NAMED_ACTION_CODEC_H

#include <Parity/Actions/ActionCodec.h>
#include <Parity/Actions/ActionRef.h>

namespace Parity::Detail
{
    template <typename Signature> struct NamedActionCodec;

    template <typename R, typename... Args> struct NamedActionCodec<R(Args...)>
    {
        static Result<ActionValue> Invoke(const ActionRecord& action,
                                          const InvocationContext& context, std::stop_token stop,
                                          const ActionValue::Record& arguments,
                                          ActionRevisionStamp* stamp)
        {
            using Outcome = Result<ActionValue>;
            const auto& schema = action.Metadata()->arguments;
            if (arguments.size() > ActionCodecLimits::MaxEntries)
            {
                return Outcome::Failure(
                    {ErrorCode::InvalidArguments, "Too many arguments", {}, "codec_budget"});
            }
            std::array<const ActionValue*, sizeof...(Args)> values{};
            ActionCodecBudget keyBudget;
            for (const auto& field : arguments)
            {
                if (!keyBudget.TakeText(field.name))
                {
                    return Outcome::Failure(
                        {ErrorCode::InvalidArguments, "Invalid argument key", {}, "codec_text"});
                }
                const auto expected =
                    std::ranges::find(schema, field.name, &ActionArgumentSchema::name);
                if (expected == schema.end())
                {
                    return Outcome::Failure(
                        {ErrorCode::InvalidArguments, "Unknown argument", {}, "unknown_field"});
                }
                auto& value = values[static_cast<std::size_t>(expected - schema.begin())];
                if (value)
                {
                    ActionCodecDiagnostic diagnostic;
                    diagnostic.expected = expected->kind;
                    diagnostic.actual = ValueKind(field.value);
                    diagnostic.reason = "duplicate_field";
                    diagnostic.Field(expected->name);
                    return Outcome::Failure(diagnostic.ToError());
                }
                value = &field.value;
            }

            std::tuple<std::optional<Args>...> decoded;
            std::optional<Error> failure;
            if constexpr (sizeof...(Args) != 0)
            {
                const auto decode = [&]<std::size_t I>()
                {
                    using T = std::tuple_element_t<I, std::tuple<Args...>>;
                    ActionCodecDiagnostic diagnostic;
                    if (!values[I])
                    {
                        diagnostic.expected = schema[I].kind;
                        diagnostic.reason = "missing_field";
                        diagnostic.Field(schema[I].name);
                        failure.emplace(diagnostic.ToError());
                        return false;
                    }
                    auto result = DecodeActionValue<T>(*values[I], &diagnostic);
                    if (auto* error = result.TryError())
                    {
                        if (diagnostic.reason.empty())
                        {
                            failure.emplace(*error);
                        }
                        else
                        {
                            diagnostic.Field(schema[I].name);
                            failure.emplace(diagnostic.ToError());
                        }
                        return false;
                    }
                    std::get<I>(decoded).emplace(std::move(result).TakeValue());
                    return true;
                };
                const bool valid = [&]<std::size_t... I>(std::index_sequence<I...>)
                {
                    return (decode.template operator()<I>() && ...);
                }(std::index_sequence_for<Args...>{});
                if (!valid)
                {
                    return Outcome::Failure(*failure);
                }
            }
            const auto& record = static_cast<const TypedActionRecord<R(Args...)>&>(action);
            auto result = std::apply(
                [&](auto&... value)
                {
                    auto* revision = stamp && stamp->observeCompletion ? nullptr : stamp;
                    return record.Execute(context, std::move(stop), false, revision, (*value)...);
                },
                decoded);
            if (auto* error = result.TryError())
            {
                return Outcome::Failure(*error);
            }
            if (stamp && stamp->observeCompletion)
            {
                stamp->actionCompleted = true;
            }
            if constexpr (std::is_void_v<R>)
            {
                return Outcome::Success(ActionValue{});
            }
            else
            {
                auto encoded = EncodeActionValue(*result.TryValue());
                if (const auto* error = encoded.TryError();
                    error && error->Code() == ErrorCode::InvalidArguments)
                {
                    return Outcome::Failure({ErrorCode::InternalError,
                                             "Action result cannot be encoded",
                                             {},
                                             "invalid_action_result"});
                }
                return encoded;
            }
        }

        [[nodiscard]] static constexpr DescribedAction::NamedHandler Handler() noexcept
        {
            if constexpr ((std::is_void_v<R> || ActionCodecType<R>) &&
                          (ActionCodecType<Args> && ...))
            {
                return &Invoke;
            }
            else
            {
                return nullptr;
            }
        }
    };
} // namespace Parity::Detail

#endif
