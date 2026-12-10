#ifndef PARITY_TESTS_CLI_FIXTURE_H
#define PARITY_TESTS_CLI_FIXTURE_H

#include <Parity/Cli/Cli.h>

#include "Test.h"
#include <initializer_list>
#include <string>
#include <utility>

namespace Parity::Testing::CliFixture
{
    template <typename T> T Take(Result<T> result)
    {
        if (!result)
        {
            const auto& error = result.GetError();
            throw std::runtime_error(std::string(error.Reason().value_or(error.Message())));
        }
        return std::move(result).TakeValue();
    }

    template <typename T>
    void ErrorIs(const Result<T>& result, ErrorCode code, std::string_view reason = {},
                 std::source_location location = std::source_location::current())
    {
        Require(!result && result.GetError().Code() == code &&
                    (reason.empty() || result.GetError().Reason() == reason),
                result ? "Expected failure"
                       : result.GetError().Reason().value_or(result.GetError().Message()),
                location);
    }

    inline Result<ActionValue> Invoke(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                                      const Cli::Caller& caller,
                                      std::initializer_list<std::string_view> tokens)
    {
        return Cli::Invoke(runtime, dispatcher, {tokens.begin(), tokens.size()}, caller);
    }

    inline Result<CommandTicket<ActionValue>> Submit(ActionRuntime& runtime,
                                                     CommandDispatcher& dispatcher,
                                                     const Cli::Caller& caller,
                                                     std::initializer_list<std::string_view> tokens)
    {
        return Cli::Submit(runtime, dispatcher, {tokens.begin(), tokens.size()}, caller);
    }

    inline auto MakeDispatcher(std::size_t capacity = CommandDispatcher::DefaultCapacity)
    {
        return Take(CommandDispatcher::Create(
            []
            {
                return Result<void>::Success();
            },
            capacity));
    }
} // namespace Parity::Testing::CliFixture

#endif
