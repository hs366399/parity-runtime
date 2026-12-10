#include <Parity/Core/Event.h>

#include "PeakMemory.h"
#include "Test.h"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <new>
#include <numeric>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

#if defined(NDEBUG)
namespace
{
    thread_local std::size_t allocations = 0;
}

void* operator new(std::size_t size)
{
    if (auto* storage = std::malloc(size == 0 ? 1 : size))
    {
        ++allocations;
        return storage;
    }
    throw std::bad_alloc();
}

void operator delete(void* storage) noexcept
{
    std::free(storage);
}

void operator delete(void* storage, std::size_t) noexcept
{
    std::free(storage);
}

namespace
{
    using namespace Parity;
    using Parity::Testing::Require;
    using Clock = std::chrono::steady_clock;
    constexpr std::uint32_t Seed = 1346458185;

    Connection Read(Result<Connection> result)
    {
        Require(result.HasValue(), "Event subscription failed");
        return std::move(result).TakeValue();
    }

    double Nanoseconds(Clock::time_point start, std::size_t count)
    {
        return std::chrono::duration<double, std::nano>(Clock::now() - start).count() /
               static_cast<double>(count);
    }

    void Events(std::size_t size, std::string_view order)
    {
        Event<std::size_t> event;
        std::vector<std::size_t> indices(size);
        std::vector<Connection> connections;
        std::size_t observed = 0;
        connections.reserve(size);
        std::iota(indices.begin(), indices.end(), std::size_t(0));
        if (order == "reverse")
        {
            std::ranges::reverse(indices);
        }
        else if (order == "random")
        {
            std::mt19937 random(Seed);
            for (std::size_t last = size - 1; last != 0; --last)
            {
                const auto other = static_cast<std::size_t>(random()) % (last + 1);
                std::swap(indices[last], indices[other]);
            }
        }
        const auto allocationStart = allocations;
        const auto first = Clock::now();
        for (std::size_t i = 0; i < size; ++i)
        {
            connections.emplace_back(Read(event.Connect(
                [&](std::size_t value)
                {
                    observed += value;
                })));
        }
        const auto creation = Nanoseconds(first, size);
        const auto bindAllocations = allocations - allocationStart;
        const auto beforeBroadcast = Clock::now();
        for (std::size_t i = 0; i < 64; ++i)
        {
            Require(event.Broadcast(1).HasValue(), "Broadcast failed");
        }
        const auto delivery = Nanoseconds(beforeBroadcast, 64 * size);
        Require(observed == 64 * size, "Lost listener deliveries");
        const auto start = Clock::now();
        for (const auto index : indices)
        {
            connections[index].Disconnect();
        }
        const auto disposal = Nanoseconds(start, size);
        Require(event.Broadcast(1).HasValue() && observed == 64 * size,
                "Retired listener still receives deliveries");
        std::cout << "case=" << order << " listeners=" << size << " connect_ns=" << creation
                  << " bind_allocations=" << bindAllocations
                  << " broadcast_listener_ns=" << delivery
                  << " disconnect_ms=" << disposal * static_cast<double>(size) / 1e6 << '\n';
    }

    void Churn(std::size_t size)
    {
        std::size_t released = 0;
        std::size_t calls = 0;
        Event<> event;
        std::vector<Connection> tokens;
        tokens.reserve(size);
        std::mt19937 random(Seed);
        const auto makeListener = [&]()
        {
            std::shared_ptr<std::size_t> capture(&released,
                                                 [](std::size_t* count)
                                                 {
                                                     ++*count;
                                                 });
            return Read(event.Connect(
                [&, hold = std::move(capture)]
                {
                    (void)hold;
                    ++calls;
                }));
        };
        auto driver = Read(event.Connect(
            [&]
            {
                for (auto& token : tokens)
                {
                    token.Disconnect();
                }
            }));
        for (std::size_t i = 0; i < size; ++i)
        {
            tokens.push_back(makeListener());
        }

        const auto beforeChurn = Clock::now();
        for (std::size_t i = 0; i < size; ++i)
        {
            const auto index = static_cast<std::size_t>(random()) % size;
            tokens[index].Disconnect();
            tokens[index] = makeListener();
        }
        const auto churn = Nanoseconds(beforeChurn, size);
        Require(released == size, "Churn did not reclaim captures immediately");
        const auto beforeBatch = Clock::now();
        Require(event.Broadcast().HasValue(), "Batched disconnection failed");
        const auto batch = Nanoseconds(beforeBatch, size);
        Require(driver.IsConnected() && released == 2 * size && calls == 0,
                "Batched retirement did not reclaim and skip all listeners");
        std::cout << "case=churn listeners=" << size << " replace_ns=" << churn
                  << " batch_listener_ns=" << batch << '\n';
    }

    void Small()
    {
        constexpr std::size_t count = 100000;
        std::size_t hits = 0;
        const auto allocationStart = allocations;
        const auto start = Clock::now();
        for (std::size_t i = 0; i < count; ++i)
        {
            Event<> event;
            auto first = Read(event.Connect(
                [&]
                {
                    ++hits;
                }));
            auto second = Read(event.Connect(
                [&]
                {
                    ++hits;
                }));
            Require(event.Broadcast().HasValue(), "Small-event broadcast failed");
        }
        const auto elapsed = Nanoseconds(start, count);
        const auto used = allocations - allocationStart;
        Require(hits == 2 * count, "Lost small-event deliveries");
        std::cout << "case=small listeners=2 iterations=" << count << " lifecycle_ns=" << elapsed
                  << " allocations_per_event="
                  << static_cast<double>(used) / static_cast<double>(count)
                  << " connection_bytes=" << sizeof(Connection)
                  << " event_bytes=" << sizeof(Event<>) << '\n';
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        std::cout << "revision=" << (argc == 2 ? argv[1] : "unrecorded") << " seed=" << Seed
                  << '\n';
        for (const auto size : {1024U, 4096U, 16384U})
        {
            for (const auto order : {"ascending", "reverse", "random"})
            {
                Events(size, order);
            }
            Churn(size);
        }
        Small();
        if (const auto peak = Testing::PeakResidentBytes())
        {
            std::cout << "peak_resident_bytes=" << *peak << '\n';
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& failure)
    {
        std::cerr << failure.what() << '\n';
        return EXIT_FAILURE;
    }
}
#else
int main()
{
    std::cerr << "Build this opt-in benchmark in Release.\n";
    return EXIT_FAILURE;
}
#endif
