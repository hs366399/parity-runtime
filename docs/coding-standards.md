# C++ coding standards

## Formatting

The [root `.clang-format`](../.clang-format) is authoritative for implementation and review. Use clang-format **22.1.3**. The configuration uses an LLVM base with the following Parity conventions.

- Use Allman braces for namespaces, types, functions, constructors, destructors, lambda bodies, and control-flow blocks. Put block braces on their own lines, with closing punctuation and namespace comments on the closing-brace line. Initializer lists and other non-block expressions may use inline braces.
- Indent with four spaces and no tabs. Indent the contents of every namespace, including nested namespaces. Align `public`, `protected`, and `private` with the opening brace of their class. Indent members one level from the class declaration.
- Keep ordinary function bodies and control-flow blocks on multiple lines. Use one blank line between logical sections where it helps readability. Keep namespace boundaries free of padding. The formatter keeps at most one consecutive blank line.
- Retain the 100-column limit and avoid unnecessary wrapping. Use type-aligned pointers such as `Object* object`. The corresponding header comes first, followed by Parity headers and then other includes, with alphabetical sorting in each group.

```cpp
namespace Parity
{
    void ObjectManager::FinishDispatch() noexcept
    {
        dispatching_ = false;
        DrainPending();
    }
} // namespace Parity
```

From the Runtime checkout, run the formatter and its non-mutating check through a configured preset.

**Windows (Command Prompt)**

```bat
cmake --build --preset win-debug --target parity_format
cmake --build --preset win-debug --target parity_format_check
```

**Linux (Bash)**

```bash
cmake --build --preset portable-core-debug --target parity_format
cmake --build --preset portable-core-debug --target parity_format_check
```

If CMake cannot find the approved executable, pass `-DPARITY_CLANG_FORMAT_EXECUTABLE=<path-to-clang-format>` when configuring. The targets scan owned C++ headers and sources under `include/`, `src/`, `tools/`, `examples/`, and `tests/`. Keep generated, vendored, and build output in their dedicated directories so the targets exclude them.

## Naming and headers

- Use `PascalCase` for types and functions, `lowerCamelCase` for variables, and a trailing underscore for private data members, as in `objectCount_`.
- Use `.h` for public headers and `.cpp` for C++ implementations. When a source file has a corresponding header, use the same basename.
- Place public headers under `include/Parity/` and include them as `<Parity/Module/Header.h>`. Keep headers self-contained and include the declarations they use.
- Use `Parity::` for public C++ APIs, `parity_` for CMake targets, and `PARITY_` for framework macros and build options. The owner-approved logging macros use `PR_LOG_`.

## Ownership and errors

- Use C++20, RAII, and unique ownership for owned objects. Use views and references only with a clear lifetime. Keep Core, action dispatch, and rendering dependencies within the boundaries in the project plan.
- Use assertions for programmer errors and result values for operational failures. Catch and translate exceptions at DLL and transport boundaries. Error results carry a stable code, a human-readable message, optional safe details, and an optional machine-readable reason. The native SDK enables exceptions and local checked RTTI.

## Tests

Use `Require` from `tests/unit/Test.h` for unit test expectations. It reports failures with the caller's source location in Debug and Release. Register each named test with CTest under the `unit` label. Keep `parity_smoke` under `smoke` for direct milestone verification.
