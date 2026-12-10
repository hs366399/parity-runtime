#include <Parity/Cli/Cli.h>

#include "CliLines.h"
#include "Counter.h"
#include "ScalarAllocations.h"
#include "Test.h"
#include <array>
#include <chrono>
#include <iostream>

namespace
{
    using namespace Parity;
    using namespace Parity::Examples;
    using Parity::Testing::Require;

    template <class Work> void Measure(std::string_view name, Work work)
    {
        for (int i = 0; i < 80; ++i)
        {
            work();
        }
        constexpr int iterations = 5000;
        const auto before = Testing::ScalarAllocations();
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < iterations; ++i)
        {
            work();
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto allocations = Testing::ScalarAllocations() - before;
        std::cout << name << " iterations=" << iterations << " ns_per_iteration="
                  << std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count() /
                         iterations
                  << " owner_scalar_allocations_per_iteration="
                  << static_cast<double>(allocations) / iterations << '\n';
    }
} // namespace

int main()
{
    using namespace Parity;
    using namespace Parity::Examples;
    const auto dispatcher = CommandDispatcher::Create(
                                []
                                {
                                    return Result<void>::Success();
                                })
                                .TakeValue();
    ActionRuntime runtime(*dispatcher, {});
    CounterService counter;
    const auto scope = BindCounter(runtime.Registry(), counter).TakeValue();
    const auto principal =
        runtime.Registry().Authority()->Issue("measure", {.read = true}).TakeValue();
    const auto action =
        runtime.Registry()
            .Find<CounterNoArgumentAction>(ActionId::Parse(CounterQuery).TakeValue())
            .TakeValue();
    const InvocationContext native{"measure.query", InvocationOrigin::Human, {}, {}, {}, principal};
    const Cli::Caller cli{principal, "measure.query"};
    const std::array<std::string_view, 2> tokens{"counter", "query"};

    Measure("quoted_line",
            []
            {
                const auto line = Cli::Detail::TokenizeLine("counter increment --amount=\"7\"");
                Cli::Detail::LineTokens::Views views;
                Require(line && line->View(views).size() == 3 && views[2] == "--amount=7",
                        "CLI tokenization mismatch");
            });
    Measure("native_query",
            [&]
            {
                const auto result = action.Invoke(*dispatcher, native);
                Require(result && *result == 0, "Native Counter mismatch");
            });
    Measure("cli_query",
            [&]
            {
                const auto result = Cli::Invoke(runtime, *dispatcher, tokens, cli);
                Require(result && std::get<CounterValue>(result->data) == 0,
                        "CLI Counter mismatch");
            });
}
