#include <Parity/Application/ManagedApplication.h>
#include <Parity/Cli/Entry.h>

#include "CounterActions.h"
#include <memory>

#if defined(PARITY_COUNTER_MANAGED_MCP)
#include <Parity/Mcp/ManagedServer.h>

#include <array>
#include <charconv>
#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdlib>
#endif
#endif

namespace Parity
{
    namespace
    {
        class CounterCli final : public ManagedApplicationModule
        {
        public:
            CounterCli() : ManagedApplicationModule({ActionPolicy{}, std::nullopt})
            {
            }

        private:
            Result<void> ComposeManaged(ManagedAppContext& context) override
            {
                auto bound =
                    context.BindActions(counter_, Examples::CounterActionDetails::bindings);
                const auto args = context.App().GetArguments();
                if (bound && !args.empty() && args.front() == "--mcp")
                {
#if defined(PARITY_COUNTER_MANAGED_MCP)
                    return EnableMcp(context, args.subspan(1));
#else
                    return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
#endif
                }
                return bound;
            }

#if defined(PARITY_COUNTER_MANAGED_MCP)
            static Result<void> EnableMcp(ManagedAppContext& context,
                                          std::span<const std::string> args)
            {
                if (args.size() != 1)
                {
                    return Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                }
                std::uint16_t port = 0;
                const auto* end = args.front().data() + args.front().size();
                const auto parsed = std::from_chars(args.front().data(), end, port);
                if (parsed.ec != std::errc{} || parsed.ptr != end || port == 0)
                {
                    return Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
                }
                auto principal = context.Actions()->Registry().Authority()->Issue("counter.agent",
                                                                                  {.read = true});
                if (!principal)
                {
                    return Result<void>::Failure(principal.GetError());
                }
                constexpr auto variable = "PARITY_MCP_COUNTER_BEARER";
#if defined(_WIN32)
                std::array<char, 65> secret{};
                const auto length = GetEnvironmentVariableA(variable, secret.data(),
                                                            static_cast<DWORD>(secret.size()));
                auto started = Mcp::EnableManagedServer(
                    context, {std::move(principal).TakeValue(),
                              length < secret.size() ? std::string_view{secret.data(), length}
                                                     : std::string_view{},
                              port});
                SecureZeroMemory(secret.data(), secret.size());
                return started;
#else
                const auto* secret = std::getenv(variable);
                return Mcp::EnableManagedServer(
                    context, {std::move(principal).TakeValue(), secret ? secret : "", port});
#endif
            }
#endif
            Examples::CounterService counter_;
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity Counter CLI"}, std::make_unique<CounterCli>()});
    }
} // namespace Parity

namespace Parity::Cli
{
    EntryOptions ConfigureEntry() noexcept
    {
        return {"parity_cli_counter", "counter.local", {.read = true, .mutateReversible = true}};
    }
} // namespace Parity::Cli
