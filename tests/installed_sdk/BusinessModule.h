#ifndef PARITY_TEST_INSTALLED_SDK_BUSINESS_MODULE_H
#define PARITY_TEST_INSTALLED_SDK_BUSINESS_MODULE_H

#include <Parity/Actions/ActionRegistry.h>

#if defined(PARITY_SDK_BUSINESS_STATIC)
#define PARITY_SDK_BUSINESS_API
#elif defined(PARITY_SDK_BUSINESS_EXPORTS)
#define PARITY_SDK_BUSINESS_API __declspec(dllexport)
#else
#define PARITY_SDK_BUSINESS_API __declspec(dllimport)
#endif

namespace Parity::Examples
{
    class BusinessModule;

    // The host owns the scope and the observation. It closes the scope before destroying the
    // module. Allocation and deallocation of the opaque instance stay in the same binary.
    extern "C" [[nodiscard]] PARITY_SDK_BUSINESS_API BusinessModule*
    ParitySdkCreateBusiness(ActionScope& scope, float& observation) noexcept;
    extern "C" PARITY_SDK_BUSINESS_API void
    ParitySdkDestroyBusiness(BusinessModule* module) noexcept;

    using CreateBusiness = decltype(&ParitySdkCreateBusiness);
    using DestroyBusiness = decltype(&ParitySdkDestroyBusiness);
} // namespace Parity::Examples

#endif
