#ifndef PARITY_APPLICATION_EXPORT_H
#define PARITY_APPLICATION_EXPORT_H

#if !defined(PARITY_APP_SHARED)
#define PARITY_APP_API
#elif defined(_WIN32)
#if defined(PARITY_APP_BUILDING_LIBRARY)
#define PARITY_APP_API __declspec(dllexport)
#else
#define PARITY_APP_API __declspec(dllimport)
#endif
#elif defined(__clang__) || defined(__GNUC__)
#define PARITY_APP_API __attribute__((visibility("default")))
#else
#define PARITY_APP_API
#endif

#endif
