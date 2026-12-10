#include <Parity/Mcp/ManagedServer.h>
#include <Parity/Mcp/Server.h>

#include "../application/ManagedActions.h"
#include <algorithm>
#include <array>
#include <utility>

namespace Parity::Mcp
{
    namespace
    {
        class ManagedServerService final : public AppService
        {
        public:
            ManagedServerService(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                                 ManagedServerOptions options)
                : runtime_(runtime), dispatcher_(dispatcher),
                  principal_(std::move(options.principal)), onReady_(std::move(options.onReady)),
                  port_(options.port)
            {
                std::ranges::copy(options.bearerToken, bearer_.begin());
            }

            ~ManagedServerService() override
            {
                ClearBearer();
            }

            Result<void> Start(AppContext&) override
            {
                auto server = Server::Start(port_, {bearer_.data(), bearer_.size()}, dispatcher_,
                                            runtime_, std::move(principal_));
                ClearBearer();
                if (!server)
                {
                    return Result<void>::Failure(server.GetError());
                }
                auto onReady = std::exchange(onReady_, {});
                if (onReady)
                {
                    auto ready = onReady((*server)->Port());
                    if (!ready)
                    {
                        return ready;
                    }
                }
                server_ = std::move(server).TakeValue();
                return Result<void>::Success();
            }

            void Stop() noexcept override
            {
                server_.reset();
            }

        private:
            void ClearBearer() noexcept
            {
                volatile char* bytes = bearer_.data();
                for (std::size_t i = 0; i < bearer_.size(); ++i)
                {
                    bytes[i] = '\0';
                }
            }

            ActionRuntime& runtime_;
            CommandDispatcher& dispatcher_;
            ActionPrincipal principal_;
            Delegate<Result<void>(std::uint16_t)> onReady_;
            std::uint16_t port_;
            std::array<char, LoopbackHttp::TokenTextBytes> bearer_{};
            std::unique_ptr<Server> server_;
        };
    } // namespace

    Result<void> EnableManagedServer(ManagedAppContext& context, ManagedServerOptions options)
    {
        auto* runtime = context.Actions();
        auto* dispatcher = context.Commands();
        if (!runtime || !dispatcher)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
        }
        if (options.bearerToken.size() != LoopbackHttp::TokenTextBytes ||
            runtime->Registry().Authority()->VerifiedId(options.principal).empty())
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
        }
        return Parity::Detail::GuardResult(
            [&]
            {
                return Parity::Detail::ManagedActions::AttachService(
                    context, std::make_unique<ManagedServerService>(*runtime, *dispatcher,
                                                                    std::move(options)));
            });
    }
} // namespace Parity::Mcp
