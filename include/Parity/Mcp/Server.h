#ifndef PARITY_MCP_SERVER_H
#define PARITY_MCP_SERVER_H

#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Mcp/LoopbackHttp.h>

namespace Parity::Mcp
{
    // Create, stop and destroy on the runtime and dispatcher owner thread.
    // Drive the dispatcher while serving and keep both dependencies alive until Stop.
    // Keep services alive until any owner callbacks already on the stack have returned.
    // Configure a new server and bearer for each logical client.
    class Server final
    {
    public:
        [[nodiscard]] static PARITY_MCP_API Result<std::unique_ptr<Server>>
        Start(std::uint16_t port, std::string_view bearerToken, CommandDispatcher& dispatcher,
              ActionRuntime& runtime, ActionPrincipal principal);
        PARITY_MCP_API ~Server();
        Server(const Server&) = delete;
        Server& operator=(const Server&) = delete;

        [[nodiscard]] PARITY_MCP_API std::uint16_t Port() const noexcept;
        PARITY_MCP_API void Stop() noexcept;

    private:
        struct Impl;
        explicit Server(std::unique_ptr<Impl> impl) noexcept;
        std::unique_ptr<Impl> impl_;
    };
} // namespace Parity::Mcp

#endif
