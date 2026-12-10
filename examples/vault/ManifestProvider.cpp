#if __has_include(<Parity/Tools/ActionBaker/Provider.h>)
#include <Parity/Tools/ActionBaker/Provider.h>
#else
#include "Provider.h"
#endif
#include "VaultSurface.h"

namespace Parity::Tools::ActionBaker
{
    Result<std::vector<ActionDescriptor>> DescribeApplicationActions()
    {
        return ExtractActionDescriptors(Vault::Bindings);
    }
} // namespace Parity::Tools::ActionBaker
