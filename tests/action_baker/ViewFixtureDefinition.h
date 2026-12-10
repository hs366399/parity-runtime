#ifndef PARITY_TESTS_VIEW_FIXTURE_DEFINITION_H
#define PARITY_TESTS_VIEW_FIXTURE_DEFINITION_H

#include <Parity/Actions/ActionDefinition.h>

namespace Parity::Testing
{
    inline constexpr ActionDefinition<void(float)> SetViewFixtureLevel{
        "fixture.level",
        "Set the fixture level",
        ActionRisk::MutateReversible,
        {ActionParameter{"level", ActionNumericRange{0.0f, 1.0f}}}};
} // namespace Parity::Testing

#endif
