#ifndef PARITY_MCP_LOOPBACK_HTTP_H
#define PARITY_MCP_LOOPBACK_HTTP_H

#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>
#include <Parity/Mcp/Export.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace Parity::Mcp
{
    // A native local HTTP listener. Call Start and Stop on its controlling thread.
    class LoopbackHttp final
    {
    public:
        static constexpr std::size_t TokenTextBytes = 64;
        static constexpr std::size_t MaxBodyBytes = 64 * 1024;

        // Handlers may run concurrently. The request view is borrowed until the call returns.
        // The handler must return promptly and leave listener lifecycle to the controlling thread.
        using PostHandler = Delegate<Result<std::string>(std::string_view)>;

        struct PostRequest
        {
            std::string_view body;
            std::string_view protocolVersion;
            std::size_t protocolVersionCount;
            std::chrono::steady_clock::time_point deadline =
                (std::chrono::steady_clock::time_point::max)();
        };

        struct PostReply
        {
            int status = 200;
            std::string body;
        };

        using ProtocolHandler = Delegate<Result<PostReply>(const PostRequest&)>;

        // Supply 32 OS-generated random bytes encoded as hex, through private process
        // configuration.
        [[nodiscard]] static PARITY_MCP_API Result<std::unique_ptr<LoopbackHttp>>
        Start(std::uint16_t port, std::string_view bearerToken, PostHandler handler);
        [[nodiscard]] static PARITY_MCP_API Result<std::unique_ptr<LoopbackHttp>>
        StartProtocol(std::uint16_t port, std::string_view bearerToken, ProtocolHandler handler);

        PARITY_MCP_API ~LoopbackHttp();
        LoopbackHttp(const LoopbackHttp&) = delete;
        LoopbackHttp& operator=(const LoopbackHttp&) = delete;

        [[nodiscard]] PARITY_MCP_API std::uint16_t Port() const noexcept;
        // Close admission and join workers before releasing the callback or its dependencies.
        PARITY_MCP_API void Stop() noexcept;

    private:
        struct Impl;
        explicit LoopbackHttp(std::unique_ptr<Impl> impl) noexcept;
        std::unique_ptr<Impl> impl_;
    };
} // namespace Parity::Mcp

#endif
