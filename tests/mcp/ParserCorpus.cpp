#include "Rpc.h"
#include "Test.h"
#include <charconv>
#include <iostream>
#include <random>

namespace
{
    using namespace Parity::Mcp::Wire;
    using Parity::Testing::Require;
    constexpr std::string_view Ping = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";

    void Reject(std::string_view bytes, int status, int code)
    {
        const auto decoded = Parse(bytes);
        const auto* failure = std::get_if<Reply>(&decoded);
        Require(failure && failure->status == status, "Unexpected corpus disposition");
        if (code != 0)
        {
            Require(Json::parse(failure->body)["error"]["code"] == code, "Wrong parser error code");
        }
    }

    void Boundaries()
    {
        auto ping = Parse(Ping);
        Require(std::holds_alternative<Request>(ping), "Valid request fixture did not parse");
        Reject(std::string(64 * 1024 + 1, ' '), 413, 0);
        Reject(R"({"jsonrpc":"2.0","id":1,"method":"ping","params":{"a":1,"\u0061":2}})", 200,
               -32700);
        const auto invalidUtf8 =
            std::string(R"({"jsonrpc":"2.0","method":")") + static_cast<char>(0xff) + "\"}";
        Reject(invalidUtf8, 200, -32700);
        Reject(std::string(17, '[') + std::string(17, ']'), 200, -32700);
        auto entries = Json::array();
        for (int i = 0; i < 257; ++i)
        {
            entries.push_back(0);
        }
        Reject(entries.dump(), 200, -32700);
        entries.erase(entries.end() - 1);
        auto wide = Json::array();
        for (int i = 0; i < 16; ++i)
        {
            wide.push_back(entries);
        }
        Reject(wide.dump(), 200, -32700);
    }

    void Replay(std::uint32_t seed)
    {
        std::mt19937 random(seed);
        for (std::size_t step = 0; step != 4096; ++step)
        {
            std::string bytes(Ping);
            try
            {
                if (step % 2 == 0)
                {
                    for (unsigned i = 0; i != 3; ++i)
                    {
                        bytes[random() % bytes.size()] = static_cast<char>(random() & 0xff);
                    }
                }
                else
                {
                    bytes.resize(random() % 513);
                    for (char& byte : bytes)
                    {
                        byte = static_cast<char>(random() & 0xff);
                    }
                }
                const auto result = Parse(bytes);
                if (const auto* reply = std::get_if<Reply>(&result); reply && reply->status == 200)
                {
                    const auto error = Json::parse(reply->body);
                    Require(error.contains("error"), "Malformed corpus response shape");
                }
            }
            catch (...)
            {
                std::cerr << "MCP parser replay seed " << seed << " step " << step << '\n';
                throw;
            }
        }
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Boundaries();
        if (argc == 2)
        {
            std::uint32_t seed{};
            const std::string_view text(argv[1]);
            const auto end = text.data() + text.size();
            const auto parsed = std::from_chars(text.data(), end, seed);
            Require(parsed.ec == std::errc{} && parsed.ptr == end, "Invalid replay seed");
            Replay(seed);
        }
        else
        {
            for (const auto seed : {17U, 1987U, 986201U, 4294967295U})
            {
                Replay(seed);
            }
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
