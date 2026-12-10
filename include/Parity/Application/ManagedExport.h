#ifndef PARITY_APPLICATION_MANAGED_EXPORT_H
#define PARITY_APPLICATION_MANAGED_EXPORT_H

#if defined(_WIN32) && defined(PARITY_MANAGED_APP_SHARED)
#if defined(PARITY_MANAGED_APP_BUILDING_LIBRARY)
#define PARITY_MANAGED_APP_API __declspec(dllexport)
#else
#define PARITY_MANAGED_APP_API __declspec(dllimport)
#endif
#elif defined(PARITY_MANAGED_APP_SHARED) && (defined(__GNUC__) || defined(__clang__))
#define PARITY_MANAGED_APP_API __attribute__((visibility("default")))
#else
#define PARITY_MANAGED_APP_API
#endif

#if defined(_WIN32)
#define PARITY_MANAGED_APP_TYPE_API
#else
#define PARITY_MANAGED_APP_TYPE_API PARITY_MANAGED_APP_API
#endif

#endif
