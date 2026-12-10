#ifndef PARITY_CLI_HELP_DETAIL_H
#define PARITY_CLI_HELP_DETAIL_H

#include <Parity/Cli/Help.h>

namespace Parity::Cli::Detail
{
    [[nodiscard]] PARITY_CLI_API Result<std::string>
    FormatInteractiveHelp(const ActionRegistry& registry, const Caller& caller,
                          std::string_view program, std::span<const std::string_view> command = {});
} // namespace Parity::Cli::Detail

#endif
