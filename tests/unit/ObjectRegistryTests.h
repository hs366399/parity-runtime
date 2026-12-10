#ifndef PARITY_TEST_OBJECT_REGISTRY_H
#define PARITY_TEST_OBJECT_REGISTRY_H

namespace Parity::Testing
{
    void VerifyBorrowedGenerationRetirement();
    void VerifyDeferredGenerationRetirement();
    void VerifyRegistryTeardownDiagnostics();
} // namespace Parity::Testing

#endif
