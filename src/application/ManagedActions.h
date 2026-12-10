#ifndef PARITY_APPLICATION_MANAGED_ACTIONS_H
#define PARITY_APPLICATION_MANAGED_ACTIONS_H

#include <Parity/Application/ManagedApplication.h>

namespace Parity::Detail
{
    // Borrowed from the process frontend. The managed session calls Stop before retiring Actions.
    class ManagedFrontend
    {
    public:
        virtual ~ManagedFrontend() = default;
        [[nodiscard]] virtual Result<ApplicationWork> Tick(ManagedAppContext& context) = 0;
        virtual void Stop() noexcept = 0;
    };

    struct ManagedActions
    {
        // Only for a synchronous owner callback of a started Application.
        [[nodiscard]] static PARITY_MANAGED_APP_API Result<void>
        Visit(ApplicationModule& module,
              const Delegate<Result<void>(ActionRuntime&, CommandDispatcher&)>& callback);
        [[nodiscard]] static PARITY_MANAGED_APP_API Result<void> Attach(ApplicationModule& module,
                                                                        ManagedFrontend& frontend);
        // Start after ordinary services and stop before retiring the shared dispatcher.
        [[nodiscard]] static PARITY_MANAGED_APP_API Result<void>
        AttachService(ManagedAppContext& context, std::unique_ptr<AppService> service);
    };
} // namespace Parity::Detail

#endif
