#include <Parity/Application/EntryPoint.h>
#include <Parity/Application/ManagedApplication.h>
#include <Parity/Core/Log.h>
#include <Parity/Core/Version.h>

#include <iostream>

namespace Parity
{
    namespace
    {
        class EntryModule final : public ManagedApplicationModule
        {
        public:
            Result<void> ComposeManaged(ManagedAppContext&) override
            {
                return Result<void>::Success();
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext&) override
            {
                Logger::LogMessage(LogSeverity::Info, "Installed SDK example");
                std::cout << "Parity SDK " << VersionString << '\n';
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
        };
    } // namespace

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(
            ApplicationDefinition{{"Parity SDK example"}, std::make_unique<EntryModule>()});
    }
} // namespace Parity
