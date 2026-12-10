#include <Parity/Actions/ActionRegistry.h>

#include "Test.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <functional>
#include <future>
#include <iostream>
#include <latch>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        auto* value = result.TryValue();
        Require(value != nullptr, "expected a successful action result");
        return std::move(*value);
    }

    template <typename T> void ExpectError(const Result<T>& result, ErrorCode code)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "unexpected action error");
    }

    template <typename T> Result<T> Read(CommandTicket<T>& ticket)
    {
        auto result = ticket.TakeFuture();
        Require(result.wait_for(5s) == std::future_status::ready, "action result was not ready");
        return result.get();
    }

    Result<void> NoWake()
    {
        return Result<void>::Success();
    }

    Result<int> ReadOne(const InvocationContext&, std::stop_token)
    {
        return Result<int>::Success(1);
    }

    void Lookup()
    {
        for (const std::string_view invalid :
             {"", "open", ".open", "app.", "app..open", "App.open", "app.Open", "9app.open",
              "app.9open", "app._open", "app.open_", "app.open__file", "app_.open", "app.open-file",
              "app. open", "app.\xC3\xA9"})
        {
            ExpectError(ActionId::Parse(invalid), ErrorCode::InvalidArguments);
        }
        ExpectError(ActionId::Parse(std::string_view("app.open\0x", 10)),
                    ErrorCode::InvalidArguments);
        const auto length64 = "a." + std::string(62, 'b');
        auto maximum = Take(ActionId::Parse(length64));
        Require(maximum.Text() == length64, "64-byte ID changed");
        ExpectError(ActionId::Parse(length64 + 'c'), ErrorCode::InvalidArguments);
        static_assert(ActionId::IsQualified("music.set_volume"));
        static_assert(ActionId::IsQualified("engine_2.scene.create_entity"));
        static_assert(!ActionId::IsQualified("music.set__volume"));
        const auto volume = Take(ActionId::Parse("music.set_volume"));
        Require(volume.Text() == "music.set_volume", "accepted action identity changed");

        const auto id = Take(ActionId::Parse("project2.open_file3.document"));
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto other = Take(registry.CreateScope());
        auto dispatcher = Take(CommandDispatcher::Create(NoWake));
        ExpectError(registry.Find<int()>(id), ErrorCode::NotFound);
        ExpectError(ActionRef<int()>{}.Invoke(*dispatcher, {}), ErrorCode::NotFound);
        ExpectError(scope.Register<int()>(id, {}), ErrorCode::InvalidArguments);

        auto copy = id;
        auto moved = std::move(copy);
        Require(moved == id, "copied or moved ID lost its text");
        ExpectError(scope.Register<int()>(copy, ReadOne), ErrorCode::InvalidArguments);

        auto action = Take(scope.Register<int()>(std::move(moved), ReadOne));
        ExpectError(other.Register<int()>(id, ReadOne), ErrorCode::Conflict);
        ExpectError(other.Register<void()>(id,
                                           [](const InvocationContext&, std::stop_token)
                                           {
                                               return NoWake();
                                           }),
                    ErrorCode::Conflict);
        ExpectError(registry.Find<long()>(id), ErrorCode::InvalidArguments);
        ExpectError(registry.Find<int(int)>(id), ErrorCode::InvalidArguments);
        auto found = Take(registry.Find<int()>(id));
        Require(Take(action.Invoke(*dispatcher, {})) == 1 &&
                    Take(found.Invoke(*dispatcher, {})) == 1,
                "typed ID lookup did not find the registered action");

        auto wrongThread =
            std::async(std::launch::async,
                       [found]
                       {
                           auto wrongDispatcher = Take(CommandDispatcher::Create(NoWake));
                           ExpectError(found.Invoke(*wrongDispatcher, {}), ErrorCode::Conflict);
                           ExpectError(found.Submit(*wrongDispatcher, {}), ErrorCode::Conflict);
                       });
        wrongThread.get();

#ifdef NDEBUG
        auto wrongRegistryThread =
            std::async(std::launch::async,
                       [&]
                       {
                           ExpectError(registry.Find<int()>(id), ErrorCode::Conflict);
                           ExpectError(registry.CreateScope(), ErrorCode::Conflict);
                           ExpectError(scope.Register<int()>(id, ReadOne), ErrorCode::Conflict);
                           ExpectError(scope.Close(), ErrorCode::Conflict);
                       });
        wrongRegistryThread.get();
#endif
    }

    struct ThrowingMove
    {
        static inline std::atomic_bool throwOnMove{true};

        ThrowingMove() = default;
        ThrowingMove(ThrowingMove&&)
        {
            if (throwOnMove.load(std::memory_order_relaxed))
            {
                throw std::runtime_error("action argument move");
            }
        }
    };

    void Dispatch()
    {
        using Signature = std::unique_ptr<int>(std::unique_ptr<int>);
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto dispatcher = Take(CommandDispatcher::Create(NoWake));
        const auto id = Take(ActionId::Parse("counter.change"));
        const auto owner = std::this_thread::get_id();
        int validated = 0;
        int executed = 0;
        const auto action = Take(scope.Register<Signature>(
            id,
            [&](const InvocationContext& request, std::stop_token, std::unique_ptr<int> value)
            {
                Require(std::this_thread::get_id() == owner, "handler ran off the owner thread");
                Require(request.principalId == "alice", "handler lost principal");
                ++executed;
                return Result<std::unique_ptr<int>>::Success(std::move(value));
            },
            [&](const InvocationContext& request, const std::unique_ptr<int>& value)
            {
                Require(std::this_thread::get_id() == owner, "validator ran off the owner thread");
                ++validated;
                if (!value)
                {
                    return Result<void>::Failure(
                        {ErrorCode::InvalidArguments, "missing value", "validation"});
                }
                if (request.principalId != "alice")
                {
                    return Result<void>::Failure({ErrorCode::PermissionDenied, {}, {}});
                }
                Require(!request.expectedRevision && request.invocationId == "req.1",
                        "invocation metadata changed");
                Require(request.origin == InvocationOrigin::Human ||
                            request.origin == InvocationOrigin::Agent,
                        "origin was changed");
                return NoWake();
            }));
        InvocationContext context{"req.1", InvocationOrigin::Human, {}, {}, "alice"};
        Require(*Take(action.Invoke(*dispatcher, context, std::make_unique<int>(5))) == 5,
                "direct handler did not return the owned value");
        auto directRejected = action.Invoke(*dispatcher, context, nullptr);
        ExpectError(directRejected, ErrorCode::InvalidArguments);
        std::stop_source directStop;
        Require(directStop.request_stop(), "could not request stop for direct action");
        ExpectError(
            action.Invoke(*dispatcher, context, std::make_unique<int>(8), directStop.get_token()),
            ErrorCode::Cancelled);
        context.origin = InvocationOrigin::Agent;
        auto producer =
            std::async(std::launch::async,
                       [&, action, context]
                       {
                           return action.Submit(*dispatcher, context, std::make_unique<int>(9));
                       });
        auto queued = Take(producer.get());
        auto queuedRejected = Take(action.Submit(*dispatcher, context, nullptr));
        context.principalId.reset();
        auto denied = Take(action.Submit(*dispatcher, context, std::make_unique<int>(7)));
        auto cancelled = Take(action.Submit(*dispatcher, context, std::make_unique<int>(8)));
        Require(cancelled.RequestCancellation(), "could not cancel queued action");
        context.deadline = std::chrono::steady_clock::now() - 1s;
        auto expired = Take(action.Submit(*dispatcher, context, std::make_unique<int>(10)));
        Require(Take(dispatcher->Drain()).processed == 5, "unexpected action drain count");
        Require(*Take(Read(queued)) == 9, "queued handler lost the owned value");
        const auto queuedError = Read(queuedRejected);
        ExpectError(queuedError, ErrorCode::InvalidArguments);
        Require(queuedError.TryError()->Details() == directRejected.TryError()->Details(),
                "queued validation did not preserve error details");
        ExpectError(Read(denied), ErrorCode::PermissionDenied);
        ExpectError(Read(cancelled), ErrorCode::Cancelled);
        ExpectError(Read(expired), ErrorCode::Timeout);
        Require(validated == 5 && executed == 2, "a rejected command reached the handler");

        auto throws =
            Take(scope.Register<int()>(Take(ActionId::Parse("counter.throw")), ReadOne,
                                       [](const InvocationContext&) -> Result<void>
                                       {
                                           throw std::runtime_error("validation callback");
                                       }));
        ExpectError(throws.Invoke(*dispatcher, {}), ErrorCode::InternalError);
        auto thrown = Take(throws.Submit(*dispatcher, {}));
        Require(Take(dispatcher->Drain()).processed == 1, "throwing validator was not drained");
        ExpectError(Read(thrown), ErrorCode::InternalError);

        auto badMove = Take(scope.Register<void(ThrowingMove)>(
            Take(ActionId::Parse("counter.move")),
            [](const InvocationContext&, std::stop_token, ThrowingMove&&)
            {
                return NoWake();
            }));
        ExpectError(badMove.Submit(*dispatcher, {}, ThrowingMove{}), ErrorCode::InternalError);
        Require(Take(dispatcher->Drain()).processed == 0,
                "a failed argument capture reached the queue");
    }

    void CloseWhileProducerWakes()
    {
        std::latch inWake(1);
        std::latch releaseWake(1);
        auto dispatcher = Take(CommandDispatcher::Create(
            [&]
            {
                inWake.count_down();
                releaseWake.wait();
                return NoWake();
            }));
        ActionRegistry registry;
        auto scope = Take(registry.CreateScope());
        auto capture = std::make_shared<int>(1);
        auto observer = std::weak_ptr<int>(capture);
        const auto action = Take(scope.Register<int()>(
            Take(ActionId::Parse("document.save")),
            [value = std::move(capture)](const InvocationContext&, std::stop_token)
            {
                return Result<int>::Success(*value);
            }));
        auto producer = std::async(std::launch::async,
                                   [&, action]
                                   {
                                       return action.Submit(*dispatcher, {});
                                   });
        inWake.wait();
        const bool closed = scope.Close().HasValue();
        const bool released = observer.expired();
        releaseWake.count_down();
        auto ticket = Take(producer.get());
        Require(closed && released, "a submitting worker retained the service callback");
        Require(Take(dispatcher->Drain()).processed == 1, "the revoked command was not drained");
        ExpectError(Read(ticket), ErrorCode::NotFound);
    }

    void Lifetime()
    {
        auto dispatcher = Take(CommandDispatcher::Create(NoWake));
        auto registry = std::make_unique<ActionRegistry>();
        auto scope = Take(registry->CreateScope());
        auto other = Take(registry->CreateScope());
        const auto id = Take(ActionId::Parse("document.save"));
        auto original = Take(scope.Register<int()>(id, ReadOne));
        auto pending = Take(original.Submit(*dispatcher, {}));

        auto movedScope = std::move(scope);
        Require(scope.Close().HasValue(), "moved token could not be closed safely");
        Require(registry->Find<int()>(id).HasValue(), "moved token revoked its registrations");
        Require(movedScope.Close().HasValue(), "could not close the original service");
        ExpectError(movedScope.Register<int()>(id, ReadOne), ErrorCode::Unavailable);
        ExpectError(registry->Find<int()>(id), ErrorCode::NotFound);
        ExpectError(original.Invoke(*dispatcher, {}), ErrorCode::NotFound);

        ActionRegistry separateRegistry;
        auto separateScope = Take(separateRegistry.CreateScope());
        const auto sameId = Take(separateScope.Register<int()>(id, ReadOne));
        auto captured = std::make_shared<int>(2);
        auto observer = std::weak_ptr<int>(captured);
        const auto replacement = Take(other.Register<int()>(
            id,
            [value = std::move(captured)](const InvocationContext&, std::stop_token)
            {
                return Result<int>::Success(*value);
            }));
        Require(Take(dispatcher->Drain()).processed == 1, "old command was not drained");
        ExpectError(Read(pending), ErrorCode::NotFound);
        Require(Take(replacement.Invoke(*dispatcher, {})) == 2 &&
                    Take(sameId.Invoke(*dispatcher, {})) == 1,
                "same IDs did not resolve to their own registry and registration");
        auto late = Take(replacement.Submit(*dispatcher, {}));
        registry.reset();
        Require(observer.expired(), "an outliving scope retained its registry's callable");
        Require(Take(dispatcher->Drain()).processed == 1,
                "destroyed registry command was not drained");
        ExpectError(Read(late), ErrorCode::NotFound);
        Require(other.Close().HasValue(), "an outliving scope could not be closed safely");
        CloseWhileProducerWakes();
    }

    struct OnRelease
    {
        std::function<void()> invoke;

        ~OnRelease()
        {
            invoke();
        }
    };

    void Reentrancy()
    {
        auto dispatcher = Take(CommandDispatcher::Create(NoWake));
        ActionRegistry registry;
        const auto first = Take(ActionId::Parse("group.first"));
        const auto second = Take(ActionId::Parse("group.second"));
        auto closing = Take(registry.CreateScope());
        auto replacementScope = Take(registry.CreateScope());

        const auto sibling = Take(closing.Register<int()>(second, ReadOne));
        bool allRevoked = false;
        bool replaced = false;
        auto probe = std::make_shared<OnRelease>(
            [&]
            {
                const auto missingSibling = sibling.Invoke(*dispatcher, {});
                const auto missingFirst = registry.Find<int()>(first);
                allRevoked = missingSibling.TryError() &&
                             missingSibling.TryError()->Code() == ErrorCode::NotFound &&
                             missingFirst.TryError() &&
                             missingFirst.TryError()->Code() == ErrorCode::NotFound;
                replaced = replacementScope.Register<int()>(second, ReadOne).HasValue();
            });
        auto keep = Take(closing.Register<int()>(
            first,
            [probe = std::move(probe)](const InvocationContext& context, std::stop_token stop)
            {
                return probe ? ReadOne(context, stop) : Result<int>::Success(0);
            }));
        Require(closing.Close().HasValue(), "scope close failed");
        Require(allRevoked && replaced, "a capture destructor saw a partially closed scope");
        ExpectError(keep.Invoke(*dispatcher, {}), ErrorCode::NotFound);

        auto validatorScope = Take(registry.CreateScope());
        int executed = 0;
        auto validation = Take(validatorScope.Register<int()>(
            first,
            [&](const InvocationContext&, std::stop_token)
            {
                ++executed;
                return Result<int>::Success(0);
            },
            [&](const InvocationContext&)
            {
                return validatorScope.Close();
            }));
        ExpectError(validation.Invoke(*dispatcher, {}), ErrorCode::NotFound);
        Require(executed == 0, "action started after its validator revoked the service");

        auto handlerScope = Take(registry.CreateScope());
        auto live = std::make_shared<int>(3);
        auto weak = std::weak_ptr<int>(live);
        auto handler = Take(handlerScope.Register<int()>(
            first,
            [&, capture = std::move(live)](const InvocationContext&, std::stop_token)
            {
                Require(handlerScope.Close().HasValue(),
                        "running handler could not close its scope");
                Require(!weak.expired(), "scope close released the running handler early");
                return Result<int>::Success(*capture);
            }));
        Require(Take(handler.Invoke(*dispatcher, {})) == 3 && weak.expired(),
                "running handler did not complete before its capture was released");
        ExpectError(handler.Invoke(*dispatcher, {}), ErrorCode::NotFound);

        auto dropping = std::make_unique<ActionRegistry>();
        auto droppingScope = Take(dropping->CreateScope());
        bool shutdownRegistrationRejected = false;
        auto shutdownProbe = std::make_shared<OnRelease>(
            [&]
            {
                const auto outcome = droppingScope.Register<int()>(second, ReadOne);
                shutdownRegistrationRejected =
                    outcome.TryError() && outcome.TryError()->Code() == ErrorCode::Unavailable;
            });
        Require(droppingScope
                    .Register<int()>(second,
                                     [probe = std::move(shutdownProbe)](
                                         const InvocationContext& context, std::stop_token stop)
                                     {
                                         return probe ? ReadOne(context, stop)
                                                      : Result<int>::Success(0);
                                     })
                    .HasValue(),
                "could not register shutdown probe");
        auto afterRegistryExit = Take(droppingScope.Register<int()>(first, ReadOne,
                                                                    [&](const InvocationContext&)
                                                                    {
                                                                        dropping.reset();
                                                                        return NoWake();
                                                                    }));
        ExpectError(afterRegistryExit.Invoke(*dispatcher, {}), ErrorCode::NotFound);
        Require(shutdownRegistrationRejected, "registry shutdown allowed reentrant registration");
        Require(droppingScope.Close().HasValue(),
                "scope failed to close after registry exit during validation");
    }
} // namespace

int main(int argc, char** argv)
{
    if (argc != 2)
    {
        return EXIT_FAILURE;
    }
    const std::array<std::pair<std::string_view, void (*)()>, 4> tests{
        {{"lookup", Lookup},
         {"dispatch", Dispatch},
         {"lifetime", Lifetime},
         {"reentrancy", Reentrancy}}};
    try
    {
        for (const auto& [name, test] : tests)
        {
            if (name == argv[1])
            {
                test();
                return EXIT_SUCCESS;
            }
        }
    }
    catch (const Testing::CheckFailure& failure)
    {
        const auto location = failure.Location();
        std::cerr << location.file_name() << ':' << location.line() << ": " << failure.what()
                  << '\n';
    }
    catch (const std::exception& failure)
    {
        std::cerr << failure.what() << '\n';
    }
    return EXIT_FAILURE;
}
