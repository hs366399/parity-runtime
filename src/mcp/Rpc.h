#ifndef PARITY_MCP_RPC_H
#define PARITY_MCP_RPC_H

#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Mcp/LoopbackHttp.h>

#include <nlohmann/json.hpp>

namespace Parity::Mcp::Wire
{
    using Json = nlohmann::json;
    using Reply = LoopbackHttp::PostReply;

    struct Request
    {
        Json id;
        std::string method;
        Json params;
    };

    [[nodiscard]] std::variant<Request, Reply> Parse(std::string_view body);
    [[nodiscard]] bool ValidId(const Json& id);
    [[nodiscard]] Reply Success(const Json& id, Json result);
    [[nodiscard]] Reply Error(const Json& id, int code, std::string_view message);
    [[nodiscard]] Reply ToolError(const Json& id, const Parity::Error& error);
    [[nodiscard]] Reply ToolResult(const Json& id, const ActionInvocationResult& result);
    [[nodiscard]] ActionValue ReadValue(const Json& json);
    [[nodiscard]] Json Describe(const ActionDescriptor& action);
} // namespace Parity::Mcp::Wire

#endif
