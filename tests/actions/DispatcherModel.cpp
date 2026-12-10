#include <Parity/Actions/CommandDispatcher.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <exception>
#include <iostream>
#include <random>
#include <stop_token>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using namespace std::chrono_literals;

    template <typename T> T Take(Result<T> result)
    {
        Require(result.HasValue(), "expected a successful dispatcher result");
        return std::move(*result.TryValue());
    }

    template <typename T>
    void ExpectError(const Result<T>& result, ErrorCode code, const char* reason = nullptr)
    {
        const auto* error = result.TryError();
        Require(error && error->Code() == code, "unexpected dispatcher error");
        Require(!reason || error->Reason() == reason, "unexpected dispatcher reason");
    }

    struct Pending
    {
        std::uint32_t id;
        bool expired;
        bool cancelled = false;
        CommandTicket<std::uint32_t> ticket;

        Result<std::uint32_t> Read()
        {
            auto future = ticket.TakeFuture();
            Require(future.wait_for(5s) == std::future_status::ready,
                    "terminal ticket did not complete");
            return future.get();
        }
    };

    struct RunPosition
    {
        std::size_t phase = 0;
        std::size_t step = 0;
        const char* operation = "create";
    };

    void Run(std::uint32_t seed)
    {
        std::mt19937 random(seed);
        RunPosition position;
        try
        {
            for (; position.phase < 32; ++position.phase)
            {
                position.step = 0;
                position.operation = "create";
                const std::size_t capacity = random() % 10 + 1;
                std::size_t wakes = 0;
                std::size_t expectedWakes = 0;
                std::vector<std::uint32_t> actual;
                std::vector<std::uint32_t> expected;
                std::deque<Pending> pending;
                auto dispatcher = Take(CommandDispatcher::Create(
                    [&]
                    {
                        ++wakes;
                        return Result<void>::Success();
                    },
                    capacity));

                for (; position.step < 128; ++position.step)
                {
                    const auto operation = random() % 10;
                    const auto id = static_cast<std::uint32_t>(position.step + 1);
                    const auto handler = [&, id](const InvocationContext&, std::stop_token)
                    {
                        actual.push_back(id);
                        return Result<std::uint32_t>::Success(id);
                    };
                    if (operation < 5)
                    {
                        position.operation = "submit";
                        const bool expired = operation == 0;
                        InvocationContext context;
                        if (expired)
                        {
                            context.deadline = std::chrono::steady_clock::time_point::min();
                        }
                        auto ticket =
                            dispatcher->Submit<std::uint32_t>(std::move(context), handler);
                        if (pending.size() == capacity)
                        {
                            ExpectError(ticket, ErrorCode::Unavailable, "queue_full");
                        }
                        else
                        {
                            pending.push_back({id, expired, false, Take(std::move(ticket))});
                            ++expectedWakes;
                        }
                    }
                    else if (operation < 7)
                    {
                        position.operation = "cancel";
                        if (!pending.empty())
                        {
                            auto& record = pending[random() % pending.size()];
                            Require(record.ticket.RequestCancellation() == !record.cancelled,
                                    "ticket did not follow the modeled cancellation state");
                            record.cancelled = true;
                        }
                    }
                    else if (operation < 9)
                    {
                        position.operation = "drain";
                        const std::size_t budget = random() % 5 + 1;
                        const auto count = std::min(pending.size(), budget);
                        const auto actualDrain = Take(dispatcher->Drain(budget));
                        for (std::size_t i = 0; i < count; ++i)
                        {
                            auto& record = pending.front();
                            auto outcome = record.Read();
                            if (record.cancelled)
                            {
                                ExpectError(outcome, ErrorCode::Cancelled);
                            }
                            else if (record.expired)
                            {
                                ExpectError(outcome, ErrorCode::Timeout);
                            }
                            else
                            {
                                Require(Take(std::move(outcome)) == record.id,
                                        "FIFO result changed");
                                expected.push_back(record.id);
                            }
                            pending.pop_front();
                        }
                        Require(actualDrain.processed == count &&
                                    actualDrain.workRemaining == !pending.empty(),
                                "drain report differed from pending FIFO");
                    }
                    else
                    {
                        position.operation = "invoke";
                        auto outcome = dispatcher->Invoke<std::uint32_t>({}, handler);
                        if (pending.empty())
                        {
                            Require(Take(std::move(outcome)) == id, "direct result changed");
                            expected.push_back(id);
                        }
                        else
                        {
                            ExpectError(outcome, ErrorCode::Conflict);
                        }
                    }
                    Require(wakes == expectedWakes && actual == expected,
                            "handler order or wake count differed from the model");
                }
                position.operation = "shutdown";
                if (position.phase % 2 == 0)
                {
                    Require(dispatcher->Shutdown().HasValue(), "shutdown failed");
                    const auto neverRun = [](const InvocationContext&, std::stop_token)
                    {
                        return Result<void>::Success();
                    };
                    ExpectError(dispatcher->Submit<void>({}, neverRun), ErrorCode::Unavailable,
                                "dispatcher_closed");
                    ExpectError(dispatcher->Invoke<void>({}, neverRun), ErrorCode::Unavailable,
                                "dispatcher_closed");
                    ExpectError(dispatcher->Drain(), ErrorCode::Unavailable, "dispatcher_closed");
                }
                dispatcher.reset();
                for (auto& record : pending)
                {
                    ExpectError(record.Read(), ErrorCode::Cancelled);
                }
                Require(actual == expected && wakes == expectedWakes,
                        "teardown had a callback effect");
            }
        }
        catch (const Parity::Testing::CheckFailure& failure)
        {
            const auto location = failure.Location();
            std::cerr << location.file_name() << ':' << location.line() << ": seed=" << seed
                      << " phase=" << position.phase << " step=" << position.step
                      << " operation=" << position.operation << ' ' << failure.what() << '\n';
            throw;
        }
        catch (const std::exception& failure)
        {
            std::cerr << "seed=" << seed << " phase=" << position.phase << " step=" << position.step
                      << " operation=" << position.operation << ' ' << failure.what() << '\n';
            throw;
        }
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 1)
        {
            for (const auto seed : std::array<std::uint32_t, 4>{0, 7, 42, 3986311939})
            {
                Run(seed);
            }
            return EXIT_SUCCESS;
        }
        if (argc == 2)
        {
            std::uint32_t seed{};
            const std::string_view text = argv[1];
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), seed);
            if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size())
            {
                Run(seed);
                return EXIT_SUCCESS;
            }
        }
    }
    catch (const std::exception&)
    {
        return EXIT_FAILURE;
    }
    return EXIT_FAILURE;
}
