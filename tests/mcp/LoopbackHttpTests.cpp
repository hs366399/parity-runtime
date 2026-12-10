#include <Parity/Mcp/LoopbackHttp.h>
#include <Parity/Mcp/Protocol.h>

#include "Test.h"
#include <atomic>
#include <cstdlib>
#include <httplib.h>
#include <iostream>
#include <stdexcept>

namespace
{
    using namespace Parity;
    using namespace Parity::Mcp;
    using Parity::Testing::Require;
    constexpr std::string_view TestToken =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string Bearer = "Bearer " + std::string(TestToken);
    static_assert(ProtocolVersion == "2025-11-25");

    template <typename T> T Take(Result<T> result)
    {
        Require(result.HasValue(), "Could not start the loopback HTTP listener");
        return std::move(result).TakeValue();
    }

    void Status(const httplib::Result& received, int expected)
    {
        if (!received)
        {
            throw std::runtime_error("HTTP request did not complete: " +
                                     httplib::to_string(received.error()));
        }
        if (received->status != expected)
        {
            throw std::runtime_error("Unexpected HTTP status " + std::to_string(received->status) +
                                     ", expected " + std::to_string(expected));
        }
    }

    std::unique_ptr<LoopbackHttp> Start(std::atomic<unsigned>& count)
    {
        return Take(LoopbackHttp::Start(0, TestToken,
                                        [&](std::string_view body) -> Result<std::string>
                                        {
                                            ++count;
                                            if (body == "throw")
                                            {
                                                throw std::runtime_error(Bearer);
                                            }
                                            return Result<std::string>::Success(std::string(body));
                                        }));
    }

    void Admissions()
    {
        std::atomic<unsigned> calls = 0;
        const auto listener = Start(calls);
        httplib::Client client("127.0.0.1", listener->Port());
        client.set_read_timeout(3);
        constexpr auto json = "application/json";
        const httplib::Headers valid{{"Authorization", Bearer}};
        const auto missing = client.Post("/mcp", "{}", json);
        Status(missing, 401);
        Require(missing->get_header_value("WWW-Authenticate") == "Bearer",
                "Missing bearer challenge");
        auto badToken = Bearer;
        badToken.back() = '0';
        Status(client.Post("/mcp", {{"Authorization", badToken}}, "{}", json), 401);
        Status(
            client.Post("/mcp", {{"Authorization", Bearer}, {"Authorization", Bearer}}, "{}", json),
            401);
        Status(client.Post("/mcp", {{"Host", "localhost"}, {"Authorization", Bearer}}, "{}", json),
               403);
        Status(client.Post("/mcp", {{"Origin", "null"}, {"Authorization", Bearer}}, "{}", json),
               403);
        Status(client.Post("/mcp?unapproved=1", valid, "{}", json), 404);
        Status(client.Post("/other", valid, "{}", json), 404);
        Status(client.Get("/mcp", valid), 405);
        Status(client.Post("/mcp", valid, "{}", "text/plain"), 415);
        Status(client.Post("/mcp", valid, std::string(LoopbackHttp::MaxBodyBytes + 1, 'x'), json),
               413);
        Require(calls == 0, "Rejected requests reached the callback");

        const auto accepted = client.Post("/mcp", valid, "{\"probe\":true}", json);
        Status(accepted, 200);
        Require(accepted->body == "{\"probe\":true}" && calls == 1,
                "The authorized request did not receive its own result");
        const auto failed = client.Post("/mcp", valid, "throw", json);
        Status(failed, 500);
        Require(failed->body.empty() && !failed->has_header("X-Exception") && calls == 2,
                "The handler error exposed diagnostics or bypassed the callback");
    }

    void Lifecycle()
    {
        const auto handler = [](std::string_view)
        {
            return Result<std::string>::Success("{}");
        };
        const auto malformed = LoopbackHttp::Start(0, "testing", handler);
        Require(!malformed && malformed.GetError().Code() == ErrorCode::InvalidArguments,
                "A malformed secret was accepted");
        const auto absent = LoopbackHttp::Start(0, TestToken, {});
        Require(!absent && absent.GetError().Code() == ErrorCode::InvalidArguments,
                "An empty callback was accepted");
        const auto first = Take(LoopbackHttp::Start(0, TestToken, handler));
        Require(first->Port() != 0, "No ephemeral port was allocated");
        const auto duplicate = LoopbackHttp::Start(first->Port(), TestToken, handler);
        Require(!duplicate && duplicate.GetError().Code() == ErrorCode::Unavailable,
                "An occupied port was reused by a second listener");
        first->Stop();
        first->Stop();
        const auto fixed = Take(LoopbackHttp::Start(first->Port(), TestToken, handler));
        Require(fixed->Port() == first->Port(), "An explicit port was not retained");
        fixed->Stop();
        httplib::Client stopped("127.0.0.1", fixed->Port());
        stopped.set_connection_timeout(1);
        Require(!stopped.Get("/mcp"), "A stopped listener still admitted TCP traffic");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify transport admissions or lifecycle");
        const std::string_view mode(argv[1]);
        if (mode == "admissions")
        {
            Admissions();
        }
        else
        {
            Require(mode == "lifecycle", "Unexpected transport test mode");
            Lifecycle();
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
