#ifndef PARITY_MCP_PROTOCOL_H
#define PARITY_MCP_PROTOCOL_H

#include <string_view>

namespace Parity::Mcp
{
    inline constexpr std::string_view ProtocolVersion = "2025-11-25";
    inline constexpr std::string_view EndpointPath = "/mcp";
} // namespace Parity::Mcp

#endif
