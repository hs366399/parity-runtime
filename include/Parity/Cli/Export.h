#ifndef PARITY_CLI_EXPORT_H
#define PARITY_CLI_EXPORT_H

#if defined(_WIN32) && defined(PARITY_CLI_SHARED)
#if defined(PARITY_CLI_BUILDING_LIBRARY)
#define PARITY_CLI_API __declspec(dllexport)
#else
#define PARITY_CLI_API __declspec(dllimport)
#endif
#elif defined(PARITY_CLI_SHARED) && (defined(__GNUC__) || defined(__clang__))
#define PARITY_CLI_API __attribute__((visibility("default")))
#else
#define PARITY_CLI_API
#endif

#endif
