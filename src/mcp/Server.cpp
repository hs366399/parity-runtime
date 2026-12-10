#include <Parity/Mcp/Protocol.h>
#include <Parity/Mcp/Server.h>

#include "Rpc.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>

namespace Parity::Mcp
{
    namespace
    {
        using Wire::Json;
        using Wire::Reply;
        using Wire::Request;
        using Clock = std::chrono::steady_clock;
        using Response = Result<Reply>;
        constexpr auto RequestTimeout = std::chrono::seconds(2);

        Reply Denied(const Json& id)
        {
            return Wire::Error(id, -32602, "Unknown or unauthorized tool");
        }

        bool ContainsPath(const ActionTypeSchema& schema) noexcept
        {
            return schema.kind == ActionValueKind::Path ||
                   std::ranges::any_of(schema.children, ContainsPath);
        }

        bool AllowsTool(const ActionDescriptor& descriptor) noexcept
        {
            const auto pathArgument = [](const ActionArgumentSchema& argument)
            {
                return argument.kind == ActionValueKind::Path ||
                       (argument.typeDetails && ContainsPath(*argument.typeDetails));
            };
            return descriptor.semantics.kind != ActionSemanticKind::FileOpen &&
                   descriptor.result != ActionValueKind::Path &&
                   (!descriptor.resultDetails || !ContainsPath(*descriptor.resultDetails)) &&
                   std::ranges::none_of(descriptor.arguments, pathArgument);
        }

        Reply WorkError(const Json& id, bool toolCall, const Error& error)
        {
            return toolCall ? Wire::ToolError(id, error)
                            : Wire::Error(id, -32603, "Tool catalog request did not complete");
        }

        struct Owner
        {
            ActionRuntime& runtime;
            ActionPrincipal principal;
            struct Cursor
            {
                std::string token;
                std::string after;
                std::uint64_t revision = 0;
            };
            std::array<Cursor, 16> cursors{};
            std::uint64_t nextCursor = 1;
        };

        Reply List(Owner& owner, const InvocationContext& context, const Request& request,
                   std::stop_token stop)
        {
            auto& catalog = owner.runtime.Registry();
            const auto revision = catalog.CatalogRevision();
            std::string after;
            if (request.params.contains("cursor"))
            {
                const auto& token = request.params["cursor"].get_ref<const std::string&>();
                const auto cursor = std::ranges::find(owner.cursors, token, &Owner::Cursor::token);
                if (token.empty() || cursor == owner.cursors.end() || cursor->revision != revision)
                {
                    return Wire::Error(request.id, -32602, "Invalid or stale cursor");
                }
                after = cursor->after;
            }
            auto tools = Json::array();
            std::vector<ActionDescriptor> selected;
            std::optional<ActionQueryCursor> scan;
            constexpr std::size_t pageLimit = 32;
            selected.reserve(pageLimit + 1);
            do
            {
                const auto page = catalog.Query({{}, {}, ActionQuery::MaximumLimit}, scan);
                if (!page)
                {
                    return Wire::Error(request.id, -32603, "Tool catalog changed");
                }
                for (const auto& action : page->actions)
                {
                    if (stop.stop_requested() || Clock::now() >= *context.deadline)
                    {
                        return Wire::Error(request.id, -32603, "Tool catalog deadline exceeded");
                    }
                    if (action.id.Text() > after && AllowsTool(action) &&
                        catalog.IsDiscoverable(action.id, context))
                    {
                        selected.push_back(action);
                        if (selected.size() > pageLimit)
                        {
                            break;
                        }
                    }
                }
                scan = page->next;
            } while (scan && selected.size() <= pageLimit);
            if (catalog.CatalogRevision() != revision)
            {
                return Wire::Error(request.id, -32603, "Tool catalog changed");
            }

            std::string last;
            std::size_t encoded = 0;
            bool more = false;
            for (const auto& action : selected)
            {
                if (!catalog.IsDiscoverable(action.id, context, false))
                {
                    return Wire::Error(request.id, -32603, "Tool permissions changed");
                }
                auto description = Wire::Describe(action);
                const auto bytes = description.dump().size();
                // Leave enough room for the cursor, response wrapper and worst-case escaped ID.
                if (tools.size() == pageLimit ||
                    bytes + encoded + 1024 > LoopbackHttp::MaxBodyBytes)
                {
                    if (tools.empty())
                    {
                        return Wire::Error(request.id, -32603,
                                           "Tool schema exceeds response budget");
                    }
                    more = true;
                    break;
                }
                encoded += bytes + 1;
                last = action.id.Text();
                tools.push_back(std::move(description));
            }
            Json result = {{"tools", std::move(tools)}};
            if (more)
            {
                if (owner.nextCursor == 0)
                {
                    return Wire::Error(request.id, -32603, "Cursor identity exhausted");
                }
                const auto sequence = owner.nextCursor++;
                auto token = "p" + std::to_string(sequence);
                owner.cursors[(sequence - 1) % owner.cursors.size()] = {token, std::move(last),
                                                                        revision};
                result["nextCursor"] = std::move(token);
            }
            return Wire::Success(request.id, std::move(result));
        }

        struct Running
        {
            struct Cancel
            {
                ActionRuntimeTicket* ticket;
                void operator()() const noexcept
                {
                    (void)ticket->RequestCancellation();
                }
            };

            Running(ActionRuntimeTicket pending, std::stop_token stop) noexcept
                : ticket(std::move(pending)), result(ticket.TakeFuture()),
                  cancel(stop, Cancel{&ticket})
            {
            }

            ActionRuntimeTicket ticket;
            std::future<InvocationReplay> result;
            std::stop_callback<Cancel> cancel;
        };

        struct Call
        {
            explicit Call(std::string requestKey, Clock::time_point socketDeadline)
                : key(std::move(requestKey)),
                  deadline((std::min)(socketDeadline, Clock::now() + RequestTimeout))
            {
            }
            const std::string key;
            const Clock::time_point deadline;
            std::stop_source stop;
            std::mutex mutex;
            std::condition_variable changed;
            std::optional<Reply> reply;
            std::optional<Running> running;
            bool closing = false;

            void Signal()
            {
                // Serialize wake with the wait predicate's observation of the future or stop
                // source.
                std::lock_guard lock(mutex);
                changed.notify_one();
            }

            void Cancel()
            {
                (void)stop.request_stop();
                Signal();
            }

            void Publish(Reply response)
            {
                std::lock_guard lock(mutex);
                reply.emplace(std::move(response));
                changed.notify_one();
            }

            Reply Wait(const Json& id, bool toolCall)
            {
                using namespace std::chrono_literals;
                std::unique_lock lock(mutex);
                const auto ready = [&]
                {
                    return reply ||
                           (running && running->result.wait_for(0s) == std::future_status::ready);
                };
                if (!changed.wait_until(lock, deadline,
                                        [&]
                                        {
                                            return closing || stop.stop_requested() || ready();
                                        }))
                {
                    lock.unlock();
                    Cancel();
                    return WorkError(id, toolCall, Error::Builtin(ErrorCode::Timeout));
                }
                if (closing)
                {
                    return {503, {}};
                }
                if (stop.stop_requested())
                {
                    return {204, {}};
                }
                if (reply)
                {
                    return std::move(*reply);
                }
                auto outcome = running->result.get();
                lock.unlock();
                return ReplyFor(id, outcome);
            }

            static Reply ReplyFor(const Json& id, const InvocationReplay& outcome)
            {
                const auto result = ReadActionInvocation(outcome);
                return result ? Wire::ToolResult(id, result.Value())
                              : Wire::ToolError(id, result.GetError());
            }
        };

        std::string InvocationId()
        {
            static std::atomic<std::uint64_t> next = 1;
            auto sequence = next.load(std::memory_order_relaxed);
            while (sequence != 0 &&
                   !next.compare_exchange_weak(sequence, sequence + 1, std::memory_order_relaxed))
            {
            }
            return sequence == 0 ? std::string{} : "mcp." + std::to_string(sequence);
        }

        Result<void> Process(const std::shared_ptr<Call>& call, const std::weak_ptr<Owner>& owner,
                             Request& request, InvocationContext context)
        {
            const auto session = owner.lock();
            if (!session || call->stop.stop_requested())
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::Cancelled));
            }
            context.principal = session->principal;
            if (request.method == "tools/list")
            {
                call->Publish(List(*session, context, request, call->stop.get_token()));
                return Result<void>::Success();
            }

            const auto id = ActionId::Parse(request.params["name"].get_ref<const std::string&>());
            if (!id)
            {
                call->Publish(Denied(request.id));
                return Result<void>::Success();
            }
            auto arguments = ActionValue::Record{};
            if (const auto entry = request.params.find("arguments"); entry != request.params.end())
            {
                arguments = std::get<ActionValue::Record>(Wire::ReadValue(*entry).data);
            }
            if (call->stop.stop_requested())
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::Cancelled));
            }
            if (Clock::now() >= *context.deadline)
            {
                return Result<void>::Failure(Error::Builtin(ErrorCode::Timeout));
            }
            auto submitted = session->runtime.SubmitFiltered(
                id.Value(), std::move(context), std::move(arguments),
                [weak = std::weak_ptr<Call>(call)]
                {
                    if (const auto waiting = weak.lock())
                    {
                        waiting->Signal();
                    }
                },
                AllowsTool);
            if (const auto* error = submitted.TryError())
            {
                call->Publish(error->Code() == ErrorCode::NotFound ||
                                      error->Code() == ErrorCode::PermissionDenied
                                  ? Denied(request.id)
                                  : Wire::ToolError(request.id, *error));
            }
            else if (auto* pending = std::get_if<ActionRuntimeTicket>(submitted.TryValue()))
            {
                std::lock_guard lock(call->mutex);
                call->running.emplace(std::move(*pending), call->stop.get_token());
                call->changed.notify_one();
            }
            else
            {
                call->Publish(
                    Call::ReplyFor(request.id, std::get<InvocationReplay>(submitted.Value())));
            }
            return Result<void>::Success();
        }

        class Bridge final
        {
        public:
            Bridge(CommandDispatcher& dispatcher, std::weak_ptr<Owner> owner)
                : dispatcher_(dispatcher), owner_(std::move(owner))
            {
            }

            Response Handle(const LoopbackHttp::PostRequest& post)
            {
                if (post.protocolVersionCount > 1 ||
                    (post.protocolVersionCount == 1 && post.protocolVersion != ProtocolVersion))
                {
                    return Response::Success(Reply{400, {}});
                }
                if (post.protocolVersionCount == 0)
                {
                    std::lock_guard lock(mutex_);
                    if (phase_ == Phase::Ready)
                    {
                        return Response::Success(Reply{400, {}});
                    }
                }
                auto parsed = Wire::Parse(post.body);
                if (auto* error = std::get_if<Reply>(&parsed))
                {
                    return Response::Success(std::move(*error));
                }
                auto request = std::get<Request>(std::move(parsed));
                return Response::Success(
                    Route(std::move(request), post.protocolVersionCount == 1, post.deadline));
            }

            void Close()
            {
                decltype(calls_) active;
                {
                    std::lock_guard lock(mutex_);
                    closed_ = true;
                    active.swap(calls_);
                }
                for (const auto& call : active)
                {
                    if (call)
                    {
                        {
                            std::lock_guard lock(call->mutex);
                            call->closing = true;
                            call->changed.notify_one();
                        }
                        call->Cancel();
                    }
                }
            }

        private:
            enum class Phase
            {
                Fresh,
                Initializing,
                Ready
            };

            Reply Route(Request request, bool versioned, Clock::time_point deadline)
            {
                const auto& method = request.method;
                const bool notification = request.id.is_null();
                if (method == "initialize" && !notification)
                {
                    return Initialize(request);
                }
                if (!versioned && method != "ping")
                {
                    return {400, {}};
                }
                if (!request.params.is_object())
                {
                    return notification ? Reply{400, {}}
                                        : Wire::Error(request.id, -32602, "Invalid params");
                }
                if (method == "ping" && !notification)
                {
                    std::lock_guard lock(mutex_);
                    return !versioned && phase_ != Phase::Fresh
                               ? Reply{400, {}}
                               : Wire::Success(request.id, Json::object());
                }
                if (notification)
                {
                    return Notify(request);
                }
                {
                    std::lock_guard lock(mutex_);
                    if (closed_)
                    {
                        return {503, {}};
                    }
                    if (phase_ != Phase::Ready)
                    {
                        return Wire::Error(request.id, -32600, "Initialization required");
                    }
                }
                if (method == "tools/list")
                {
                    if (request.params.contains("cursor") &&
                        (!request.params["cursor"].is_string() ||
                         request.params["cursor"].get_ref<const std::string&>().size() > 32))
                    {
                        return Wire::Error(request.id, -32602, "Invalid cursor");
                    }
                }
                else if (method == "tools/call")
                {
                    if (request.params.contains("task"))
                    {
                        return Wire::Error(request.id, -32601,
                                           "Task-augmented calls are unavailable");
                    }
                    if (!request.params.contains("name") || !request.params["name"].is_string() ||
                        (request.params.contains("arguments") &&
                         !request.params["arguments"].is_object()))
                    {
                        return Wire::Error(request.id, -32602, "Invalid tool call");
                    }
                }
                else
                {
                    return Wire::Error(request.id, -32601, "Method not found");
                }
                return Dispatch(std::move(request), deadline);
            }

            Reply Initialize(const Request& request)
            {
                const auto& params = request.params;
                if (!params.is_object() || !params.contains("protocolVersion") ||
                    !params["protocolVersion"].is_string() || !params.contains("capabilities") ||
                    !params["capabilities"].is_object() || !params.contains("clientInfo") ||
                    !params["clientInfo"].is_object())
                {
                    return Wire::Error(request.id, -32602, "Invalid initialization params");
                }
                const auto& client = params["clientInfo"];
                if (!client.contains("name") || !client["name"].is_string() ||
                    !client.contains("version") || !client["version"].is_string())
                {
                    return Wire::Error(request.id, -32602, "Invalid client information");
                }
                std::lock_guard lock(mutex_);
                if (closed_)
                {
                    return {503, {}};
                }
                if (phase_ == Phase::Ready)
                {
                    return Wire::Error(request.id, -32600, "Already initialized");
                }
                phase_ = Phase::Initializing;
                return Wire::Success(request.id,
                                     {{"protocolVersion", ProtocolVersion},
                                      {"capabilities", {{"tools", Json::object()}}},
                                      {"serverInfo", {{"name", "Parity"}, {"version", "0.1"}}}});
            }

            Reply Notify(const Request& request)
            {
                std::shared_ptr<Call> cancelled;
                {
                    std::lock_guard lock(mutex_);
                    if (closed_)
                    {
                        return {503, {}};
                    }
                    if (request.method == "notifications/initialized")
                    {
                        if (phase_ == Phase::Fresh)
                        {
                            return {400, {}};
                        }
                        phase_ = Phase::Ready;
                    }
                    else if (request.method == "notifications/cancelled")
                    {
                        if (phase_ != Phase::Ready || !request.params.contains("requestId") ||
                            !Wire::ValidId(request.params["requestId"]) ||
                            (request.params.contains("reason") &&
                             !request.params["reason"].is_string()))
                        {
                            return {400, {}};
                        }
                        const auto key = request.params["requestId"].dump();
                        for (const auto& call : calls_)
                        {
                            if (call && call->key == key)
                            {
                                cancelled = call;
                                break;
                            }
                        }
                    }
                }
                if (cancelled)
                {
                    cancelled->Cancel();
                }
                return {202, {}};
            }

            Reply Dispatch(Request request, Clock::time_point socketDeadline)
            {
                const auto id = request.id;
                const bool toolCall = request.method == "tools/call";
                const auto call = std::make_shared<Call>(id.dump(), socketDeadline);
                {
                    std::lock_guard lock(mutex_);
                    if (closed_)
                    {
                        return {503, {}};
                    }
                    const auto duplicate =
                        std::find_if(calls_.begin(), calls_.end(),
                                     [&](const auto& active)
                                     {
                                         return active && active->key == call->key;
                                     });
                    if (duplicate != calls_.end())
                    {
                        return Wire::Error(id, -32600, "Request ID already active");
                    }
                    const auto free = std::find(calls_.begin(), calls_.end(), nullptr);
                    if (free == calls_.end())
                    {
                        return Wire::Error(id, -32603, "Request capacity reached");
                    }
                    *free = call;
                }

                struct RemoveCall
                {
                    Bridge& bridge;
                    const std::shared_ptr<Call>& call;
                    ~RemoveCall()
                    {
                        std::lock_guard lock(bridge.mutex_);
                        for (auto& active : bridge.calls_)
                        {
                            if (active == call)
                            {
                                active.reset();
                                break;
                            }
                        }
                    }
                } remove{*this, call};

                InvocationContext context;
                context.invocationId = InvocationId();
                context.origin = InvocationOrigin::Agent;
                context.deadline = call->deadline;
                if (context.invocationId.empty())
                {
                    return Wire::Error(id, -32603, "Invocation identity exhausted");
                }
                const auto queued = dispatcher_.SubmitWithCompletion<void>(
                    std::move(context),
                    [call, owner = owner_, request = std::move(request)](
                        const InvocationContext& context, std::stop_token) mutable
                    {
                        return Process(call, owner, request, context);
                    },
                    [call, id, toolCall](CommandOutcome<void>& completion)
                    {
                        if (const auto* error = completion.View().TryError())
                        {
                            call->Publish(WorkError(id, toolCall, *error));
                        }
                    });
                if (!queued)
                {
                    return WorkError(id, toolCall, queued.GetError());
                }
                return call->Wait(id, toolCall);
            }

            CommandDispatcher& dispatcher_;
            const std::weak_ptr<Owner> owner_;
            std::mutex mutex_;
            Phase phase_ = Phase::Fresh;
            // Keep a fourth HTTP worker free to deliver cancellation notifications.
            std::array<std::shared_ptr<Call>, 3> calls_;
            bool closed_ = false;
        };
    } // namespace

    struct Server::Impl
    {
        std::shared_ptr<Owner> owner;
        std::shared_ptr<Bridge> bridge;
        std::unique_ptr<LoopbackHttp> http;
        const std::thread::id thread = std::this_thread::get_id();
    };

    Server::Server(std::unique_ptr<Impl> impl) noexcept : impl_(std::move(impl))
    {
    }
    Server::~Server()
    {
        Stop();
    }

    Result<std::unique_ptr<Server>> Server::Start(std::uint16_t port, std::string_view bearerToken,
                                                  CommandDispatcher& dispatcher,
                                                  ActionRuntime& runtime, ActionPrincipal principal)
    {
        using StartResult = Result<std::unique_ptr<Server>>;
        return Detail::GuardResult(
            [&]() -> StartResult
            {
                const auto* authority = runtime.Registry().Authority();
                if (!runtime.UsesDispatcher(dispatcher) || !authority ||
                    authority->VerifiedId(principal).empty())
                {
                    return StartResult::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                }
                auto impl = std::make_unique<Impl>();
                impl->owner = std::make_shared<Owner>(Owner{runtime, std::move(principal)});
                impl->bridge = std::make_shared<Bridge>(dispatcher, impl->owner);
                auto started = LoopbackHttp::StartProtocol(
                    port, bearerToken,
                    [bridge = impl->bridge](const LoopbackHttp::PostRequest& post)
                    {
                        return bridge->Handle(post);
                    });
                if (const auto* error = started.TryError())
                {
                    return StartResult::Failure(*error);
                }
                impl->http = std::move(started).TakeValue();
                return StartResult::Success(std::unique_ptr<Server>(new Server(std::move(impl))));
            });
    }

    std::uint16_t Server::Port() const noexcept
    {
        return impl_->http->Port();
    }

    void Server::Stop() noexcept
    {
        PARITY_ASSERT(std::this_thread::get_id() == impl_->thread);
        if (std::this_thread::get_id() == impl_->thread && impl_->owner)
        {
            impl_->owner.reset();
            impl_->bridge->Close();
            impl_->http->Stop();
        }
    }
} // namespace Parity::Mcp
