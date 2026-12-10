#ifndef PARITY_CLI_OUTPUT_H
#define PARITY_CLI_OUTPUT_H

#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Actions/ActionValue.h>
#include <Parity/Cli/Export.h>
#include <Parity/Core/Result.h>

#include <cstddef>
#include <string>

namespace Parity::Cli
{
    inline constexpr std::size_t MaxOutputBytes = 64 * 1024;

    enum class OutputMode
    {
        Human,
        Json,
    };

    enum class ExitStatus : int
    {
        Success = 0,
        Usage = 2,
        Denied = 3,
        Failed = 4,
        PublicationFailed = 5,
        Cancelled = 130,
    };

    // A complete bounded response, including the final LF. The caller owns publication.
    [[nodiscard]] PARITY_CLI_API Result<std::string>
    FormatResult(const ActionValue& value, OutputMode mode,
                 ActionValueKind declaredKind = ActionValueKind::Invalid);
    // Public diagnostics never reflect user-provided error text or details.
    [[nodiscard]] PARITY_CLI_API Result<std::string> FormatError(const Error& error,
                                                                 OutputMode mode);
    [[nodiscard]] PARITY_CLI_API ExitStatus StatusForError(ErrorCode code) noexcept;
} // namespace Parity::Cli

#endif
