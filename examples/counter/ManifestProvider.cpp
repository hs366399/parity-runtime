#include "Counter.h"
#include "Provider.h"

namespace Parity::Tools::ActionBaker
{
    Result<std::vector<ActionDescriptor>> DescribeApplicationActions()
    {
        return Examples::DescribeCounterActions();
    }
} // namespace Parity::Tools::ActionBaker
