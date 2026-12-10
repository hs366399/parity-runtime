#ifndef PARITY_STATE_EXPORT_H
#define PARITY_STATE_EXPORT_H

#if !defined(PARITY_STATE_SHARED)
#define PARITY_STATE_API
#elif defined(_WIN32)
#if defined(PARITY_STATE_BUILDING_LIBRARY)
#define PARITY_STATE_API __declspec(dllexport)
#else
#define PARITY_STATE_API __declspec(dllimport)
#endif
#elif defined(__clang__) || defined(__GNUC__)
#define PARITY_STATE_API __attribute__((visibility("default")))
#else
#define PARITY_STATE_API
#endif

#endif
