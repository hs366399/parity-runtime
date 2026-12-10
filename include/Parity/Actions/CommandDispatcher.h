#ifndef PARITY_ACTIONS_COMMAND_DISPATCHER_H
#define PARITY_ACTIONS_COMMAND_DISPATCHER_H

#include <Parity/Actions/Export.h>
#include <Parity/Actions/InvocationContext.h>
#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>

#include <concepts>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stop_token>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace Parity
{
    class CommandDispatcher;
    template <typename Signature> class ActionRef;

    namespace Detail
    {
        template <typename Function> struct AuditedAction;
        template <typename Callback> inline constexpr bool TracksActionAudit = false;
        template <typename Function>
        inline constexpr bool TracksActionAudit<AuditedAction<Function>> = true;
    } // namespace Detail

    template <typename T> class CommandOutcome final
    {
    public:
        CommandOutcome(const CommandOutcome&) = delete;
        CommandOutcome& operator=(const CommandOutcome&) = delete;

        // This borrowed view and its contents are valid only during the completion callback.
        [[nodiscard]] const Result<T>& View() const noexcept
        {
            return result_;
        }

        // Transfer the result once. Any throwing payload move occurs inside the observer.
        [[nodiscard]] Result<T> TakeResult()
        {
            return std::move(result_);
        }

    private:
        friend class CommandDispatcher;
        explicit CommandOutcome(Result<T>& result) noexcept : result_(result)
        {
        }
        Result<T>& result_;
    };

    class CommandCancellation final
    {
    public:
        CommandCancellation(CommandCancellation&&) noexcept = default;
        CommandCancellation& operator=(CommandCancellation&&) noexcept = default;

        [[nodiscard]] bool RequestCancellation() noexcept
        {
            return source_.request_stop();
        }

    private:
        friend class CommandDispatcher;
        explicit CommandCancellation(std::stop_source source) noexcept : source_(std::move(source))
        {
        }

        std::stop_source source_;
    };

    template <typename T> class CommandTicket final
    {
    public:
        CommandTicket(CommandTicket&&) noexcept = default;
        CommandTicket& operator=(CommandTicket&&) noexcept = default;

        // Returns whether this call requested stop first. Registered stop callbacks run on
        // the requesting thread. A running command still controls its own outcome.
        [[nodiscard]] bool RequestCancellation() noexcept
        {
            return cancellation_.request_stop();
        }

        // The dispatcher owner must keep draining while a queued result is unfinished.
        // Future retrieval can propagate exceptions from moving the result payload.
        [[nodiscard]] std::future<Result<T>> TakeFuture() noexcept
        {
            return std::move(future_);
        }

    private:
        friend class CommandDispatcher;

        CommandTicket(std::future<Result<T>> future, std::stop_source cancellation) noexcept
            : future_(std::move(future)), cancellation_(std::move(cancellation))
        {
        }

        std::future<Result<T>> future_;
        std::stop_source cancellation_;
    };

    struct CommandDrain
    {
        std::size_t processed;
        bool workRemaining;
    };

    class CommandDispatcher final
    {
    public:
        using WakeHook = std::function<Result<void>()>;
        static constexpr std::size_t DefaultCapacity = 256;
        static constexpr std::size_t DefaultDrainBudget = 64;

        // Create, invoke, drain, shut down and destroy on one owner thread. Wake may run
        // concurrently on submitting threads and must only signal or schedule owner work.
        [[nodiscard]] static PARITY_ACTIONS_API Result<std::unique_ptr<CommandDispatcher>>
        Create(WakeHook wake, std::size_t capacity = DefaultCapacity);
        PARITY_ACTIONS_API ~CommandDispatcher();

        CommandDispatcher(const CommandDispatcher&) = delete;
        CommandDispatcher& operator=(const CommandDispatcher&) = delete;

        // Producers must finish submission and wake calls before destruction. The caller owns
        // captured data and must arrange its lifetime through completion or failed admission.
        template <typename T, typename Callback>
            requires(std::is_void_v<T> || std::is_object_v<T>) &&
                    std::is_move_constructible_v<Result<T>> &&
                    std::constructible_from<std::decay_t<Callback>, Callback> &&
                    std::same_as<std::invoke_result_t<std::decay_t<Callback>&,
                                                      const InvocationContext&, std::stop_token>,
                                 Result<T>>
        [[nodiscard]] Result<CommandTicket<T>> Submit(InvocationContext context,
                                                      Callback&& callback)
        {
            using Admission = Result<CommandTicket<T>>;
            try
            {
                if (const auto status = CheckCapacity(); status != QueueStatus::Available)
                {
                    return Admission::Failure(QueueError(status));
                }
                auto command = std::make_shared<QueuedCommand<T, std::decay_t<Callback>>>(
                    std::move(context), std::forward<Callback>(callback));
                CommandTicket<T> ticket(command->completion.get_future(), command->cancellation);
                const auto admitted = Admit(command);
                if (const auto* error = admitted.TryError())
                {
                    return Admission::Failure(*error);
                }
                return Admission::Success(std::move(ticket));
            }
            catch (const std::bad_alloc&)
            {
                return Admission::Failure({ErrorCode::Unavailable, {}, {}});
            }
            catch (...)
            {
                return Admission::Failure({ErrorCode::InternalError, {}, {}});
            }
        }

        // A successful submission has one owner-thread terminal delivery instead of a future.
        // Failed admission destroys captures without calling completion. Completion can run before
        // SubmitWithCompletion returns and may enqueue more work. Observer exceptions are
        // contained.
        template <typename T, typename Callback, typename Completion>
            requires std::same_as<std::invoke_result_t<std::decay_t<Callback>&,
                                                       const InvocationContext&, std::stop_token>,
                                  Result<T>> &&
                     std::is_invocable_v<std::decay_t<Completion>&, CommandOutcome<T>&>
        [[nodiscard]] Result<CommandCancellation> SubmitWithCompletion(InvocationContext context,
                                                                       Callback&& callback,
                                                                       Completion&& completion)
        {
            using Admission = Result<CommandCancellation>;
            return Detail::GuardResult(
                [&]() -> Admission
                {
                    if constexpr (std::is_pointer_v<std::decay_t<Completion>> ||
                                  requires { completion.operator bool(); })
                    {
                        if (!static_cast<bool>(completion))
                        {
                            return Admission::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                        }
                    }
                    if (const auto status = CheckCapacity(); status != QueueStatus::Available)
                    {
                        return Admission::Failure(QueueError(status));
                    }
                    auto command = std::make_shared<
                        CallbackCommand<T, std::decay_t<Callback>, std::decay_t<Completion>>>(
                        std::move(context), std::forward<Callback>(callback),
                        std::forward<Completion>(completion));
                    CommandCancellation ticket(command->cancellation);
                    const auto admitted = Admit(command);
                    if (const auto* error = admitted.TryError())
                    {
                        return Admission::Failure(*error);
                    }
                    return Admission::Success(std::move(ticket));
                });
        }

        // Direct work is admitted only while the owner is idle and the queue is empty.
        template <typename T, typename Callback>
            requires std::same_as<
                std::invoke_result_t<Callback&, const InvocationContext&, std::stop_token>,
                Result<T>>
        [[nodiscard]] Result<T> Invoke(const InvocationContext& context, Callback&& callback,
                                       std::stop_token cancellation = {})
        {
            if (auto error = BeginExecution(true))
            {
                return Result<T>::Failure(std::move(*error));
            }
            const ExecutionScope execution{executing_};
            if constexpr (Detail::TracksActionAudit<Callback>)
            {
                if (callback.HasAudit())
                {
                    return Detail::GuardResult(
                        [&]
                        {
                            const InvocationContext snapshot(context);
                            return RunAndRecord<T>(snapshot, cancellation, callback);
                        });
                }
            }
            return Run<T>(context, cancellation, callback);
        }

        // Canceled and expired entries use one place in the budget. Call again when work remains.
        [[nodiscard]] PARITY_ACTIONS_API Result<CommandDrain>
        Drain(std::size_t budget = DefaultDrainBudget);

        // Check an owner-thread stop predicate between deliveries, including before the first.
        [[nodiscard]] PARITY_ACTIONS_API Result<CommandDrain>
        Drain(std::size_t budget, const Delegate<bool()>& stopRequested);

        // Close admission and cancel pending entries. An active command retains its own result.
        [[nodiscard]] PARITY_ACTIONS_API Result<void> Shutdown();
        [[nodiscard]] PARITY_ACTIONS_API std::size_t PendingCount() noexcept;

    private:
        template <typename Signature> friend class ActionRef;
        friend class NamedActionRef;

        enum class QueueStatus
        {
            Available,
            Full,
            Closed,
        };

        struct ExecutionScope
        {
            bool& executing;
            ~ExecutionScope()
            {
                executing = false;
            }
        };

        struct Command
        {
            virtual ~Command() = default;
            virtual void Execute() noexcept = 0;
            virtual void Cancel() noexcept = 0;
        };

        template <typename T, typename Callback> struct QueuedCommand final : Command
        {
            template <typename Source>
            QueuedCommand(InvocationContext context, Source&& callback)
                : completion(
                      [this](bool execute)
                      {
                          if constexpr (Detail::TracksActionAudit<Callback>)
                          {
                              return FinishAudited(execute);
                          }
                          else
                          {
                              return Finish(execute);
                          }
                      }),
                  context_(std::move(context)),
                  callback_(std::in_place, std::forward<Source>(callback))
            {
            }

            void Execute() noexcept override
            {
                completion(true);
            }

            void Cancel() noexcept override
            {
                completion(false);
            }

            // Capture a throwing result move in the existing shared state without publishing twice.
            std::packaged_task<Result<T>(bool)> completion;
            std::stop_source cancellation;

        private:
            struct ReleaseCapture
            {
                std::optional<Callback>& callback;
                ~ReleaseCapture()
                {
                    callback.reset();
                }
            };

            Result<T> Finish(bool execute) noexcept
            {
                // The producer may still hold the command while calling its wake hook.
                const ReleaseCapture release{callback_};
                if (execute)
                {
                    return Run<T>(context_, cancellation.get_token(), *callback_);
                }
                return Result<T>::Failure({ErrorCode::Cancelled, {}, {}});
            }

            Result<T> FinishAudited(bool execute)
            {
                const ReleaseCapture release{callback_};
                if (execute)
                {
                    return RunWithTerminal<T>(context_, cancellation.get_token(), *callback_);
                }
                RecordTerminal(*callback_, context_, ErrorCode::Cancelled);
                return Result<T>::Failure({ErrorCode::Cancelled, {}, {}});
            }

            InvocationContext context_;
            std::optional<Callback> callback_;
        };

        template <typename T, typename Callback, typename Completion>
        struct CallbackCommand final : Command
        {
            template <typename F, typename G>
            CallbackCommand(InvocationContext context, F&& callback, G&& completion)
                : context_(std::move(context)), callback_(std::in_place, std::forward<F>(callback)),
                  completion_(std::in_place, std::forward<G>(completion))
            {
            }

            void Execute() noexcept override
            {
                Publish(Run<T>(context_, cancellation.get_token(), *callback_));
            }

            void Cancel() noexcept override
            {
                Publish(Result<T>::Failure(Error::Builtin(ErrorCode::Cancelled)));
            }

            std::stop_source cancellation;

        private:
            void Publish(Result<T>&& result) noexcept
            {
                const auto* error = result.TryError();
                RecordTerminal(*callback_, context_,
                               error ? std::optional(error->Code()) : std::nullopt);
                callback_.reset();
                try
                {
                    CommandOutcome<T> outcome(result);
                    std::invoke(*completion_, outcome);
                }
                catch (...)
                {
                    // Delivery has been attempted. An observer cannot replace the outcome.
                }
                completion_.reset();
            }

            InvocationContext context_;
            std::optional<Callback> callback_;
            std::optional<Completion> completion_;
        };

        template <typename Callback>
        static void RecordTerminal(Callback& callback, const InvocationContext& context,
                                   std::optional<ErrorCode> error) noexcept
        {
            if constexpr (Detail::TracksActionAudit<Callback>)
            {
                callback.RecordTerminal(context, error);
            }
        }

        template <typename T, typename Callback>
        static Result<T> RunAndRecord(const InvocationContext& context,
                                      std::stop_token cancellation, Callback& callback)
        {
            auto result = Run<T>(context, std::move(cancellation), callback);
            const auto* error = result.TryError();
            RecordTerminal(callback, context, error ? std::optional(error->Code()) : std::nullopt);
            return result;
        }

        template <typename T, typename Callback>
        static Result<T> RunWithTerminal(const InvocationContext& context,
                                         std::stop_token cancellation, Callback& callback)
        {
            if constexpr (Detail::TracksActionAudit<Callback>)
            {
                if (callback.HasAudit())
                {
                    return RunAndRecord<T>(context, std::move(cancellation), callback);
                }
            }
            return Run<T>(context, std::move(cancellation), callback);
        }

        template <typename T, typename Callback>
        static Result<T> Run(const InvocationContext& context, std::stop_token cancellation,
                             Callback& callback) noexcept
        {
            if (cancellation.stop_requested())
            {
                return Result<T>::Failure({ErrorCode::Cancelled, {}, {}});
            }
            if (context.deadline && std::chrono::steady_clock::now() >= *context.deadline)
            {
                return Result<T>::Failure({ErrorCode::Timeout, {}, {}});
            }
            if constexpr (std::is_pointer_v<Callback> || std::is_member_pointer_v<Callback>)
            {
                if (!callback)
                {
                    return Result<T>::Failure({ErrorCode::InvalidArguments, {}, {}});
                }
            }
            return Detail::GuardResult(
                [&]()
                {
                    return std::invoke(callback, context, std::move(cancellation));
                });
        }

        CommandDispatcher(WakeHook wake, std::size_t capacity);
        [[nodiscard]] PARITY_ACTIONS_API std::optional<Error> BeginExecution(bool requireEmpty);
        [[nodiscard]] PARITY_ACTIONS_API QueueStatus CheckCapacity();
        [[nodiscard]] PARITY_ACTIONS_API Result<void>
        Admit(const std::shared_ptr<Command>& command);
        [[nodiscard]] QueueStatus Enqueue(const std::shared_ptr<Command>& command);
        [[nodiscard]] static PARITY_ACTIONS_API Error QueueError(QueueStatus status) noexcept;
        [[nodiscard]] QueueStatus CapacityLocked() const noexcept;
        [[nodiscard]] Result<void> Signal() const;
        [[nodiscard]] bool Withdraw(const std::shared_ptr<Command>& command);
        void Close();

        const WakeHook wake_;
        const std::thread::id owner_;
        std::mutex mutex_;
        std::vector<std::shared_ptr<Command>> ring_;
        std::size_t head_ = 0;
        std::size_t size_ = 0;
        bool closed_ = false;
        bool executing_ = false;
    };
} // namespace Parity

#endif
