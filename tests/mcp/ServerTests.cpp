#include <Parity/Actions/ActionCodecSchema.h>
#include <Parity/Application/ManagedApplication.h>
#include <Parity/Mcp/ManagedServer.h>
#include <Parity/Mcp/Protocol.h>
#include <Parity/Mcp/Server.h>

#include "CounterActions.h"
#include "Test.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <httplib.h>
#include <iostream>
#include <nlohmann/json.hpp>

namespace
{
    using namespace Parity;
    using namespace Parity::Mcp;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;
    using Json = nlohmann::json;
    constexpr std::string_view Token =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    constexpr auto Init =
        R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"fixture","version":"1"}}})";
    constexpr auto Ready = R"({"jsonrpc":"2.0","method":"notifications/initialized"})";
    constexpr auto List = R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})";

    template <typename T> T Take(Result<T> result)
    {
        Require(result.HasValue(), "Expected a successful native result");
        return std::move(result).TakeValue();
    }

    httplib::Response Post(std::uint16_t port, std::string body, bool versioned = true,
                           bool authorized = true)
    {
        httplib::Client client("127.0.0.1", port);
        client.set_read_timeout(5);
        httplib::Headers headers{{"Accept", "application/json, text/event-stream"}};
        if (authorized)
        {
            headers.emplace("Authorization", "Bearer " + std::string(Token));
        }
        if (versioned)
        {
            headers.emplace("MCP-Protocol-Version", "2025-11-25");
        }
        auto response = client.Post("/mcp", headers, body, "application/json");
        if (!response)
        {
            throw std::runtime_error(httplib::to_string(response.error()));
        }
        return std::move(*response);
    }

    Json Decode(const httplib::Response& response)
    {
        if (response.status != 200)
        {
            throw std::runtime_error("Expected a JSON-RPC reply, received HTTP " +
                                     std::to_string(response.status));
        }
        return Json::parse(response.body);
    }

    struct Fixture
    {
        explicit Fixture(std::size_t capacity = CommandDispatcher::DefaultCapacity)
            : dispatcher(Take(CommandDispatcher::Create(
                  [this]
                  {
                      ++wakes;
                      return Result<void>::Success();
                  },
                  capacity)))
        {
        }

        std::atomic<unsigned> wakes{};
        std::unique_ptr<CommandDispatcher> dispatcher;
        ActionRuntime runtime{*dispatcher, {}};
        Examples::CounterService counter;
        ActionScope counterScope = Take(Examples::BindCounter(runtime.Registry(), counter));
        ActionScope extra = Take(runtime.Registry().CreateScope());
        ActionPrincipal principal =
            Take(runtime.Registry().Authority()->Issue("fixture.mcp", {true, false, false, false}));
        std::unique_ptr<Server> listener =
            Take(Server::Start(0, Token, *dispatcher, runtime, principal));

        void Initialize()
        {
            Require(Decode(Post(listener->Port(), Init, false))["result"]["protocolVersion"] ==
                        "2025-11-25",
                    "Server did not return its pinned revision");
            const auto accepted = Post(listener->Port(), Ready);
            Require(accepted.status == 202 && accepted.body.empty(),
                    "Invalid initialized response");
        }

        std::future<httplib::Response> Async(std::string body)
        {
            return std::async(std::launch::async,
                              [port = listener->Port(), body = std::move(body)]
                              {
                                  return Post(port, body);
                              });
        }

        httplib::Response Pump(std::string body)
        {
            auto future = Async(std::move(body));
            const auto deadline = std::chrono::steady_clock::now() + 4s;
            while (future.wait_for(0ms) != std::future_status::ready &&
                   std::chrono::steady_clock::now() < deadline)
            {
                (void)Take(dispatcher->Drain());
                std::this_thread::sleep_for(1ms);
            }
            return future.get();
        }

        void AwaitWake(unsigned expected)
        {
            const auto deadline = std::chrono::steady_clock::now() + 1500ms;
            while (wakes < expected && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(1ms);
            }
            Require(wakes >= expected, "The owner dispatcher was not woken");
        }

        void GrantWrites()
        {
            Require(
                runtime.Registry().Authority()->SetGrants(principal, {true, true, false, false}),
                "Grant update failed");
        }
    };

    void Protocol()
    {
        Fixture fixture;
        const auto port = fixture.listener->Port();
        Require(Post(port, "bad", true, false).status == 401,
                "Authentication must precede parsing");
        Require(Decode(Post(port, List))["error"]["code"] == -32600,
                "Tools were listed before the handshake");
        Require(Post(port, Ready).status == 400, "Accepted initialized before initialize");
        const auto ping = R"({"jsonrpc":"2.0","id":18446744073709551615,"method":"ping"})";
        Require(Decode(Post(port, ping, false))["id"].get<std::uint64_t>() == UINT64_MAX,
                "Integer request ID rounded");
        for (const std::string& malformed :
             {std::string("bad"), std::string(ping) + char{0} + "tail",
              std::string(ping) + static_cast<char>(0xff), std::string(R"({"id":1,"id":2})"),
              std::string(R"({"number":18446744073709551616})"),
              std::string(17, '[') + std::string(17, ']')})
        {
            Require(Decode(Post(port, malformed))["error"]["code"] == -32700,
                    "Malformed or over-budget JSON did not fail parsing");
        }
        for (const auto* invalid : {"[]", R"({"jsonrpc":"2.0","method":"ping","id":1.0})",
                                    R"({"jsonrpc":"2.0","method":"ping","id":null})"})
        {
            Require(Decode(Post(port, invalid))["error"]["code"] == -32600,
                    "Invalid RPC envelope was accepted");
        }
        Fixture negotiated;
        negotiated.Initialize();
        const auto readyPort = negotiated.listener->Port();
        Require(Post(readyPort, List, false).status == 400,
                "Missing protocol version was accepted");
        Require(Decode(Post(readyPort, Init))["error"]["code"] == -32600,
                "Unexpectedly restarted the authenticated lifecycle");
        const auto unsolicited = R"({"jsonrpc":"2.0","id":4,"result":{}})";
        Require(Post(readyPort, unsolicited).status == 400,
                "Accepted an unsolicited client response");
        Require(Decode(Post(readyPort,
                            R"({"jsonrpc":"2.0","id":"abc","method":"test"})"))["error"]["code"] ==
                    -32601,
                "Unknown method returned the wrong error");
    }

    void Discovery()
    {
        Fixture fixture;
        fixture.Initialize();
        auto listed = Decode(fixture.Pump(List))["result"];
        Require(listed["tools"].size() == 1 && listed["tools"][0]["name"] == "counter.query",
                "Discovery exposed a write without a grant");
        bool available = true;
        for (unsigned number = 10; number < 45; ++number)
        {
            auto id = Take(ActionId::Parse("test.item" + std::to_string(number)));
            auto added = fixture.extra.RegisterDescribed<std::uint64_t()>(
                {std::move(id),
                 1,
                 "Read an unsigned fixture value",
                 {},
                 ActionValueKind::UInt64,
                 ActionRisk::Read},
                [](const InvocationContext&, std::stop_token)
                {
                    return Result<std::uint64_t>::Success(UINT64_MAX);
                },
                {},
                [&](const InvocationContext&)
                {
                    return available
                               ? Result<void>::Success()
                               : Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
                });
            Require(added.HasValue(), "Could not register fixture action");
        }
        listed = Decode(fixture.Pump(List))["result"];
        Require(listed["tools"].size() == 32 && listed.contains("nextCursor"),
                "Page was not bounded");
        Require(listed["tools"][1]["outputSchema"]["properties"]["value"]["maximum"]
                        .get<std::uint64_t>() == UINT64_MAX,
                "Schema rounded a 64-bit maximum");
        const Json pageRequest = {{"jsonrpc", "2.0"},
                                  {"id", 3},
                                  {"method", "tools/list"},
                                  {"params", {{"cursor", listed["nextCursor"]}}}};
        const auto rest = Decode(fixture.Pump(pageRequest.dump()))["result"];
        Require(rest["tools"].size() == 4 && !rest.contains("nextCursor") &&
                    rest["tools"][0]["name"] == "test.item41",
                "Cursor skipped or repeated a tool");
        const auto max = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"test.item10"}})"));
        Require(max["result"]["structuredContent"]["value"].get<std::uint64_t>() == UINT64_MAX,
                "Wire result rounded a 64-bit value");
        available = false;
        Require(Decode(fixture.Pump(List))["result"]["tools"].size() == 1,
                "Discovery ignored availability changes");
        fixture.GrantWrites();
        Require(Decode(fixture.Pump(List))["result"]["tools"].size() == 3,
                "Discovery did not apply an owner-thread grant update");
        Require(fixture.extra.Close().HasValue(), "Could not close fixture registrations");
        Require(Decode(fixture.Pump(pageRequest.dump()))["error"]["code"] == -32602,
                "Stale cursor retrieved a page");
    }

    constexpr auto Increment =
        R"({"jsonrpc":"2.0","id":5,"method":"tools/call","params":{"name":"counter.increment","arguments":{"amount":2}}})";
    constexpr auto Cancel =
        R"({"jsonrpc":"2.0","method":"notifications/cancelled","params":{"requestId":5}})";

    std::string CallWithId(Json id, bool cancel = false)
    {
        auto request = Json::parse(cancel ? Cancel : Increment);
        if (cancel)
        {
            request["params"]["requestId"] = std::move(id);
        }
        else
        {
            request["id"] = std::move(id);
        }
        return request.dump();
    }

    void Dispatch()
    {
        Fixture fixture;
        fixture.Initialize();
        Require(Decode(fixture.Pump(Increment))["error"]["code"] == -32602 &&
                    fixture.counter.Value() == 0,
                "Unauthorized call reached the Counter");
        fixture.GrantWrites();
        const auto called = Decode(fixture.Pump(Increment))["result"]["structuredContent"];
        Require(called["value"] == 2 && called["revision"] == 1 && called["changed"] == true,
                "Mutation did not return its revisioned outcome");
        const auto queried = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"counter.query"}})"));
        Require(queried["result"]["structuredContent"]["value"] == 2 &&
                    queried["result"]["structuredContent"]["changed"] == false,
                "Wire query did not read the same authoritative Counter");
        const auto task = Decode(Post(
            fixture.listener->Port(),
            R"({"jsonrpc":"2.0","id":8,"method":"tools/call","params":{"name":"counter.increment","arguments":{"amount":5},"task":{}}})"));
        Require(task["error"]["code"] == -32601 && fixture.counter.Value() == 2,
                "Unsupported task augmentation executed");
        const auto bad = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":6,"method":"tools/call","params":{"name":"counter.increment","arguments":{"amount":0}}})"))
            ["result"];
        const auto detail = Json::parse(bad["content"][0]["text"].get<std::string>());
        Require(bad["isError"] == true && detail["code"] == "invalid_arguments" &&
                    detail["reason"] == "argument_out_of_range" && fixture.counter.Value() == 2,
                "Invalid input was accepted or returned an incorrect tool error");
        for (const int id : {9, 10})
        {
            const auto expected = fixture.wakes + 1;
            auto pending = fixture.Async(CallWithId(id));
            fixture.AwaitWake(expected);
            if (id == 10)
            {
                Require(Take(fixture.dispatcher->Drain(1)).workRemaining,
                        "Native invocation did not enter its own queue stage");
            }
            Require(Post(fixture.listener->Port(), CallWithId(id, true)).status == 202,
                    "Cancellation notification was not accepted");
            Require(pending.get().status == 204, "Cancelled requests returned a JSON-RPC result");
            (void)Take(fixture.dispatcher->Drain());
            Require(fixture.counter.Value() == 2, "Cancelled queued call changed the Counter");
        }

        Fixture transport;
        transport.GrantWrites();
        transport.Initialize();
        const auto concurrent = transport.wakes.load() + 3;
        auto maximum = transport.Async(CallWithId(UINT64_MAX));
        auto negative = transport.Async(CallWithId(-1));
        auto other = transport.Async(CallWithId("third"));
        transport.AwaitWake(concurrent);
        Require(Decode(Post(transport.listener->Port(), CallWithId("overload")))["error"]["code"] ==
                    -32603,
                "More than three owner requests were admitted");
        Require(Post(transport.listener->Port(), CallWithId(UINT64_MAX, true)).status == 202 &&
                    maximum.get().status == 204 &&
                    negative.wait_for(0ms) == std::future_status::timeout,
                "A cancellation stalled or aliased a distinct numeric ID");
        Require(Post(transport.listener->Port(), CallWithId(-1, true)).status == 202 &&
                    Post(transport.listener->Port(), CallWithId("third", true)).status == 202 &&
                    negative.get().status == 204 && other.get().status == 204,
                "Concurrent cancellation did not settle both calls");
        (void)Take(transport.dispatcher->Drain());
        Require(transport.counter.Value() == 0, "Cancelled concurrent call changed the Counter");

        const auto expired = Decode(Post(transport.listener->Port(), CallWithId(11)))["result"];
        const auto timeout = Json::parse(expired["content"][0]["text"].get<std::string>());
        Require(timeout["code"] == "timeout", "Undriven dispatch did not return a timeout");
        (void)Take(transport.dispatcher->Drain());
        Require(transport.counter.Value() == 0, "Expired call changed the Counter");

        const auto expected = transport.wakes + 1;
        auto stopping = transport.Async(CallWithId(12));
        transport.AwaitWake(expected);
        transport.listener->Stop();
        Require(stopping.get().status == 503, "Stop did not unblock a waiting HTTP worker");
        (void)Take(transport.dispatcher->Drain());
        Require(transport.counter.Value() == 0, "Owner work outlived MCP stop");
    }

    void NativeQueue()
    {
        Fixture fixture(1);
        fixture.Initialize();
        fixture.GrantWrites();
        auto filler =
            Take(fixture.dispatcher->Submit<void>({},
                                                  [](const InvocationContext&, std::stop_token)
                                                  {
                                                      return Result<void>::Success();
                                                  }));
        const auto reply = Decode(Post(fixture.listener->Port(), Increment))["result"];
        const auto failure = Json::parse(reply["content"][0]["text"].get<std::string>());
        Require(reply["isError"] == true && failure["reason"] == "queue_full" &&
                    fixture.counter.Value() == 0,
                "Native queue rejection did not preserve state or report overload");
        Require(Take(fixture.dispatcher->Drain()).processed == 1 &&
                    filler.TakeFuture().get().HasValue(),
                "The held command did not drain");
        const auto recovered = Decode(fixture.Pump(CallWithId(7)))["result"]["structuredContent"];
        Require(recovered["value"] == 2 && fixture.counter.Value() == 2,
                "The server did not recover after the native queue freed a slot");
    }

    void Benchmark()
    {
        std::unique_ptr<Fixture> fixture;
        constexpr unsigned warmup = 8;
        constexpr unsigned samples = 128;
        std::chrono::steady_clock::duration elapsed{};
        std::size_t responseBytes = 0;
        for (unsigned i = 0; i < warmup + samples; ++i)
        {
            if (i % 8 == 0)
            {
                fixture = std::make_unique<Fixture>();
                fixture->Initialize();
            }
            const Json query = {{"jsonrpc", "2.0"},
                                {"id", i + 2},
                                {"method", "tools/call"},
                                {"params", {{"name", "counter.query"}}}};
            const auto request = query.dump();
            const auto before = std::chrono::steady_clock::now();
            auto pending = fixture->Async(request);
            const auto deadline = before + 4s;
            while (pending.wait_for(0ms) != std::future_status::ready &&
                   std::chrono::steady_clock::now() < deadline)
            {
                (void)Take(fixture->dispatcher->Drain());
                std::this_thread::yield();
            }
            const auto reply = pending.get();
            const auto time = std::chrono::steady_clock::now() - before;
            Require(Decode(reply)["result"]["structuredContent"]["value"] == 0,
                    "Benchmark query did not reach the Counter");
            if (i >= warmup)
            {
                elapsed += time;
                responseBytes += reply.body.size();
            }
        }
        std::cout << "MCP Counter query mean "
                  << std::chrono::duration<double, std::micro>(elapsed).count() / samples
                  << " us over " << samples << " calls, " << responseBytes << " response bytes\n";
    }

    void Policy()
    {
        Fixture fixture;
        fixture.Initialize();
        fixture.GrantWrites();
        using Paths = std::optional<std::vector<std::filesystem::path>>;
        unsigned checked = 0;
        unsigned executed = 0;
        auto hidden = fixture.extra.RegisterDescribed<Paths()>(
            {Take(ActionId::Parse("fixture.paths")),
             1,
             "Read path values",
             {},
             ActionValueKind::Optional,
             ActionRisk::Read,
             Take(DescribeActionType<Paths>())},
            [&](const InvocationContext&, std::stop_token)
            {
                ++executed;
                return Result<Paths>::Success(Paths{});
            },
            {},
            [&](const InvocationContext&)
            {
                ++checked;
                return Result<void>::Success();
            });
        auto file = fixture.extra.RegisterDescribed<bool(std::filesystem::path)>(
            {Take(ActionId::Parse("fixture.open")),
             1,
             "Open a fixture path",
             {{"path", ActionValueKind::Path}},
             ActionValueKind::Bool,
             ActionRisk::Read,
             std::nullopt,
             {ActionSemanticKind::FileOpen}},
            [&](const InvocationContext&, std::stop_token, std::filesystem::path)
            {
                ++executed;
                return Result<bool>::Success(true);
            });
        auto echo = fixture.extra.RegisterDescribed<std::string(std::string)>(
            {Take(ActionId::Parse("fixture.echo")),
             1,
             "Echo accepted text",
             {{"value", ActionValueKind::Utf8String}},
             ActionValueKind::Utf8String,
             ActionRisk::Read},
            [&](const InvocationContext&, std::stop_token, std::string value)
            {
                ++executed;
                return Result<std::string>::Success(std::move(value));
            });
        auto large = fixture.extra.RegisterDescribed<std::string()>(
            {Take(ActionId::Parse("fixture.large")),
             1,
             "Report a large outcome",
             {},
             ActionValueKind::Utf8String,
             ActionRisk::MutateReversible},
            [&](const InvocationContext&, std::stop_token)
            {
                ++executed;
                return Result<std::string>::Success(5000, 'a');
            },
            {}, {},
            [&]
            {
                return Result<std::uint64_t>::Success(executed);
            });
        Require(hidden && file && echo && large, "Could not register transport policy fixtures");
        const auto tools = Decode(fixture.Pump(List))["result"]["tools"];
        Require(tools.size() == 5 && checked == 0, "Path schemas were evaluated or exposed");
        const auto denied = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":21,"method":"tools/call","params":{"name":"fixture.paths"}})"));
        const auto absent = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":22,"method":"tools/call","params":{"name":"fixture.absent"}})"));
        const auto fileOpen = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":25,"method":"tools/call","params":{"name":"fixture.open","arguments":{"path":"example.txt"}}})"));
        Require(denied["error"] == absent["error"] && fileOpen["error"] == absent["error"] &&
                    executed == 0,
                "Path-bearing call executed or exposed a different response");
        Json tooLarge = {
            {"jsonrpc", "2.0"},
            {"id", 23},
            {"method", "tools/call"},
            {"params",
             {{"name", "fixture.echo"}, {"arguments", {{"value", std::string(5000, 'x')}}}}}};
        const auto rejected = Decode(fixture.Pump(tooLarge.dump()))["result"];
        Require(Json::parse(rejected["content"][0]["text"].get<std::string>())["reason"] ==
                        "payload_too_large" &&
                    executed == 0,
                "Oversized canonical input entered the action");
        const auto missing = Decode(fixture.Pump(
            R"({"jsonrpc":"2.0","id":24,"method":"tools/call","params":{"name":"fixture.large"}})"))
            ["result"];
        Require(Json::parse(missing["content"][0]["text"].get<std::string>())["reason"] ==
                        "outcome_unavailable" &&
                    executed == 1,
                "An admitted oversized outcome was lost or re-executed");
    }

    struct ManagedProbe
    {
        std::uint16_t port = 0;
        bool enable = true;
        bool refuseReady = false;
        unsigned starts = 0;
        unsigned stops = 0;
        unsigned ready = 0;
        bool retiredBeforeStop = false;
        std::size_t auditedQueries = 0;
        std::size_t auditedAgentCalls = 0;
        bool auditOverflow = false;
        CommandDispatcher* commands = nullptr;
        ActionAuthority* authority = nullptr;
        ActionPrincipal principal;
        std::string_view bearer = Token;
        bool announce = false;
        Examples::CounterValue finalValue = 0;
        std::uint64_t finalRevision = 0;
    };

    class CounterDomain final : public AppService
    {
    public:
        CounterDomain(ManagedProbe& probe, ActionRegistry& registry,
                      const Examples::CounterService& counter) noexcept
            : probe_(probe), registry_(registry), counter_(counter)
        {
        }

        Result<void> Start(AppContext&) override
        {
            ++probe_.starts;
            return Result<void>::Success();
        }

        void Stop() noexcept override
        {
            ++probe_.stops;
            probe_.finalValue = counter_.Value();
            probe_.finalRevision = counter_.Revision();
            const auto query = ActionId::Parse(Examples::CounterQuery);
            probe_.retiredBeforeStop =
                !registry_.Find<Examples::CounterNoArgumentAction>(*query).HasValue();
            const auto audit = registry_.Audit()->Read();
            if (audit)
            {
                probe_.auditOverflow = audit->overwritten != 0;
                probe_.auditedAgentCalls = static_cast<std::size_t>(
                    std::ranges::count_if(audit->records,
                                          [](const auto& record)
                                          {
                                              return record.origin == InvocationOrigin::Agent;
                                          }));
                probe_.auditedQueries = static_cast<std::size_t>(std::ranges::count_if(
                    audit->records,
                    [](const auto& record)
                    {
                        return std::string_view(record.actionId.data()) == Examples::CounterQuery &&
                               std::string_view(record.principalId.data()) == "counter.managed" &&
                               record.origin == InvocationOrigin::Agent && !record.error;
                    }));
            }
        }

    private:
        ManagedProbe& probe_;
        ActionRegistry& registry_;
        const Examples::CounterService& counter_;
    };

    class ManagedCounter final : public ManagedApplicationModule
    {
    public:
        explicit ManagedCounter(ManagedProbe& probe)
            : ManagedApplicationModule({ActionPolicy{}, std::nullopt}), probe_(probe)
        {
        }

    private:
        Result<void> ComposeManaged(ManagedAppContext& context) override
        {
            auto& registry = context.Actions()->Registry();
            probe_.commands = context.Commands();
            auto basis = context.BindActions(counter_, Examples::CounterActionDetails::bindings);
            Require(basis.HasValue(), "Could not bind managed Counter");
            auto domain = context.App().AddService(
                std::make_unique<CounterDomain>(probe_, registry, counter_));
            Require(domain.HasValue(), "Could not register Counter domain service");
            if (!probe_.enable)
            {
                return domain;
            }
            probe_.authority = registry.Authority();
            probe_.principal = Take(probe_.authority->Issue("counter.managed", {.read = true}));
            return EnableManagedServer(
                context,
                {probe_.principal, probe_.bearer, probe_.port, [this](std::uint16_t boundPort)
                 {
                     Require(probe_.starts == 1 && probe_.stops == 0 && boundPort != 0,
                             "MCP readiness must follow domain start");
                     ++probe_.ready;
                     probe_.port = boundPort;
                     if (probe_.announce)
                     {
                         std::cout << "READY " << boundPort << std::endl;
                     }
                     return probe_.refuseReady
                                ? Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable))
                                : Result<void>::Success();
                 }});
        }

        ManagedProbe& probe_;
        Examples::CounterService counter_;
    };

    thread_local ManagedProbe* managedProbe = nullptr;

    Result<void> StartManaged(Application& app, ManagedProbe& probe)
    {
        managedProbe = &probe;
        const auto result = app.Start(
            []
            {
                return Result<ApplicationDefinition>::Success(ApplicationDefinition{
                    {"Managed Counter test"}, std::make_unique<ManagedCounter>(*managedProbe)});
            },
            ApplicationLaunchMode::Headless);
        managedProbe = nullptr;
        return result;
    }

    void ManagedLifecycle()
    {
        ManagedProbe first;
        Application app;
        Require(StartManaged(app, first).HasValue(), "Managed listener did not start");
        Require(first.ready == 1 && Take(app.Tick()) == ApplicationWork::Idle,
                "Managed listener must keep the default session alive without polling");
        Require(
            Decode(Post(first.port, Init, false))["result"]["protocolVersion"].get<std::string>() ==
                ProtocolVersion,
            "Managed endpoint changed the protocol");
        Require(Post(first.port, Ready).status == 202, "Managed endpoint rejected initialization");

        ManagedProbe blocked{.port = first.port};
        Application competing;
        Require(!StartManaged(competing, blocked).HasValue() && blocked.starts == 1 &&
                    blocked.stops == 1 && blocked.ready == 0 && blocked.retiredBeforeStop,
                "Occupied port did not roll back managed startup");

        const auto pump = [&](std::string body)
        {
            auto reply = std::async(std::launch::async,
                                    [port = first.port, body = std::move(body)]
                                    {
                                        return Post(port, body);
                                    });
            const auto deadline = std::chrono::steady_clock::now() + 1500ms;
            while (reply.wait_for(0ms) != std::future_status::ready &&
                   std::chrono::steady_clock::now() < deadline)
            {
                (void)Take(app.Tick());
                std::this_thread::sleep_for(1ms);
            }
            return Decode(reply.get())["result"];
        };
        const auto catalog = pump(List)["tools"];
        Require(catalog.size() == 1 && catalog[0]["name"] == "counter.query",
                "Managed discovery did not observe initial grants");
        Require(
            first.authority->SetGrants(first.principal, {.read = true, .mutateReversible = true}),
            "Managed principal grant update failed");
        const auto refreshed = pump(R"({"jsonrpc":"2.0","id":3,"method":"tools/list"})")["tools"];
        Require(refreshed.size() == 3 && refreshed[1]["name"] == "counter.increment",
                "Managed discovery did not refresh changed grants");
        Require(
            pump(
                R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"counter.query"}})")
                    ["structuredContent"]["value"] == 0,
            "Custom host ticks did not dispatch to the managed Counter");

        auto pending = std::async(
            std::launch::async,
            [port = first.port]
            {
                try
                {
                    return Post(port, R"({"jsonrpc":"2.0","id":5,"method":"tools/list"})").status;
                }
                catch (const std::runtime_error&)
                {
                    return 0; // Closing admission may interrupt the reply.
                }
            });
        const auto deadline = std::chrono::steady_clock::now() + 1500ms;
        while (first.commands->PendingCount() == 0 && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(1ms);
        }
        Require(first.commands->PendingCount() == 1, "No admitted request to cancel on stop");
        const auto stopStarted = std::chrono::steady_clock::now();
        app.Stop();
        Require(std::chrono::steady_clock::now() - stopStarted < 1500ms,
                "Managed stop waited for the RPC deadline");
        Require(pending.wait_for(1s) == std::future_status::ready,
                "Managed stop left the MCP waiter blocked");
        const auto status = pending.get();
        Require(status == 0 || status == 503, "Queued request succeeded after stop began");
        Require(
            first.stops == 1 && first.retiredBeforeStop && first.auditedQueries == 1 &&
                !first.auditOverflow,
            "Managed stop must preserve the action audit and retire before stopping the domain");

        ManagedProbe refused{.port = first.port, .refuseReady = true};
        Application failedReady;
        Require(!StartManaged(failedReady, refused).HasValue() && refused.ready == 1 &&
                    refused.stops == 1 && refused.retiredBeforeStop,
                "Ready callback failure did not roll back startup");

        ManagedProbe restart{.port = first.port};
        Application fresh;
        Require(StartManaged(fresh, restart).HasValue(), "Managed endpoint did not release port");
        Require(Decode(Post(restart.port, List))["error"]["code"] == -32600,
                "Restart inherited the previous client's handshake");
        fresh.Stop();

        ManagedProbe disabled{.enable = false};
        Application ordinary;
        Require(StartManaged(ordinary, disabled).HasValue() && disabled.ready == 0 &&
                    Take(ordinary.Tick()) == ApplicationWork::Stop,
                "A disabled endpoint changed ordinary managed lifecycle");
    }

    void ManagedAgentProof()
    {
        std::array<char, LoopbackHttp::TokenTextBytes + 1> token{};
        const auto size = static_cast<std::streamsize>(token.size());
        Require(static_cast<bool>(std::cin.getline(token.data(), size)) &&
                    std::cin.gcount() == size,
                "Expected a bounded credential over the private fixture pipe");
        ManagedProbe probe{.bearer = {token.data(), LoopbackHttp::TokenTextBytes},
                           .announce = true};
        Application app;
        const auto started = StartManaged(app, probe);
        for (volatile char& byte : token)
        {
            byte = '\0';
        }
        Require(started.HasValue(), "Managed agent fixture did not start");
        std::stop_source stop;
        const std::jthread input(
            [&]
            {
                (void)std::cin.get();
                stop.request_stop();
            });
        Require(app.Run(stop.get_token()).HasValue(), "Managed agent fixture failed");
        Require(probe.auditedQueries == 1 && probe.auditedAgentCalls == 1 && !probe.auditOverflow &&
                    probe.retiredBeforeStop,
                "Independent native audit did not record exactly one successful agent query");
        std::cout << "FINAL " << probe.finalValue << ' ' << probe.finalRevision
                  << "\nAUDIT counter.query agent ok\n";
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Specify an MCP test group");
        const std::string_view group = argv[1];
        if (group == "protocol")
        {
            Protocol();
        }
        else if (group == "discovery")
        {
            Discovery();
        }
        else if (group == "dispatch")
        {
            Dispatch();
        }
        else if (group == "benchmark")
        {
            Benchmark();
        }
        else if (group == "policy")
        {
            Policy();
        }
        else if (group == "native_queue")
        {
            NativeQueue();
        }
        else if (group == "managed_lifecycle")
        {
            ManagedLifecycle();
        }
        else if (group == "managed_agent_proof")
        {
            ManagedAgentProof();
        }
        else
        {
            Require(false, "Unknown MCP test group");
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
