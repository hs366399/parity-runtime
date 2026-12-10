#include "Provider.h"
#include "ViewFixtureDefinition.h"

namespace Parity::Tools::ActionBaker
{
    Result<std::vector<ActionDescriptor>> DescribeApplicationActions()
    {
        return ExtractActionDescriptors(Testing::SetViewFixtureLevel);
    }
} // namespace Parity::Tools::ActionBaker
