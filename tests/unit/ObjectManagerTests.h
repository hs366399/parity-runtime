#ifndef PARITY_TEST_OBJECT_MANAGER_H
#define PARITY_TEST_OBJECT_MANAGER_H

namespace Parity::Testing
{
    void VerifyObjectManagerLifecycle();
    void VerifyObjectManagerReparent();
    void VerifyObjectManagerTeardown();
    void VerifyDeferredDestruction();
    void VerifyDeferredShutdown();
    void VerifyDeepDeferredDestruction();
#if defined(NDEBUG)
    void VerifyObjectManagerWrongThread();
#endif
} // namespace Parity::Testing

#endif
