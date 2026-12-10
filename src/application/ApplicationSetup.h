#ifndef PARITY_APPLICATION_SETUP_DETAIL_H
#define PARITY_APPLICATION_SETUP_DETAIL_H

#include <Parity/Application/Application.h>

namespace Parity::Detail
{
    struct ApplicationSetup
    {
        // Run one setup callback on a started headless session before entering its ordinary loop.
        [[nodiscard]] static PARITY_APP_API Result<void>
        Run(Application& app, const Delegate<Result<void>(AppContext&, ApplicationModule&)>& setup,
            std::stop_token stop);
    };
} // namespace Parity::Detail

#endif
