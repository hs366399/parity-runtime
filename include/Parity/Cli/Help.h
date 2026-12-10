#ifndef PARITY_CLI_HELP_H
#define PARITY_CLI_HELP_H

#include <Parity/Cli/Cli.h>

#include <string>

namespace Parity::Cli
{
    // Owner-thread, authorized discovery. Supply only command words for detailed help.
    // An empty command lists the accessible catalog without calling availability hooks.
    [[nodiscard]] PARITY_CLI_API Result<std::string>
    FormatHelp(const ActionRegistry& registry, const Caller& caller, std::string_view program,
               std::span<const std::string_view> command = {});
} // namespace Parity::Cli

#endif
