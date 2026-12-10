#ifndef PARITY_CLI_INVOCATION_H
#define PARITY_CLI_INVOCATION_H

#include <Parity/Cli/Cli.h>

#include "CliOutput.h"

namespace Parity::Cli::Detail
{
    struct InvocationStatus
    {
        FailureSource source = FailureSource::Operation;
        bool actionCompleted = false;
        ActionValueKind result = ActionValueKind::Invalid;
    };

    // Synchronous Entry bridge. Phase and completion come from the dispatcher and parser.
    [[nodiscard]] PARITY_CLI_API Result<ActionValue>
    InvokeForOutput(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                    std::span<const std::string_view> tokens, const Caller& caller,
                    InvocationStatus& status, std::stop_token stop);

    [[nodiscard]] PARITY_CLI_API Result<CommandCancellation>
    SubmitForOutput(ActionRuntime& runtime, CommandDispatcher& dispatcher,
                    std::span<const std::string_view> tokens, const Caller& caller,
                    InvocationStatus& status, std::stop_token stop,
                    Delegate<void(CommandOutcome<ActionValue>&)> completion);
} // namespace Parity::Cli::Detail

#endif
