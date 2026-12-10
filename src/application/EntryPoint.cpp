#include <Parity/Application/EntryPoint.h>
#include <Parity/Core/Log.h>

#include "EntryArguments.h"
#include "EntryShutdown.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#include <Windows.h>
#include <shellapi.h>
#endif

namespace
{
    using Parity::Detail::ForwardedArgument;
    using Parity::Detail::InputCharacter;
    using Parity::Detail::IsOption;
    using Parity::Detail::ReadToken;

    constexpr std::size_t MaxOptionBytes = 64;
    constexpr char Usage[] = "Usage: application [--headless] [-- application-arguments...]\n"
                             "       application --help\n";

    int InvalidUsage()
    {
        std::fputs("Invalid application arguments.\n", stderr);
        std::fputs(Usage, stderr);
        return EXIT_FAILURE;
    }
    std::optional<bool> HeadlessEnvironment() noexcept
    {
#if defined(_WIN32)
        wchar_t value[2]{};
        SetLastError(ERROR_SUCCESS);
        const DWORD length = GetEnvironmentVariableW(L"PARITY_HEADLESS", value, 2);
        if (length == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        {
            return false;
        }
        if (length == 1 && (value[0] == L'0' || value[0] == L'1'))
        {
            return value[0] == L'1';
        }
#else
        const char* value = std::getenv("PARITY_HEADLESS");
        if (!value)
        {
            return false;
        }
        if ((value[0] == '0' || value[0] == '1') && value[1] == '\0')
        {
            return value[0] == '1';
        }
#endif
        return std::nullopt;
    }

    int RunConsole(Parity::ApplicationLaunchMode mode, std::stop_token stop,
                   Parity::ApplicationArgs args)
    {
        const auto result = Parity::RunApplication(Parity::CreateApplication, mode, std::move(args),
                                                   std::move(stop));
        if (const auto* error = result.TryError())
        {
            PR_LOG_ERROR(error->Message());
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
} // namespace

static int Launch(int argc, InputCharacter* argv[])
{
    using Limits = Parity::ApplicationArgumentLimits;
    bool headless = false;
    int firstArgument = 1;
    if (argc > firstArgument)
    {
        const auto option = ReadToken(argv[firstArgument], MaxOptionBytes);
        if (!option)
        {
            return InvalidUsage();
        }
        if (IsOption(*option, "--help") && argc == 2)
        {
            std::fputs(Usage, stdout);
            return EXIT_SUCCESS;
        }
        if (IsOption(*option, "--headless"))
        {
            headless = true;
            ++firstArgument;
        }
    }
    if (argc > firstArgument)
    {
        const auto separator = ReadToken(argv[firstArgument++], MaxOptionBytes);
        if (!separator || !IsOption(*separator, "--") ||
            static_cast<std::size_t>(argc - firstArgument) > Limits::Count)
        {
            return InvalidUsage();
        }
    }

    const auto environment = HeadlessEnvironment();
    if (!environment)
    {
        std::fputs("Invalid PARITY_HEADLESS. Expected 0 or 1.\n", stderr);
        return EXIT_FAILURE;
    }
    try
    {
        Parity::ApplicationArgs args;
        std::size_t remaining = Limits::TotalBytes;
        for (int i = firstArgument; i < argc; ++i)
        {
            const auto text = ReadToken(argv[i], Limits::BytesPerArgument);
            const auto limit =
                remaining < Limits::BytesPerArgument ? remaining : Limits::BytesPerArgument;
            auto argument = text ? ForwardedArgument(*text, limit) : std::nullopt;
            if (!argument)
            {
                return InvalidUsage();
            }
            remaining -= argument->size();
            args.push_back(std::move(*argument));
        }
        if (headless || *environment)
        {
            return Parity::Detail::RunWithHeadlessSignals(
                [&args](std::stop_token stop)
                {
                    return RunConsole(Parity::ApplicationLaunchMode::Headless, std::move(stop),
                                      std::move(args));
                },
                EXIT_FAILURE);
        }
        return RunConsole(Parity::ApplicationLaunchMode::Default, {}, std::move(args));
    }
    catch (...)
    {
        PR_LOG_ERROR("Application could not report an error");
        return EXIT_FAILURE;
    }
}

static int LaunchProcess(int argc, InputCharacter* argv[])
{
#if defined(PARITY_CLI_ENTRY)
    if (const auto cli = Parity::Detail::TryLaunchCliEntry(argc, argv))
    {
        return *cli;
    }
#endif
    return Launch(argc, argv);
}

#if defined(_WIN32)
int main()
{
    int count = 0;
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(
        CommandLineToArgvW(GetCommandLineW(), &count), LocalFree);
    if (!arguments)
    {
        return InvalidUsage();
    }
    return LaunchProcess(count, arguments.get());
}
#else
int main(int argc, char* argv[])
{
    return LaunchProcess(argc, argv);
}
#endif
