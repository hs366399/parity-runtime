#ifndef PARITY_CORE_EVENT_H
#define PARITY_CORE_EVENT_H

#include <Parity/Core/Delegate.h>
#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/Core/ObjectManager.h>
#include <Parity/Core/Result.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace Parity
{
    namespace Testing
    {
        struct EventTestAccess;
    }

    namespace Detail
    {
        template <typename... Args>
        concept EventArguments = ((std::is_lvalue_reference_v<Args> ||
                                   (!std::is_reference_v<Args> && std::copy_constructible<Args>)) &&
                                  ...);

        using EventSlotIndex = std::uint32_t;
        inline constexpr auto NoEventSlot = (std::numeric_limits<EventSlotIndex>::max)();

        struct AllowEventDelivery
        {
            constexpr bool operator()() const noexcept
            {
                return true;
            }
        };

        struct EventSlotKey
        {
            EventSlotIndex index = NoEventSlot;
            std::uint32_t generation = 0;
        };

        class EventConnectionState
        {
        public:
            explicit EventConnectionState(std::thread::id owner) noexcept : owner_(owner)
            {
            }

            virtual ~EventConnectionState() = default;

            [[nodiscard]] bool OnOwnerThread() const noexcept
            {
                return CheckOwnerThread(owner_);
            }

            [[nodiscard]] virtual bool IsConnected(EventSlotKey key) const noexcept = 0;
            virtual void Disconnect(EventSlotKey key) noexcept = 0;

        private:
            const std::thread::id owner_;
        };
    } // namespace Detail

    template <typename... Args>
        requires Detail::EventArguments<Args...>
    class Event;

    // A live token is used and destroyed on its event's owner thread. Keep the token to subscribe.
    class Connection final
    {
    public:
        Connection() noexcept = default;
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;

        Connection(Connection&& other) noexcept
            : state_(std::move(other.state_)), key_(std::exchange(other.key_, {}))
        {
        }

        Connection& operator=(Connection&& other) noexcept
        {
            if (this != &other && Release())
            {
                state_ = std::move(other.state_);
                key_ = std::exchange(other.key_, {});
            }
            return *this;
        }

        ~Connection()
        {
            Disconnect();
        }

        [[nodiscard]] bool IsConnected() const noexcept
        {
            const auto state = state_.lock();
            return state && state->OnOwnerThread() && state->IsConnected(key_);
        }

        void Disconnect() noexcept
        {
            (void)Release();
        }

    private:
        [[nodiscard]] bool Release() noexcept
        {
            const auto state = state_.lock();
            if (state && !state->OnOwnerThread())
            {
                return false;
            }
            state_.reset();
            const auto key = std::exchange(key_, {});
            if (state)
            {
                state->Disconnect(key);
            }
            return true;
        }

        friend struct Testing::EventTestAccess;

        template <typename... Args>
            requires Detail::EventArguments<Args...>
        friend class Event;

        Connection(std::weak_ptr<Detail::EventConnectionState> state,
                   Detail::EventSlotKey key) noexcept
            : state_(std::move(state)), key_(key)
        {
        }

        std::weak_ptr<Detail::EventConnectionState> state_;
        Detail::EventSlotKey key_;
    };

    // Owner-thread notification. Callable copy and move operations must not reenter the event.
    template <typename... Args>
        requires Detail::EventArguments<Args...>
    class Event final
    {
    public:
        using Callback = Delegate<void(Args...)>;

        Event() noexcept = default;
        Event(const Event&) = delete;
        Event& operator=(const Event&) = delete;

        ~Event()
        {
            if (Detail::CheckOwnerThread(owner_) && state_)
            {
                if (state_->first == NoSlot && !state_->active)
                {
                    state_->open = false;
                    return;
                }
                const auto state = state_;
                state->Close();
            }
        }

        [[nodiscard]] Result<Connection> Connect(Callback callback)
        {
            return ConnectBounded(std::move(callback), NoSlot);
        }

        // Limit the listener slot count, including retired slots.
        [[nodiscard]] Result<Connection> ConnectBounded(Callback callback, std::size_t slotLimit)
        {
            if (auto error = ConnectionError())
            {
                return Result<Connection>::Failure(std::move(*error));
            }
            if (!callback)
            {
                return Result<Connection>::Failure(
                    {ErrorCode::InvalidArguments, "Cannot connect an empty delegate", {}});
            }

            return AddListener(Listener(std::in_place_type<Callback>, std::move(callback)),
                               slotLimit);
        }

        // The manager and event must have the same owner. An inactive target retires on delivery.
        template <Detail::ManagedObject T, typename Method,
                  typename Gate = Detail::AllowEventDelivery>
            requires(std::is_member_function_pointer_v<Method> &&
                     std::is_invocable_v<Method, T&, Args...> &&
                     std::is_nothrow_invocable_r_v<bool, const Gate&>)
        [[nodiscard]] Result<Connection> ConnectManaged(ObjectManager& manager, ObjectRef<T> target,
                                                        Method method, Gate gate = {})
        {
            if (auto error = ConnectionError())
            {
                return Result<Connection>::Failure(std::move(*error));
            }
            if (!manager.IsOwnerThread())
            {
                return Result<Connection>::Failure(
                    {ErrorCode::PermissionDenied,
                     "Managed listener requires the event's owner thread",
                     {}});
            }
            if (!method)
            {
                return Result<Connection>::Failure(
                    {ErrorCode::InvalidArguments, "Cannot connect a null member function", {}});
            }
            if constexpr (std::is_pointer_v<Gate>)
            {
                if (!gate)
                {
                    return Result<Connection>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                }
            }
            if (!manager.Resolve(target))
            {
                return Result<Connection>::Failure(
                    {ErrorCode::NotFound,
                     "Managed event target is not active in this manager",
                     {}});
            }

            try
            {
                // Registration paired the borrowed manager with this reference's lifetime token.
                ManagedCallback callback = [owner = &manager, target, method,
                                            gate = std::move(gate)](Args&... args) -> Result<bool>
                {
                    if (!target.HasLiveRegistry())
                    {
                        return Result<bool>::Success(false);
                    }
                    const bool admitted = std::invoke(gate);
                    if constexpr (!std::is_same_v<Gate, Detail::AllowEventDelivery>)
                    {
                        if (!target.HasLiveRegistry())
                        {
                            return Result<bool>::Success(false);
                        }
                    }
                    auto* receiver = owner->Resolve(target);
                    if (!receiver)
                    {
                        return Result<bool>::Success(false);
                    }
                    if (!admitted)
                    {
                        return Result<bool>::Success(true);
                    }

                    const auto called = owner->RunInDispatch(
                        [&]
                        {
                            static_cast<void>(
                                std::invoke(method, *receiver, static_cast<Args>(args)...));
                        });
                    if (const auto* error = called.TryError())
                    {
                        return Result<bool>::Failure(*error);
                    }
                    return Result<bool>::Success(true);
                };
                return AddListener(
                    Listener(std::in_place_type<ManagedCallback>, std::move(callback)));
            }
            catch (const std::bad_alloc&)
            {
                return Result<Connection>::Failure(AllocationError());
            }
        }

        // Delivers in registration order. Dispatch stops at the first listener error.
        [[nodiscard]] Result<void> Broadcast(Args... args)
        {
            if (!Detail::CheckOwnerThread(owner_))
            {
                return Result<void>::Failure(ThreadError());
            }
            const auto state = state_;
            if (!state)
            {
                return Result<void>::Success();
            }
            if (state->active || !state->open)
            {
                return Result<void>::Failure(ActivityError());
            }

            const typename State::Activity activity(*state);
            try
            {
                for (auto index = state->first; index != NoSlot && state->open;
                     index = state->slots[index].next)
                {
                    auto& slot = state->slots[index];
                    if (!slot.live)
                    {
                        continue;
                    }
                    if (auto* callback = std::get_if<Callback>(&slot.listener))
                    {
                        (*callback)(args...);
                        continue;
                    }

                    const auto result = std::get<ManagedCallback>(slot.listener)(args...);
                    if (const auto* error = result.TryError())
                    {
                        return Result<void>::Failure(*error);
                    }
                    if (!*result.TryValue())
                    {
                        state->Retire(index);
                    }
                }
            }
            catch (const std::bad_alloc&)
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutOfMemory));
            }
            catch (...)
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::InternalError, ErrorReason::EventDispatchThrew));
            }
            return Result<void>::Success();
        }

    private:
        friend struct Testing::EventTestAccess;

        // Borrow the broadcast's arguments until the managed target has been resolved.
        using ManagedCallback = Delegate<Result<bool>(Args&...)>;
        using Listener = std::variant<std::monostate, Callback, ManagedCallback>;
        using Index = Detail::EventSlotIndex;
        static constexpr Index NoSlot = Detail::NoEventSlot;

        struct Slot
        {
            Slot(std::in_place_t, Listener&& callback) noexcept : listener(std::move(callback))
            {
            }

            Slot(const Slot&) = delete;
            Slot& operator=(const Slot&) = delete;
            Slot(Slot&&) noexcept = default;
            Slot& operator=(Slot&&) noexcept = default;

            Listener listener;
            std::uint32_t generation = 1;
            Index next = NoSlot;
            Index previous = NoSlot;
            bool live = false;
        };

        struct State final : public Detail::EventConnectionState
        {
            explicit State(std::thread::id thread) : EventConnectionState(thread)
            {
                slots.reserve(2);
            }

            bool IsConnected(Detail::EventSlotKey key) const noexcept override
            {
                return open && key.index < slots.size() && slots[key.index].live &&
                       key.generation == slots[key.index].generation;
            }

            void Disconnect(Detail::EventSlotKey key) noexcept override
            {
                if (!IsConnected(key))
                {
                    return;
                }
                Retire(key.index);
                if (!active)
                {
                    const Activity cleanup(*this);
                }
            }

            void Close() noexcept
            {
                open = false;
                while (first != NoSlot)
                {
                    Retire(first);
                }
                if (!active)
                {
                    const Activity cleanup(*this);
                }
            }

            void Retire(Index index) noexcept
            {
                auto& slot = slots[index];
                if (!slot.live)
                {
                    return;
                }
                slot.live = false;
                if (slot.previous == NoSlot)
                {
                    first = slot.next;
                }
                else
                {
                    slots[slot.previous].next = slot.next;
                }
                if (slot.next == NoSlot)
                {
                    last = slot.previous;
                }
                else
                {
                    slots[slot.next].previous = slot.previous;
                }
                // An in-flight broadcast may advance through a retired current or successor slot.
                // Leave its next link in place until delivery ends. The retired previous link
                // now belongs to the FIFO reclamation queue.
                slot.previous = NoSlot;
                if (lastRetired == NoSlot)
                {
                    firstRetired = index;
                }
                else
                {
                    slots[lastRetired].previous = index;
                }
                lastRetired = index;
            }

            void FinishActivity() noexcept
            {
                while (firstRetired != NoSlot)
                {
                    const auto index = firstRetired;
                    auto& slot = slots[index];
                    firstRetired = slot.previous;
                    if (firstRetired == NoSlot)
                    {
                        lastRetired = NoSlot;
                    }
                    auto release = std::move(slot.listener);
                    slot.listener.template emplace<std::monostate>();
                    if (slot.generation != (std::numeric_limits<std::uint32_t>::max)())
                    {
                        ++slot.generation;
                        slot.next = firstFree;
                        firstFree = index;
                    }
                    // Once the queue and free list are stable, release can disconnect other slots.
                }
                active = false;
            }

            [[nodiscard]] Detail::EventSlotKey Append(Listener&& listener)
            {
                auto index = firstFree;
                if (index == NoSlot)
                {
                    index = static_cast<Index>(slots.size());
                    slots.emplace_back(std::in_place, std::move(listener));
                }
                else
                {
                    firstFree = slots[index].next;
                    slots[index].listener = std::move(listener);
                }
                auto& slot = slots[index];
                slot.previous = last;
                slot.next = NoSlot;
                slot.live = true;
                if (last == NoSlot)
                {
                    first = index;
                }
                else
                {
                    slots[last].next = index;
                }
                last = index;
                return {index, slot.generation};
            }

            struct Activity
            {
                explicit Activity(State& state) noexcept : state_(state)
                {
                    state_.active = true;
                }

                Activity(const Activity&) = delete;
                Activity& operator=(const Activity&) = delete;

                ~Activity()
                {
                    state_.FinishActivity();
                }

            private:
                State& state_;
            };

            std::vector<Slot> slots;
            Index first = NoSlot;
            Index last = NoSlot;
            Index firstFree = NoSlot;
            Index firstRetired = NoSlot;
            Index lastRetired = NoSlot;
            bool open = true;
            bool active = false;
        };

        [[nodiscard]] std::optional<Error> ConnectionError() const
        {
            if (!Detail::CheckOwnerThread(owner_))
            {
                return ThreadError();
            }
            if (state_ && (state_->active || !state_->open))
            {
                return ActivityError();
            }
            return std::nullopt;
        }

        [[nodiscard]] Result<Connection> AddListener(Listener listener,
                                                     std::size_t slotLimit = NoSlot)
        {
            try
            {
                if (slotLimit == 0)
                {
                    return Result<Connection>::Failure(
                        {ErrorCode::Unavailable, "Event listener capacity exhausted", {}});
                }
                if (!state_)
                {
                    state_ = std::make_shared<State>(owner_);
                }
                const auto state = state_;
                if (state->slots.size() > slotLimit ||
                    (state->firstFree == NoSlot &&
                     (state->slots.size() >= slotLimit || state->slots.size() >= NoSlot ||
                      state->slots.size() == state->slots.max_size())))
                {
                    return Result<Connection>::Failure(
                        {ErrorCode::Unavailable, "Event listener capacity exhausted", {}});
                }

                const typename State::Activity activity(*state);
                const auto key = state->Append(std::move(listener));
                return Result<Connection>::Success(Connection(state, key));
            }
            catch (const std::bad_alloc&)
            {
                return Result<Connection>::Failure(AllocationError());
            }
        }

        [[nodiscard]] static Error AllocationError()
        {
            return Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutOfMemory);
        }

        [[nodiscard]] static Error ThreadError()
        {
            return {ErrorCode::PermissionDenied, "Event requires its owner thread", {}};
        }

        [[nodiscard]] static Error ActivityError()
        {
            return {ErrorCode::Conflict, "Event is delivering or releasing listeners", {}};
        }

        const std::thread::id owner_ = std::this_thread::get_id();
        std::shared_ptr<State> state_;
    };
} // namespace Parity

#endif
