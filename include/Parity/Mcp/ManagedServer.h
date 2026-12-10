#ifndef PARITY_MCP_MANAGED_SERVER_H
#define PARITY_MCP_MANAGED_SERVER_H

#include <Parity/Actions/InvocationContext.h>
#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>

#include <cstdint>
#include <string_view>

namespace Parity
{
    class ManagedAppContext;

    namespace Mcp
    {
        struct ManagedServerOptions
        {
            ActionPrincipal principal;
            std::string_view bearerToken;
            std::uint16_t port = 0;
            Delegate<Result<void>(std::uint16_t)> onReady = {};
        };

        // Link Parity::ManagedMcp and opt in during managed composition. The bearer is borrowed
        // for the call and must contain 32 random bytes encoded as hex. Port zero selects a free
        // loopback port. onReady runs once on the owner during startup, after domain services
        // start. It can publish the port or return a startup failure. It must not wait for an
        // MCP tool call, since the owner has not entered the dispatch loop yet.
        [[nodiscard]] Result<void> EnableManagedServer(ManagedAppContext& context,
                                                       ManagedServerOptions options);
    } // namespace Mcp
} // namespace Parity

#endif
