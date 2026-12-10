#include "DelegateEventTests.h"

#include <Parity/Core/Delegate.h>
#include <Parity/Core/Event.h>

#include "Test.h"
#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

namespace Parity::Testing
{
    struct EventTestAccess
    {
        static void SetGeneration(Event<>& event, Connection& token, std::uint32_t generation)
        {
            event.state_->slots[token.key_.index].generation = generation;
            token.key_.generation = generation;
        }

        static Detail::EventSlotKey Key(const Connection& token)
        {
            return token.key_;
        }

        static Connection RetainKey(const Connection& token)
        {
            return Connection(token.state_, token.key_);
        }
    };

    namespace
    {
        template <typename T>
        concept SupportsEvent = requires { typename Event<T>; };

        struct MoveOnlyCallable
        {
            std::unique_ptr<int> value;
            void operator()() const
            {
            }
        };

        static_assert(!std::is_constructible_v<Delegate<void()>, MoveOnlyCallable>);
        static_assert(!std::is_constructible_v<Delegate<const int&()>, int (*)()>);
        static_assert(!std::is_copy_constructible_v<Connection>);
        static_assert(std::is_nothrow_move_constructible_v<Connection>);
        static_assert(SupportsEvent<int> && SupportsEvent<std::unique_ptr<int>&>);
        static_assert(!SupportsEvent<int&&> && !SupportsEvent<std::unique_ptr<int>>);

        int Twice(int value)
        {
            return value * 2;
        }

        struct Counter
        {
            int value = 4;

            int Add(int amount)
            {
                value += amount;
                return value;
            }

            const int& Get() const
            {
                return value;
            }

            static int Identity(int value)
            {
                return value;
            }
        };

        Connection Take(Result<Connection> connected)
        {
            Require(connected.HasValue(), "Expected a listener connection");
            return std::move(*connected.TryValue());
        }
    } // namespace

    void VerifyDelegate()
    {
        Delegate<int(int)> freeFunction = Twice;
        Require(freeFunction(3) == 6, "The delegate must forward to a free function");
        Delegate<int(int)> staticFunction = Counter::Identity;
        Require(staticFunction(7) == 7, "The delegate must support static member functions");

        Counter counter;
        auto member = Delegate<int(int)>::Bind(counter, &Counter::Add);
        Require(member(5) == 9 && counter.value == 9, "Expected a borrowed member invocation");
        const Counter& view = counter;
        auto reference = Delegate<const int&()>::Bind(view, &Counter::Get);
        Require(&reference() == &counter.value, "The delegate must preserve a reference result");
        Delegate<void(int)>::Bind(counter, &Counter::Add)(1);
        Require(counter.value == 10, "A void delegate can discard a member's result");
        int (Counter::*nullMethod)(int) = nullptr;
        Require(!Delegate<int(int)>::Bind(counter, nullMethod), "A null method must bind empty");

        Delegate<int(int)> lambda = [value = 1](int amount) mutable
        {
            return value += amount;
        };
        auto copy = lambda;
        Require(lambda(4) == 5 && copy(2) == 3, "Copies must own independent callable state");
        Delegate<std::unique_ptr<int>(std::unique_ptr<int>)> forward =
            [](std::unique_ptr<int> value)
        {
            return value;
        };
        auto payload = std::make_unique<int>(11);
        const auto moved = forward(std::move(payload));
        Require(moved && *moved == 11 && !payload, "Single-cast forwarding must support moves");

        freeFunction.Reset();
        Require(!freeFunction, "Reset must unbind the delegate");
        try
        {
            (void)freeFunction(0);
        }
        catch (const std::bad_function_call&)
        {
            return;
        }
        Require(false, "Empty invocation must throw std::bad_function_call");
    }

    void VerifyEventArguments()
    {
        Event<std::string, int&> event;
        std::string left;
        std::string right;
        auto one = Take(event.Connect(
            [&](std::string value, int& count)
            {
                left = std::move(value);
                ++count;
            }));
        auto two = Take(event.Connect(
            [&](std::string value, int& count)
            {
                right = std::move(value);
                ++count;
            }));
        int observed = 0;
        const auto original = std::string("repeatable");
        Require(event.Broadcast(original, observed).HasValue() && one.IsConnected() &&
                    two.IsConnected() && left == original && right == original && observed == 2,
                "Every listener must receive its own value and see the borrowed argument");
    }

    void VerifyEventConnections()
    {
        Connection survivor;
        int calls = 0;
        {
            Event<> event;
            Require(event.Broadcast().HasValue(), "An unused event must broadcast successfully");
            const auto invalid = event.Connect({});
            Require(invalid.TryError() && invalid.TryError()->Code() == ErrorCode::InvalidArguments,
                    "Connecting an empty delegate must fail");

            {
                auto scoped = Take(event.Connect(
                    [&]
                    {
                        ++calls;
                    }));
                survivor = Take(event.Connect(
                    [&]
                    {
                        calls += 10;
                    }));
                Require(event.Broadcast().HasValue() && scoped.IsConnected() && calls == 11,
                        "A retained token must receive delivery");
            }
            Require(event.Broadcast().HasValue() && calls == 21, "Scope exit must disconnect");
            auto moved = std::move(survivor);
            Require(!survivor.IsConnected() && moved.IsConnected(), "Move must transfer ownership");
            survivor = Take(event.Connect(
                [&]
                {
                    calls += 100;
                }));
            survivor = std::move(moved);
            moved.Disconnect();
            Require(event.Broadcast().HasValue() && calls == 31 && survivor.IsConnected(),
                    "Move assignment must disconnect the destination's previous listener");
        }
        Require(!survivor.IsConnected(), "A token must expire with its publisher");
        survivor.Disconnect();
        survivor.Disconnect();
    }

    void VerifyEventDispatch()
    {
        Event<> event;
        Event<> other;
        int foreignDeliveries = 0;
        auto foreign = Take(other.Connect(
            [&]
            {
                ++foreignDeliveries;
            }));
        Connection self;
        Connection later;
        auto captured = std::make_shared<int>(1);
        std::weak_ptr<int> observed = captured;
        self = Take(event.Connect(
            [&, keep = std::move(captured)]
            {
                self.Disconnect();
                later.Disconnect();
                Require(
                    !self.IsConnected() && !later.IsConnected() && *keep == 1 &&
                        !observed.expired(),
                    "Disconnection must invalidate tokens without destroying the running callable");
                const auto nested = event.Broadcast();
                const auto added = event.Connect(
                    []
                    {
                    });
                Require(nested.TryError() && nested.TryError()->Code() == ErrorCode::Conflict &&
                            added.TryError() && added.TryError()->Code() == ErrorCode::Conflict,
                        "Nested broadcast and registration must reject active delivery");
                Require(other.Broadcast().HasValue(),
                        "An unrelated event may broadcast synchronously");
            }));
        bool removedCalled = false;
        later = Take(event.Connect(
            [&]
            {
                removedCalled = true;
            }));
        Require(event.Broadcast().HasValue() && !removedCalled && observed.expired() &&
                    foreign.IsConnected() && foreignDeliveries == 1,
                "A listener invalidated before its turn must be skipped, and retired captures "
                "released");

        auto throwing = std::make_shared<int>(2);
        observed = throwing;
        self = Take(event.Connect(
            [&, keep = std::move(throwing)]
            {
                self.Disconnect();
                Require(*keep == 2, "A throwing listener must also survive its own disconnect");
                throw std::runtime_error("listener failed");
            }));
        int afterward = 0;
        auto tail = Take(event.Connect(
            [&]
            {
                ++afterward;
            }));
        const auto failed = event.Broadcast();
        Require(failed.TryError() && failed.TryError()->Code() == ErrorCode::InternalError &&
                    observed.expired() && afterward == 0 && tail.IsConnected(),
                "Failure must stop delivery and release its retired capture before returning");
        auto recovery = Take(event.Connect(
            []
            {
            }));
        Require(recovery.IsConnected() && event.Broadcast().HasValue() && afterward == 1,
                "Unwind must restore idle dispatch");

        Event<> exhausted;
        auto allocation = Take(exhausted.Connect(
            []
            {
                throw std::bad_alloc();
            }));
        const auto outOfMemory = exhausted.Broadcast();
        Require(outOfMemory.TryError() &&
                    outOfMemory.TryError()->Code() == ErrorCode::Unavailable &&
                    allocation.IsConnected(),
                "Allocation failure must map to Unavailable");

        Event<> ordered;
        std::array<int, 3> trace{};
        std::size_t next = 0;
        auto first = Take(ordered.Connect(
            [&]
            {
                trace.at(next++) = 1;
            }));
        auto removed = Take(ordered.Connect(
            []
            {
                throw std::logic_error("disconnected listener");
            }));
        auto third = Take(ordered.Connect(
            [&]
            {
                trace.at(next++) = 3;
            }));
        removed.Disconnect();
        auto fourth = Take(ordered.Connect(
            [&]
            {
                trace.at(next++) = 4;
            }));
        Require(ordered.Broadcast().HasValue() && trace == std::array{1, 3, 4} &&
                    first.IsConnected() && third.IsConnected() && fourth.IsConnected(),
                "Registration order must survive compaction and later connections");
    }

    void VerifyEventRetirement()
    {
        Event<> event;
        const auto captured = std::make_shared<int>(1);
        std::weak_ptr<int> observed = captured;
        auto dependent = std::make_shared<Connection>(Take(event.Connect(
            [hold = captured]
            {
                (void)hold;
            })));
        std::weak_ptr<Connection> dependentLifetime = dependent;
        auto owner = Take(event.Connect(
            [dependency = std::move(dependent)]
            {
                (void)dependency;
            }));
        owner.Disconnect();
        Require(dependentLifetime.expired() && observed.use_count() == 1,
                "Releasing one capture must safely disconnect and retire another listener");

        auto publisher = std::make_unique<Event<>>();
        Connection closes;
        closes = Take(publisher->Connect(
            [&]
            {
                publisher.reset();
                Require(!closes.IsConnected(),
                        "Publisher destruction must invalidate connections immediately");
            }));
        bool subsequent = false;
        auto ignored = Take(publisher->Connect(
            [&]
            {
                subsequent = true;
            }));
        Require(
            publisher->Broadcast().HasValue() && !publisher && !subsequent &&
                !ignored.IsConnected(),
            "Closing the publisher must leave the active callback safe and skip later delivery");

        bool closed = false;
        Connection afterPublisher;
        {
            Event<> dying;
            auto observeClose = std::shared_ptr<int>(new int(0),
                                                     [&](int* value)
                                                     {
                                                         delete value;
                                                         const auto attempted = dying.Broadcast();
                                                         closed = attempted.TryError() &&
                                                                  attempted.TryError()->Code() ==
                                                                      ErrorCode::Conflict;
                                                     });
            afterPublisher = Take(dying.Connect(
                [capture = std::move(observeClose)]
                {
                    (void)capture;
                }));
        }
        Require(closed && !afterPublisher.IsConnected(),
                "Publisher teardown must invalidate tokens before releasing captures");

        Event<> reuse;
        const auto noOp = []
        {
        };
        auto original = Take(reuse.Connect(noOp));
        constexpr auto maximum = (std::numeric_limits<std::uint32_t>::max)();
        EventTestAccess::SetGeneration(reuse, original, maximum - 1);
        auto stale = EventTestAccess::RetainKey(original);
        const auto oldKey = EventTestAccess::Key(original);
        original.Disconnect();
        auto lastGeneration = Take(reuse.Connect(noOp));
        const auto lastKey = EventTestAccess::Key(lastGeneration);
        Require(lastKey.index == oldKey.index && lastKey.generation == maximum &&
                    !stale.IsConnected(),
                "An old token must stay stale through physical slot reuse");
        stale.Disconnect();
        Require(lastGeneration.IsConnected(), "An old token disconnected its replacement");
        lastGeneration.Disconnect();
        auto next = Take(reuse.Connect(noOp));
        Require(EventTestAccess::Key(next).index != oldKey.index,
                "A slot at its final generation must retire permanently");

        Event<> fifo;
        std::array<int, 3> releaseTrace{};
        std::size_t released = 0;
        const auto recordRelease = [&](int marker, Connection* cascade = nullptr)
        {
            return std::shared_ptr<int>(new int(marker),
                                        [&, cascade](int* value)
                                        {
                                            releaseTrace.at(released++) = *value;
                                            delete value;
                                            if (cascade)
                                            {
                                                cascade->Disconnect();
                                            }
                                        });
        };
        Connection firstRetired;
        Connection secondRetired;
        auto driver = Take(fifo.Connect(
            [&]
            {
                firstRetired.Disconnect();
                secondRetired.Disconnect();
                Require(released == 0, "Capture was released inside active delivery");
            }));
        auto cascade = Take(fifo.Connect(
            [keep = recordRelease(3)]
            {
                (void)keep;
            }));
        secondRetired = Take(fifo.Connect(
            [keep = recordRelease(2)]
            {
                (void)keep;
            }));
        firstRetired = Take(fifo.Connect(
            [keep = recordRelease(1, &cascade)]
            {
                (void)keep;
            }));
        Require(fifo.Broadcast().HasValue() && driver.IsConnected() && !cascade.IsConnected() &&
                    releaseTrace == std::array{1, 2, 3},
                "Capture retirement must be FIFO including a reentrant disconnection");
    }

#if defined(NDEBUG)
    void VerifyEventWrongThread()
    {
        Event<> event;
        int calls = 0;
        auto token = Take(event.Connect(
            [&]
            {
                ++calls;
            }));
        bool refused = false;
        std::jthread worker(
            [&]
            {
                const auto called = event.Broadcast();
                const auto connect = event.Connect(
                    []
                    {
                    });
                refused = called.TryError() &&
                          called.TryError()->Code() == ErrorCode::PermissionDenied &&
                          connect.TryError() &&
                          connect.TryError()->Code() == ErrorCode::PermissionDenied &&
                          !token.IsConnected();
                token.Disconnect();
                token = Connection{};
            });
        worker.join();
        Require(refused && calls == 0 && token.IsConnected() && event.Broadcast().HasValue() &&
                    calls == 1,
                "Wrong-thread use must leave the owner thread's listeners intact");
    }
#endif
} // namespace Parity::Testing
