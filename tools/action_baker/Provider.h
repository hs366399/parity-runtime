#ifndef PARITY_TOOLS_ACTION_BAKER_PROVIDER_H
#define PARITY_TOOLS_ACTION_BAKER_PROVIDER_H

#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Core/Result.h>

#include <vector>

namespace Parity::Tools::ActionBaker
{
    // Define once in the application-specific host executable.
    [[nodiscard]] Result<std::vector<ActionDescriptor>> DescribeApplicationActions();
} // namespace Parity::Tools::ActionBaker

#endif
