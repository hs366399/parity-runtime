# Use your own main()

Keep your executable's startup, argument parsing, and exit codes. In this example the host calls `RunApplication()` for one blocking Runtime session, then continues its own shutdown. Use this path for a tool that can wait for the session to finish. If an existing event loop needs to keep processing events during the session, use the [host-owned loop](Host-owned-event-loop.md).

## Try the example

From the Runtime checkout, run the example with the [launcher prerequisites](System-requirements.md).

**Windows (Command Prompt)**

```bat
RunExamples.bat --example integration-custom-main
```

**Linux (Bash)**

```bash
./RunExamples.sh --example integration-custom-main
```

```text
Host: before Runtime
Runtime: hello from the session
Host: after Runtime
```

The first and last lines are from the host's `main()`. The middle line is from one Runtime owner turn. [Full C++ source](../../examples/integration/CustomMain.cpp) · [CMake project](../../examples/integration/CMakeLists.txt)

## Build both examples with an installed SDK

In Command Prompt, set `%RuntimeSdk%` as shown in [Use the Windows SDK](Use-the-Windows-SDK.md). Use the Windows x64 MSVC Release SDK and its matching compiler. From the Runtime checkout, copy the self-contained example project to a new directory beside the checkout. This directory will contain the complete sources for both ownership lessons and can build with just the installed Runtime package.

```bat
mkdir "..\parity-integration"
xcopy "examples\integration\*" "..\parity-integration" /E /I
cd /d "..\parity-integration"
```

From the copied project, configure against the installed SDK, build both examples and run the blocking host.

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 "-DParityRuntime_DIR=%RuntimeSdk%/lib/cmake/ParityRuntime" -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build --config Release
build\Release\parity_integration_custom_main.exe
```

The project requests the installed `ManagedApp` component and links `Parity::ManagedApp`. Both examples define `main()`, so they can use the module and lifecycle APIs directly. The CMake example stages required DLLs beside each executable for the shared Windows SDK. Use separate consumer build directories for static and shared SDKs.

## Follow the execution

1. The host parses its own option. It turns the recognized `--fail-start` flag into a known ASCII application argument. In a real host, convert arbitrary platform arguments to UTF-8 before building the owned `ApplicationArgs` vector. This example transfers only the value it understands.
2. The host passes `CreateModule`, headless mode and the owned arguments to `RunApplication()`. `CreateModule` is an ordinary function matching `ApplicationFactory`. The framework-owned entry convention uses a specifically named `Parity::CreateApplication()` instead.
3. Runtime starts the session, composes the module and drives its owner turns until stop or failure. The module requests stop after printing the greeting.
4. The host inspects the returned `Result<void>`, writes any error to stderr, and maps the result to its own exit status.

```cpp
const auto result = Parity::RunApplication(
    CreateModule, Parity::ApplicationLaunchMode::Headless, std::move(arguments));
```

Treat this call as a blocking boundary. Work in the host's current thread resumes after Runtime has closed the session. See [Application lifecycle](Application-lifecycle.md) for startup and shutdown ownership.

## Try a failure

From the standalone project directory, run the deliberately failing startup path.

```bat
build\Release\parity_integration_custom_main.exe --fail-start
echo %ERRORLEVEL%
```

The host reports `Host: Startup rejected by host option` on stderr and returns a nonzero status. The Runtime greeting is skipped because composition failed. The host still prints its after-session line. From the Runtime checkout the equivalent launcher command is `RunExamples.bat --example integration-custom-main -- --fail-start`.

If the linker reports a second `main()`, check whether the executable still links `Parity::Entry` or `Parity::CliEntry`. For SDK selection or lifecycle failures, see [Troubleshooting](Troubleshooting.md).

[Integration models](Choose-your-integration-model.md) · [Next: Host-owned event loop](Host-owned-event-loop.md) · [Examples](Examples.md)
