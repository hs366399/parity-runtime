#ifndef PARITY_CLI_CLI_H
#define PARITY_CLI_CLI_H

#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Cli/Export.h>

#include <span>
#include <stop_token>
#include <string_view>

namespace Parity::Cli
{
    struct Caller
    {
        ActionPrincipal principal;
        std::string_view invocationId;
    };

    // Both functions run on the Runtime owner thread. Tokens exclude the executable name.
    // Invoke also requires an idle dispatcher. Submit owns the inputs needed by its ticket.
    [[nodiscard]] PARITY_CLI_API Result<ActionValue>
    Invoke(ActionRuntime& runtime, CommandDispatcher& dispatcher,
           std::span<const std::string_view> tokens, const Caller& caller,
           std::stop_token stop = {});

    [[nodiscard]] PARITY_CLI_API Result<CommandTicket<ActionValue>>
    Submit(ActionRuntime& runtime, CommandDispatcher& dispatcher,
           std::span<const std::string_view> tokens, const Caller& caller);
} // namespace Parity::Cli

#endif
