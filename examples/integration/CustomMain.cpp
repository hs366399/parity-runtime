#include <Parity/Application/ManagedApplication.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <utility>

namespace
{
    class Module final : public Parity::ManagedApplicationModule
    {
        Parity::Result<void> ComposeManaged(Parity::ManagedAppContext& context) override
        {
            if (!context.App().GetArguments().empty())
            {
                return Parity::Result<void>::Failure(
                    {Parity::ErrorCode::InvalidArguments, "Startup rejected by host option"});
            }
            return Parity::Result<void>::Success();
        }

        Parity::Result<Parity::ApplicationWork> TickManaged(Parity::ManagedAppContext&) override
        {
            std::cout << "Runtime: hello from the session\n";
            return Parity::Result<Parity::ApplicationWork>::Success(Parity::ApplicationWork::Stop);
        }
    };

    Parity::Result<Parity::ApplicationDefinition> CreateModule()
    {
        return Parity::Result<Parity::ApplicationDefinition>::Success(
            Parity::ApplicationDefinition{{"Custom main example"}, std::make_unique<Module>()});
    }
} // namespace

int main(int argc, char* argv[])
{
    if (argc > 2 || (argc == 2 && std::string_view(argv[1]) != "--fail-start"))
    {
        std::cerr << "Usage: parity_integration_custom_main [--fail-start]\n";
        return EXIT_FAILURE;
    }

    Parity::ApplicationArgs arguments;
    if (argc == 2)
    {
        arguments.emplace_back("fail-start");
    }

    std::cout << "Host: before Runtime\n";
    const auto result = Parity::RunApplication(
        CreateModule, Parity::ApplicationLaunchMode::Headless, std::move(arguments));
    if (!result)
    {
        std::cerr << "Host: " << result.GetError().Message() << '\n';
    }
    std::cout << "Host: after Runtime\n";
    return result ? EXIT_SUCCESS : EXIT_FAILURE;
}
