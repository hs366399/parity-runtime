#ifndef PARITY_MCP_DEADLINE_HTTP_H
#define PARITY_MCP_DEADLINE_HTTP_H

#include <httplib.h>

namespace Parity::Mcp::Wire
{
    using Clock = std::chrono::steady_clock;
    inline constexpr auto SocketBudget = std::chrono::seconds(5);
    inline constexpr auto SocketIdle = std::chrono::seconds(2);

    // Keep cpp-httplib's HTTP parser and routing. This server supplies the deadline-aware stream
    // for the one-request loopback profile. These transport hooks are private to the upstream pin.
    class DeadlineHttp final : public httplib::Server
    {
    private:
        bool process_and_close_socket(socket_t socket) override;
    };
} // namespace Parity::Mcp::Wire

#endif
