#include "HelloWorld.h"
#include <cstdlib>
#include <iostream>

int main()
{
    const auto ran = Parity::RunApplication(
        []
        {
            return Parity::Result<Parity::ApplicationDefinition>::Success(
                Parity::ApplicationDefinition{{"Parity custom main"},
                                              Parity::Examples::MakeHelloWorld(std::cout)});
        },
        Parity::ApplicationLaunchMode::Headless, {});
    return ran ? EXIT_SUCCESS : EXIT_FAILURE;
}
