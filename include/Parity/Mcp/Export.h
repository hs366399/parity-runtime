#ifndef PARITY_MCP_EXPORT_H
#define PARITY_MCP_EXPORT_H

#if !defined(PARITY_MCP_SHARED)
#define PARITY_MCP_API
#elif defined(_WIN32)
#if defined(PARITY_MCP_BUILDING_LIBRARY)
#define PARITY_MCP_API __declspec(dllexport)
#else
#define PARITY_MCP_API __declspec(dllimport)
#endif
#elif defined(__clang__) || defined(__GNUC__)
#define PARITY_MCP_API __attribute__((visibility("default")))
#else
#define PARITY_MCP_API
#endif

#endif
