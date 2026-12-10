#ifndef PARITY_TEST_DELEGATE_EVENT_H
#define PARITY_TEST_DELEGATE_EVENT_H

namespace Parity::Testing
{
    void VerifyDelegate();
    void VerifyEventArguments();
    void VerifyEventConnections();
    void VerifyEventDispatch();
    void VerifyEventRetirement();
    void VerifyManagedEventLifetime();
    void VerifyManagedEventDispatch();
#if defined(NDEBUG)
    void VerifyEventWrongThread();
#endif
} // namespace Parity::Testing

#endif
