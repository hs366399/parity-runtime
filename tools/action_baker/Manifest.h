#ifndef PARITY_TOOLS_ACTION_BAKER_MANIFEST_H
#define PARITY_TOOLS_ACTION_BAKER_MANIFEST_H

#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Core/Result.h>

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace Parity::Tools::ActionBaker
{
    [[nodiscard]] Result<std::string> BuildManifest(std::span<const ActionDescriptor> actions);
    [[nodiscard]] Result<void> PublishManifest(const std::filesystem::path& output,
                                               std::string_view manifest);
} // namespace Parity::Tools::ActionBaker

#endif
