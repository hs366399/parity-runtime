#ifndef PARITY_APPLICATION_ENTRY_SHUTDOWN_H
#define PARITY_APPLICATION_ENTRY_SHUTDOWN_H

#include <Parity/Core/Delegate.h>

#include <stop_token>

namespace Parity::Detail
{
    // Own process signal registration for one explicit headless Entry session.
    int RunWithHeadlessSignals(const Delegate<int(std::stop_token)>& run, int failureStatus);
} // namespace Parity::Detail

#endif
