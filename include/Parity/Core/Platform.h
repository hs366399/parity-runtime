#ifndef PARITY_CORE_PLATFORM_H
#define PARITY_CORE_PLATFORM_H

#if defined(__APPLE__) && defined(__MACH__)
#include <TargetConditionals.h>
#endif

namespace Parity
{
    enum class Platform
    {
        Unknown,
        Windows,
        Linux,
        MacOS,
    };

#if defined(_WIN32)
    inline constexpr Platform CurrentPlatform = Platform::Windows;
#elif defined(__linux__) && !defined(__ANDROID__)
    inline constexpr Platform CurrentPlatform = Platform::Linux;
#elif defined(TARGET_OS_OSX) && TARGET_OS_OSX
    inline constexpr Platform CurrentPlatform = Platform::MacOS;
#else
    inline constexpr Platform CurrentPlatform = Platform::Unknown;
#endif
} // namespace Parity

#endif
