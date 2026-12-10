#ifndef PARITY_EXAMPLES_HELLO_WORLD_H
#define PARITY_EXAMPLES_HELLO_WORLD_H

#include <Parity/Application/Application.h>

#include <iosfwd>
#include <memory>

namespace Parity::Examples
{
    [[nodiscard]] std::unique_ptr<ApplicationModule> MakeHelloWorld(std::ostream& output);
} // namespace Parity::Examples

#endif
