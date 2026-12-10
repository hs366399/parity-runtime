#ifndef PARITY_CLI_INTERACTIVE_DETAIL_H
#define PARITY_CLI_INTERACTIVE_DETAIL_H

#include <Parity/Cli/Entry.h>
#include <Parity/Cli/Output.h>

namespace Parity::Cli::Detail
{
    [[nodiscard]] ExitStatus RunInteractive(const EntryOptions& options, ApplicationArgs arguments,
                                            std::stop_token stop);
} // namespace Parity::Cli::Detail

#endif
