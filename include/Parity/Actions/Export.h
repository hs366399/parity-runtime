#ifndef PARITY_ACTIONS_EXPORT_H
#define PARITY_ACTIONS_EXPORT_H

#if !defined(PARITY_ACTIONS_SHARED)
#define PARITY_ACTIONS_API
#elif defined(_WIN32)
#if defined(PARITY_ACTIONS_BUILDING_LIBRARY)
#define PARITY_ACTIONS_API __declspec(dllexport)
#else
#define PARITY_ACTIONS_API __declspec(dllimport)
#endif
#elif defined(__clang__) || defined(__GNUC__)
#define PARITY_ACTIONS_API __attribute__((visibility("default")))
#else
#define PARITY_ACTIONS_API
#endif

#endif
