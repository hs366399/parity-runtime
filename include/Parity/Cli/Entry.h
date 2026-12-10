#ifndef PARITY_CLI_ENTRY_H
#define PARITY_CLI_ENTRY_H

#include <Parity/Actions/ActionAuthority.h>
#include <Parity/Actions/ActionValue.h>
#include <Parity/Application/EntryPoint.h>

#include <string_view>

namespace Parity::Cli
{
    struct OneShotCompletion
    {
        ActionValue* value = nullptr;
        bool complete = false;
        bool failed = false;
    };

    struct EntryOptions
    {
        std::string_view program;
        std::string_view principalId;
        ActionGrants grants;
        // An optional application hook may keep its managed loop alive for an admitted job.
        // The output slot is valid through module shutdown and is written on the owner.
        Result<bool> (*continueOneShot)(ApplicationModule&, OneShotCompletion&) = nullptr;
    };

    // The executable supplies this and Parity::CreateApplication when linking Parity::CliEntry.
    // Use configuration-owned text with process lifetime and explicit local grants.
    [[nodiscard]] EntryOptions ConfigureEntry() noexcept;
} // namespace Parity::Cli

#endif
