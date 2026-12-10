#ifndef PARITY_FILES_EXPORT_H
#define PARITY_FILES_EXPORT_H

#if !defined(PARITY_FILES_SHARED)
#define PARITY_FILES_API
#elif defined(_WIN32)
#if defined(PARITY_FILES_BUILDING_LIBRARY)
#define PARITY_FILES_API __declspec(dllexport)
#else
#define PARITY_FILES_API __declspec(dllimport)
#endif
#elif defined(__clang__) || defined(__GNUC__)
#define PARITY_FILES_API __attribute__((visibility("default")))
#else
#define PARITY_FILES_API
#endif

#endif
