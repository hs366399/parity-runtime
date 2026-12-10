#include "HelloWorld.h"

#include <Parity/Application/ManagedApplication.h>

#include <ostream>
#include <utility>

namespace Parity::Examples
{
    namespace
    {
        class HelloWorld final : public ManagedApplicationModule
        {
        public:
            explicit HelloWorld(std::ostream& output) : output_(output)
            {
            }

            Result<void> ComposeManaged(ManagedAppContext&) override
            {
                return Result<void>::Success();
            }

            Result<ApplicationWork> TickManaged(ManagedAppContext&) override
            {
                output_ << "Hello from Parity HelloWorld (headless)" << std::endl;
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }

        private:
            std::ostream& output_;
        };
    } // namespace

    std::unique_ptr<ApplicationModule> MakeHelloWorld(std::ostream& output)
    {
        return std::make_unique<HelloWorld>(output);
    }
} // namespace Parity::Examples
