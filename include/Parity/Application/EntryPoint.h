#ifndef PARITY_APPLICATION_ENTRY_POINT_H
#define PARITY_APPLICATION_ENTRY_POINT_H

#include <Parity/Application/Application.h>

namespace Parity
{
    // The consuming executable supplies this definition factory when linking Parity::Entry.
    // Use ApplicationDefinition::createLoop for optional initialization that headless launch
    // skips.
    [[nodiscard]] Result<ApplicationDefinition> CreateApplication();
} // namespace Parity

#endif
