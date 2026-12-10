#include "Manifest.h"
#include "Provider.h"
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{
    using namespace Parity;
    using namespace Parity::Tools::ActionBaker;

    Result<void> Bake(const std::filesystem::path& output)
    {
        const auto actions = DescribeApplicationActions();
        if (const auto* error = actions.TryError())
        {
            return Result<void>::Failure(*error);
        }
        const auto manifest = BuildManifest(*actions);
        if (const auto* error = manifest.TryError())
        {
            return Result<void>::Failure(*error);
        }
        return PublishManifest(output, *manifest);
    }

    template <typename Char>
    int Run(int argc, Char** argv, std::basic_string_view<Char> outputOption)
    {
        if (argc != 3 || std::basic_string_view<Char>(argv[1]) != outputOption || argv[2][0] == 0)
        {
            std::cerr << "Usage: parity_action_baker --output <path>\n";
            return EXIT_FAILURE;
        }
        const auto result = Detail::GuardResult(
            [&]
            {
                return Bake(std::filesystem::path(argv[2]));
            });
        if (const auto* error = result.TryError())
        {
            std::cerr << "ActionBaker: " << error->Message() << '\n';
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
{
    return Run(argc, argv, std::wstring_view(L"--output"));
}
#else
int main(int argc, char** argv)
{
    return Run(argc, argv, std::string_view("--output"));
}
#endif
