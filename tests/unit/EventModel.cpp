#include <Parity/Core/Event.h>

#include "Test.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using Parity::Testing::Require;
    constexpr std::size_t TokenCount = 32;
    constexpr std::size_t Steps = 4096;

    class ModelRun
    {
    public:
        explicit ModelRun(std::uint32_t seed) : seed_(seed), random_(seed)
        {
            seen_.reserve(TokenCount);
            expected_.reserve(TokenCount);
            order_.reserve(TokenCount);
        }

        void Run()
        {
            for (; step_ < Steps; ++step_)
            {
                const auto source = random_() % TokenCount;
                const auto destination = random_() % TokenCount;
                switch (random_() % 5)
                {
                case 0:
                    Connect(source);
                    break;
                case 1:
                    tokens_[source].Disconnect();
                    connected_[source] = 0;
                    break;
                case 2:
                    tokens_[destination] = std::move(tokens_[source]);
                    if (source != destination)
                    {
                        connected_[destination] = std::exchange(connected_[source], 0);
                    }
                    break;
                default:
                    Broadcast(source);
                    break;
                }

                for (std::size_t index = 0; index < TokenCount; ++index)
                {
                    Check(tokens_[index].IsConnected() == (connected_[index] != 0),
                          "Connection state differed from the model");
                }
            }
        }

    private:
        void Connect(std::size_t index)
        {
            const auto id = next_++;
            auto connected = event_.Connect(
                [this, id]
                {
                    seen_.push_back(id);
                    if (id == trigger_)
                    {
                        for (std::size_t token = 0; token < TokenCount; ++token)
                        {
                            if (Removes(token))
                            {
                                tokens_[token].Disconnect();
                            }
                        }
                        if (throwOnTrigger_)
                        {
                            throw std::runtime_error("listener failed in the event model");
                        }
                    }
                });
            Check(connected.HasValue(), "Connect failed");
            tokens_[index] = std::move(*connected.TryValue());
            connected_[index] = id;
        }

        [[nodiscard]] bool Removes(std::size_t index) const noexcept
        {
            return (removeMask_ & (std::uint32_t{1} << index)) != 0;
        }

        void Broadcast(std::size_t source)
        {
            trigger_ = connected_[source];
            removeMask_ = static_cast<std::uint32_t>(random_());
            throwOnTrigger_ = random_() % 3 == 0;
            order_.assign(connected_.begin(), connected_.end());
            std::sort(order_.begin(), order_.end());
            seen_.clear();
            expected_.clear();
            bool expectedFailure = false;
            for (const auto id : order_)
            {
                if (id == 0 ||
                    std::find(connected_.begin(), connected_.end(), id) == connected_.end())
                {
                    continue;
                }
                expected_.push_back(id);
                if (id == trigger_)
                {
                    for (std::size_t token = 0; token < TokenCount; ++token)
                    {
                        if (Removes(token))
                        {
                            connected_[token] = 0;
                        }
                    }
                    if (throwOnTrigger_)
                    {
                        expectedFailure = true;
                        break;
                    }
                }
            }

            const auto result = event_.Broadcast();
            if (expectedFailure)
            {
                Check(result.TryError() &&
                          result.TryError()->Code() == Parity::ErrorCode::InternalError,
                      "Broadcast failed with an unexpected status");
            }
            else
            {
                Check(result.HasValue(), "Broadcast should succeed");
            }
            Check(seen_ == expected_, "Broadcast order or membership differed from the model");
        }

        void Check(bool condition, const char* message) const
        {
            if (!condition)
            {
                Require(false, std::string(message) + " at seed " + std::to_string(seed_) +
                                   " step " + std::to_string(step_));
            }
        }

        const std::uint32_t seed_;
        std::mt19937 random_;
        std::size_t step_ = 0;
        std::uint64_t next_ = 1;
        std::uint64_t trigger_ = 0;
        std::uint32_t removeMask_ = 0;
        bool throwOnTrigger_ = false;
        std::vector<std::uint64_t> seen_;
        std::vector<std::uint64_t> expected_;
        std::vector<std::uint64_t> order_;
        std::array<std::uint64_t, TokenCount> connected_{};
        Parity::Event<> event_;
        std::array<Parity::Connection, TokenCount> tokens_;
    };
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc <= 2, "Usage: parity_event_model [seed]");
        if (argc == 2)
        {
            std::uint32_t seed = 0;
            const std::string_view text = argv[1];
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), seed);
            Require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(),
                    "Expected a decimal uint32 seed");
            ModelRun(seed).Run();
        }
        else
        {
            for (const auto seed : {1U, 41U, 20261202U, 1346458185U})
            {
                ModelRun(seed).Run();
            }
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
