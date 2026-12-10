#include <Parity/Core/Event.h>

#include "DelegateEventTests.h"
#include "Test.h"
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

namespace Parity::Testing
{
    namespace
    {
        struct Trace
        {
            int calls = 0;
            int lastValue = 0;
            int released = 0;
            bool pendingInCallback = false;
        };

        struct ThrowingPayload
        {
            explicit ThrowingPayload(int& copies) : copies(copies)
            {
            }

            ThrowingPayload(const ThrowingPayload& other) : copies(other.copies)
            {
                ++copies;
                throw std::bad_alloc();
            }

            ThrowingPayload(ThrowingPayload&&) noexcept = default;
            int& copies;
        };

        class Receiver final : public Object
        {
        public:
            Receiver(ObjectManager& manager, Trace& trace) : manager_(manager), trace_(trace)
            {
            }

            ~Receiver() override
            {
                ++trace_.released;
            }

            void Observe(const int& value)
            {
                ++trace_.calls;
                trace_.lastValue = value;
            }

            void ObservePayload(const ThrowingPayload&)
            {
                ++trace_.calls;
            }

            void DestroySelf()
            {
                Require(manager_.RequestDestroy(ref).HasValue(),
                        "Managed self-destruction was rejected");
                trace_.pendingInCallback = !manager_.Resolve(ref);
                ++trace_.calls;
            }

            void FailAfterDestroy()
            {
                DestroySelf();
                throw std::runtime_error("managed listener failed");
            }

            ObjectRef<Receiver> ref;
            Event<> published;

        private:
            ObjectManager& manager_;
            Trace& trace_;
        };

        class DuringCreation final : public Object
        {
        public:
            DuringCreation(Event<>& event, bool& refused) : event_(event), refused_(refused)
            {
            }

        private:
            void OnCreated() noexcept override
            {
                const auto result = event_.Broadcast();
                refused_ = result.TryError() && result.TryError()->Code() == ErrorCode::Conflict;
            }

            Event<>& event_;
            bool& refused_;
        };

        ObjectRef<Receiver> MakeReceiver(ObjectManager& manager, Trace& trace)
        {
            const auto made = manager.CreateRoot<Receiver>(manager, trace);
            Require(made.HasValue(), "Could not create managed test receiver");
            const auto ref = *made.TryValue();
            auto* receiver = manager.Resolve(ref);
            Require(receiver != nullptr, "New receiver must resolve");
            receiver->ref = ref;
            return ref;
        }

        Connection TakeConnection(Result<Connection> connected)
        {
            Require(connected.HasValue(), "Expected a managed listener connection");
            return std::move(*connected.TryValue());
        }

        template <typename T> bool HasError(const Result<T>& result, ErrorCode code)
        {
            return result.TryError() && result.TryError()->Code() == code;
        }
    } // namespace

    void VerifyManagedEventLifetime()
    {
        TypeRegistry types;
        Require(types.Register<Receiver>("parity.test.receiver").HasValue(),
                "Receiver type registration failed");
        Trace trace;
        Trace unrelatedTrace;
        Event<int> event;
        Connection expiredManager;
        {
            ObjectManager manager(types);
            ObjectManager unrelated(types);
            const auto first = MakeReceiver(manager, trace);
            const auto unrelatedRef = MakeReceiver(unrelated, unrelatedTrace);
            Require(first.GetHandle() == unrelatedRef.GetHandle(),
                    "Foreign managers should exercise identical handle bits");
            Require(HasError(event.ConnectManaged(unrelated, first, &Receiver::Observe),
                             ErrorCode::NotFound),
                    "A matching handle from another manager cannot subscribe");
            decltype(&Receiver::Observe) nullMethod = nullptr;
            Require(HasError(event.ConnectManaged(manager, first, nullMethod),
                             ErrorCode::InvalidArguments),
                    "A null managed method cannot subscribe");

            bool refused = false;
            std::jthread worker(
                [&]
                {
                    Event<int> foreignThread;
                    refused =
                        HasError(foreignThread.ConnectManaged(manager, first, &Receiver::Observe),
                                 ErrorCode::PermissionDenied);
                });
            worker.join();
            Require(refused, "A managed event and its target manager must share the owner thread");

            auto initial = TakeConnection(event.ConnectManaged(manager, first, &Receiver::Observe));
            Require(event.Broadcast(5).HasValue() && trace.calls == 1 && trace.lastValue == 5,
                    "Active managed member must receive the broadcast");
            Require(manager.RequestDestroy(first).HasValue() &&
                        manager.FlushPendingDestruction().HasValue(),
                    "Could not retire the initial receiver");
            const auto replacement = MakeReceiver(manager, trace);
            Require(first.GetHandle().index == replacement.GetHandle().index &&
                        first.GetHandle().generation != replacement.GetHandle().generation,
                    "Expected the same slot with a different generation");
            Require(event.Broadcast(7).HasValue() && !initial.IsConnected() && trace.calls == 1,
                    "Stale connections must skip and disconnect without invoking a replacement");
            expiredManager =
                TakeConnection(event.ConnectManaged(manager, replacement, &Receiver::Observe));
        }

        Require(expiredManager.IsConnected(), "A managed subscription should retire on delivery");
        Require(event.Broadcast(8).HasValue() && !expiredManager.IsConnected() &&
                    trace.calls == 1 && trace.released == 2 && unrelatedTrace.calls == 0,
                "Delivery after manager teardown must retire without dereferencing it");
    }

    void VerifyManagedEventDispatch()
    {
        TypeRegistry types;
        Require(types.Register<Receiver>("parity.test.receiver").HasValue(),
                "Receiver type registration failed");
        Trace trace;
        ObjectManager manager(types);

        Event<> event;
        const auto first = MakeReceiver(manager, trace);
        auto destroysSelf =
            TakeConnection(event.ConnectManaged(manager, first, &Receiver::DestroySelf));
        int laterCalls = 0;
        auto observer = TakeConnection(event.Connect(
            [&]
            {
                Require(!manager.Resolve(first) && trace.released == 0,
                        "An outer manager scope must defer release through later listeners");
                ++laterCalls;
            }));
        Require(manager.RunInDispatch(
                           [&]
                           {
                               return event.Broadcast();
                           })
                        .HasValue() &&
                    trace.pendingInCallback && laterCalls == 1 && trace.released == 1 &&
                    observer.IsConnected() && destroysSelf.IsConnected(),
                "The active borrow must survive its call and release at the outer safe point");

        Event<> failing;
        const auto second = MakeReceiver(manager, trace);
        auto throwing =
            TakeConnection(failing.ConnectManaged(manager, second, &Receiver::FailAfterDestroy));
        auto later = TakeConnection(failing.Connect(
            [&]
            {
                ++laterCalls;
            }));
        Require(HasError(failing.Broadcast(), ErrorCode::InternalError) && laterCalls == 1 &&
                    trace.released == 2 && !manager.Resolve(second),
                "A managed failure must flush its guard and stop delivery");
        Require(failing.Broadcast().HasValue() && !throwing.IsConnected() && later.IsConnected() &&
                    laterCalls == 2,
                "The next broadcast must skip the destroyed receiver");

        const auto publisherRef = MakeReceiver(manager, trace);
        auto& published = manager.Resolve(publisherRef)->published;
        auto publisher =
            TakeConnection(published.ConnectManaged(manager, publisherRef, &Receiver::DestroySelf));
        auto skipped = TakeConnection(published.Connect(
            [&]
            {
                ++laterCalls;
            }));
        const auto closedDuringDelivery = published.Broadcast();
        Require(closedDuringDelivery.HasValue() && !publisher.IsConnected() &&
                    !skipped.IsConnected() && trace.released == 3 && laterCalls == 2,
                "Manager cleanup may destroy the publisher after the managed callback returns");

        Event<ThrowingPayload> payloads;
        const auto pending = MakeReceiver(manager, trace);
        auto skipsCopy =
            TakeConnection(payloads.ConnectManaged(manager, pending, &Receiver::ObservePayload));
        Require(manager.RequestDestroy(pending).HasValue(), "Could not enqueue pending receiver");
        int copies = 0;
        Require(payloads.Broadcast(ThrowingPayload(copies)).HasValue() && copies == 0 &&
                    !skipsCopy.IsConnected() && trace.released == 3,
                "A pending target must retire before argument copies or a manager safe point");
        Require(manager.FlushPendingDestruction().HasValue() && trace.released == 4,
                "The owner must still be able to flush the pending receiver");

        Event<ThrowingPayload> ordinary;
        bool copiedCallback = false;
        auto copiesValue = TakeConnection(ordinary.Connect(
            [&](const ThrowingPayload&)
            {
                copiedCallback = true;
            }));
        Require(HasError(ordinary.Broadcast(ThrowingPayload(copies)), ErrorCode::Unavailable) &&
                    copies == 1 && copiesValue.IsConnected() && !copiedCallback,
                "A throwing per-listener argument copy must return a dispatch error");

        Event<> guarded;
        bool refused = false;
        Require(types.Register<DuringCreation>("parity.test.during_creation").HasValue(),
                "Could not register the lifecycle probe");
        const auto guardedRef = MakeReceiver(manager, trace);
        auto blocked =
            TakeConnection(guarded.ConnectManaged(manager, guardedRef, &Receiver::DestroySelf));
        Require(
            manager.CreateRoot<DuringCreation>(guarded, refused).HasValue() && refused &&
                blocked.IsConnected() && manager.Resolve(guardedRef) && trace.released == 4,
            "Lifecycle mutation must preserve Conflict without calling or retiring a live target");

        Event<int> gated;
        const auto gatedRef = MakeReceiver(manager, trace);
        const auto calls = trace.calls;
        bool skippedGate = true;
        auto token = TakeConnection(
            gated.ConnectManaged(manager, gatedRef, &Receiver::Observe,
                                 [&]() noexcept
                                 {
                                     if (skippedGate)
                                     {
                                         return false;
                                     }
                                     return manager.RequestDestroy(gatedRef).HasValue() &&
                                            manager.FlushPendingDestruction().HasValue();
                                 }));
        Require(gated.Broadcast(1).HasValue() && token.IsConnected() && trace.calls == calls,
                "An inactive gate must skip delivery without retiring the listener");
        skippedGate = false;
        Require(gated.Broadcast(1).HasValue() && !token.IsConnected() &&
                    !manager.Resolve(gatedRef) && trace.calls == calls,
                "Managed delivery must revalidate a receiver retired while evaluating the gate");
    }
} // namespace Parity::Testing
