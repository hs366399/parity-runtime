#ifndef PARITY_ACTIONS_ACTION_EVENT_BINDING_H
#define PARITY_ACTIONS_ACTION_EVENT_BINDING_H

#include <Parity/Actions/ActionRef.h>
#include <Parity/Core/Event.h>

#include <functional>
#include <memory>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

namespace Parity
{
    // The view owns this token on the event/dispatcher owner thread. Disconnecting suppresses
    // further admission and visual refresh. Accepted commands retain their normal outcome.
    class ActionEventBinding final
    {
    public:
        ActionEventBinding(ActionEventBinding&&) noexcept = default;
        ActionEventBinding& operator=(ActionEventBinding&& other) noexcept
        {
            if (this != &other)
            {
                Disconnect();
                connection_ = std::move(other.connection_);
                lifetime_ = std::move(other.lifetime_);
            }
            return *this;
        }

        ~ActionEventBinding()
        {
            Disconnect();
        }

        void Disconnect() noexcept
        {
            if (lifetime_)
            {
                lifetime_->active = false;
                connection_.Disconnect();
                lifetime_.reset();
            }
        }

        // The publisher supplies presentation input. The managed target owns the refresh
        // lifetime and the dispatcher outlives the connected binding. Projection must follow
        // ActionRef's queued argument ownership contract. Refresh borrows the action Result
        // for this call and reports a separate Result<void> for visual update failures.
        template <Detail::ManagedObject T, typename R, typename... Args, typename... Input,
                  typename Context, typename Project, typename Refresh,
                  typename Gate = Detail::AllowEventDelivery>
            requires(std::is_invocable_r_v<InvocationContext, Context&, T&> ||
                     std::is_same_v<std::invoke_result_t<Context&, T&>,
                                    Result<InvocationContext>>) &&
                    std::is_invocable_r_v<std::tuple<Args...>, Project&, T&, Input...> &&
                    std::is_invocable_r_v<Result<void>, Refresh&, T&, const Result<R>&> &&
                    std::is_nothrow_invocable_r_v<bool, const Gate&>
        [[nodiscard]] static Result<ActionEventBinding>
        Connect(ObjectManager& manager, ObjectRef<T> target, Event<Input...>& event,
                CommandDispatcher& dispatcher, ActionRef<R(Args...)> action, Context makeContext,
                Project project, Refresh refresh, Gate gate = {})
        {
            using Out = Result<ActionEventBinding>;
            if constexpr (std::is_pointer_v<Gate>)
            {
                if (!gate)
                {
                    return Out::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                }
            }
            if (!manager.IsOwnerThread())
            {
                return Out::Failure(
                    Error::Builtin(ErrorCode::PermissionDenied, ErrorReason::WrongThread));
            }
            if (!manager.Resolve(target))
            {
                return Out::Failure(Error::Builtin(ErrorCode::NotFound));
            }
            if (const auto error = action.CheckDispatcher(dispatcher))
            {
                return Out::Failure(Error::Builtin(*error));
            }
            if (action.owner_ != std::this_thread::get_id())
            {
                return Out::Failure(
                    Error::Builtin(ErrorCode::PermissionDenied, ErrorReason::WrongThread));
            }
            if (const auto record = action.record_.lock(); !record || !record->active)
            {
                return Out::Failure(Error::Builtin(ErrorCode::NotFound));
            }

            struct State final : Lifetime
            {
                ObjectManager& manager;
                ObjectRef<T> target;
                CommandDispatcher& dispatcher;
                ActionRef<R(Args...)> action;
                Context context;
                Project project;
                Refresh refresh;
                Gate gate;

                [[nodiscard]] T* Resolve() const noexcept
                {
                    if (!active || !target.HasLiveRegistry())
                    {
                        return nullptr;
                    }
                    if constexpr (!std::is_same_v<Gate, Detail::AllowEventDelivery>)
                    {
                        if (!std::invoke(gate) || !active || !target.HasLiveRegistry())
                        {
                            return nullptr;
                        }
                    }
                    return manager.Resolve(target);
                }

                void Reconcile(const Result<R>& outcome)
                {
                    if (auto* receiver = Resolve())
                    {
                        const auto result = manager.RunInDispatch(
                            [&]
                            {
                                return std::invoke(refresh, *receiver, outcome);
                            });
                        if (const auto* error = result.TryError())
                        {
                            throw *error;
                        }
                    }
                }

                void Admit(const std::weak_ptr<State>& weak, Input... input)
                {
                    if (!Resolve())
                    {
                        return;
                    }
                    const auto admitted = manager.RunInDispatch(
                        [&]() -> Result<void>
                        {
                            auto* receiver = Resolve();
                            if (!receiver)
                            {
                                return Result<void>::Success();
                            }
                            auto contextResult = std::invoke(context, *receiver);
                            constexpr bool fallible =
                                std::is_same_v<decltype(contextResult), Result<InvocationContext>>;
                            if constexpr (fallible)
                            {
                                if (const auto* error = contextResult.TryError())
                                {
                                    return Result<void>::Failure(*error);
                                }
                            }
                            receiver = Resolve();
                            if (!receiver)
                            {
                                return Result<void>::Success();
                            }
                            std::tuple<Args...> args =
                                std::invoke(project, *receiver, std::forward<Input>(input)...);
                            if (!Resolve())
                            {
                                return Result<void>::Success();
                            }
                            const auto request = [&]() -> InvocationContext
                            {
                                if constexpr (fallible)
                                {
                                    return std::move(contextResult).TakeValue();
                                }
                                else
                                {
                                    return std::move(contextResult);
                                }
                            };
                            const auto result = std::apply(
                                [&](auto&&... value)
                                {
                                    return action.SubmitWithCompletion(
                                        dispatcher, request(),
                                        [weak](CommandOutcome<R>& completion)
                                        {
                                            if (auto live = weak.lock())
                                            {
                                                live->Reconcile(completion.View());
                                            }
                                        },
                                        std::forward<decltype(value)>(value)...);
                                },
                                std::move(args));
                            return result ? Result<void>::Success()
                                          : Result<void>::Failure(*result.TryError());
                        });
                    if (const auto* error = admitted.TryError())
                    {
                        Reconcile(Result<R>::Failure(*error));
                    }
                }
            };

            return Detail::GuardResult(
                [&]() -> Out
                {
                    auto state = std::make_shared<State>(State{{},
                                                               manager,
                                                               target,
                                                               dispatcher,
                                                               std::move(action),
                                                               std::move(makeContext),
                                                               std::move(project),
                                                               std::move(refresh),
                                                               std::move(gate)});
                    const std::weak_ptr<State> weak = state;
                    auto connection = event.Connect(
                        [weak](Input... input)
                        {
                            if (auto live = weak.lock())
                            {
                                live->Admit(weak, std::forward<Input>(input)...);
                            }
                        });
                    if (const auto* error = connection.TryError())
                    {
                        return Out::Failure(*error);
                    }
                    return Out::Success(
                        ActionEventBinding(std::move(connection).TakeValue(), std::move(state)));
                });
        }

    private:
        struct Lifetime
        {
            bool active = true;
        };

        ActionEventBinding(Connection connection, std::shared_ptr<Lifetime> lifetime) noexcept
            : connection_(std::move(connection)), lifetime_(std::move(lifetime))
        {
        }

        Connection connection_;
        std::shared_ptr<Lifetime> lifetime_;
    };
} // namespace Parity

#endif
