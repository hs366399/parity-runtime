#ifndef PARITY_CORE_DELEGATE_H
#define PARITY_CORE_DELEGATE_H

#include <concepts>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace Parity
{
    namespace Detail
    {
        // A reference result must come from an existing, directly compatible reference.
        template <typename R, typename F, typename... Args>
        concept DelegateInvocable =
            std::is_invocable_r_v<R, F, Args...> &&
            (!std::is_reference_v<R> ||
             (std::is_reference_v<std::invoke_result_t<F, Args...>> &&
              std::is_convertible_v<
                  std::add_pointer_t<std::remove_reference_t<std::invoke_result_t<F, Args...>>>,
                  std::add_pointer_t<std::remove_reference_t<R>>>));
    } // namespace Detail

    template <typename Signature> class Delegate;

    template <typename R, typename... Args> class Delegate<R(Args...)>
    {
    public:
        Delegate() noexcept = default;

        template <typename F>
            requires(!std::same_as<std::decay_t<F>, Delegate> &&
                     std::is_copy_constructible_v<std::decay_t<F>> &&
                     std::is_constructible_v<std::decay_t<F>, F> &&
                     Detail::DelegateInvocable<R, std::decay_t<F>&, Args...>)
        Delegate(F&& callable) : callable_(std::forward<F>(callable))
        {
        }

        // The caller keeps the borrowed object alive through each invocation.
        template <typename T, typename Method>
            requires(std::is_member_function_pointer_v<Method> &&
                     Detail::DelegateInvocable<R, Method, T&, Args...>)
        [[nodiscard]] static Delegate Bind(T& object, Method method)
        {
            if (!method)
            {
                return {};
            }
            return [target = std::addressof(object), method](Args&&... args) -> R
            {
                if constexpr (std::is_void_v<R>)
                {
                    static_cast<void>(std::invoke(method, *target, std::forward<Args>(args)...));
                }
                else
                {
                    return std::invoke(method, *target, std::forward<Args>(args)...);
                }
            };
        }

        [[nodiscard]] explicit operator bool() const noexcept
        {
            return static_cast<bool>(callable_);
        }

        void Reset() noexcept
        {
            callable_ = nullptr;
        }

        // An empty delegate throws std::bad_function_call.
        R operator()(Args... args) const
        {
            return callable_(std::forward<Args>(args)...);
        }

    private:
        std::function<R(Args...)> callable_;
    };
} // namespace Parity

#endif
