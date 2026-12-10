#include <Parity/Application/EntryPoint.h>

#include "HelloWorld.h"
#include <iostream>
#include <utility>

namespace Parity
{
    Result<ApplicationDefinition> CreateApplication()
    {
        ApplicationDefinition definition{{"Parity HelloWorld"},
                                         Examples::MakeHelloWorld(std::cout)};
        return Result<ApplicationDefinition>::Success(std::move(definition));
    }
} // namespace Parity
