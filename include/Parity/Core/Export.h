#ifndef PARITY_CORE_EXPORT_H
#define PARITY_CORE_EXPORT_H

#if !defined(PARITY_CORE_SHARED)
#define PARITY_CORE_API
#elif defined(_WIN32)
#if defined(PARITY_CORE_BUILDING_LIBRARY)
#define PARITY_CORE_API __declspec(dllexport)
#else
#define PARITY_CORE_API __declspec(dllimport)
#endif
#elif defined(__clang__) || defined(__GNUC__)
#define PARITY_CORE_API __attribute__((visibility("default")))
#else
#define PARITY_CORE_API
#endif

#endif
