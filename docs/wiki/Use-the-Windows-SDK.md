# Use the Windows SDK

Build and install Runtime once, then point another CMake project at the installed headers, libraries, and package files. Use the [Windows x64 toolchain](System-requirements.md) and match the SDK's MSVC compiler, architecture, build configuration, and DLL C runtime.

## Install the SDK for Hello World

1. In Windows Command Prompt at the Runtime root, configure a static SDK and build it in Release. This basic package supports the [first standalone application](First-managed-application.md).

```bat
git submodule update --init third_party/spdlog
cmake -S . -B build/sdk-hello -G "Visual Studio 18 2026" -A x64 -DPARITY_INSTALL_SDK=ON -DPARITY_BUILD_TESTS=OFF
cmake --build build/sdk-hello --config Release
```

2. Install it and check that the package file exists.

```bat
cmake --install build/sdk-hello --config Release --prefix build/sdk-hello-install
dir "build\sdk-hello-install\lib\cmake\ParityRuntime\ParityRuntimeConfig.cmake"
```

3. Save the absolute install path so CMake can find the package after you leave the Runtime root.

```bat
set "RuntimeSdk=%CD%\build\sdk-hello-install"
```

If you start a new Command Prompt, set the variable again using your actual installation directory. Replace `C:\SDKs\Parity Runtime` in the next command.

```bat
set "RuntimeSdk=C:\SDKs\Parity Runtime"
```

Use other build and install directories for a shared SDK with `-DPARITY_BUILD_SHARED=ON`. The [Entry template](../../examples/installed_sdk/entry/CMakeLists.txt) shows how to stage the matching DLLs beside a shared consumer.

## Run the SDK examples with CLI and MCP

1. From the Runtime root in Command Prompt, build and install the SDK with `CliEntry`, `ManagedMcp`, ActionBaker, and the optional Windows NTFS resource grants. Python is required for the manifest tools.

```bat
git submodule update --init third_party/spdlog third_party/cpp-httplib third_party/nlohmann-json
cmake -S . -B build/sdk-beginner -G "Visual Studio 18 2026" -A x64 -DPARITY_INSTALL_SDK=ON -DPARITY_BUILD_TESTS=OFF -DPARITY_ENABLE_CLI=ON -DPARITY_ENABLE_MCP=ON -DPARITY_INSTALL_SDK_RESOURCE_GRANTS=ON -DPARITY_BUILD_ACTION_BAKER=ON
cmake --build build/sdk-beginner --config Release
cmake --install build/sdk-beginner --config Release --prefix build/sdk-beginner-install
set "RuntimeSdk=%CD%\build\sdk-beginner-install"
```

If you already have the matching SDK, set `RuntimeSdk` to its absolute directory as shown above.

2. Change to a separate working directory in the same Command Prompt. Copy the installed example sources into a new project directory.

```bat
mkdir counter-workshop
xcopy "%RuntimeSdk%\share\Parity\examples\*" "counter-workshop" /E /I
cd counter-workshop
```

3. Configure against the installed package and build the examples.

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 "-DParityRuntime_DIR=%RuntimeSdk%/lib/cmake/ParityRuntime" -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build --config Release
```

4. Run Hello World.

```bat
build\Release\parity_hello_world.exe --headless
```

```text
Hello from Parity HelloWorld (headless)
```

5. Run native Counter.

```bat
build\Release\parity_counter.exe --headless
```

```text
Direct increment returned 4
Queued increment returned 7
Counter value is 7
```

Open Command Prompt in `build\Release` to try the [Counter CLI](Counter-CLI.md). If `parity_cli_counter.exe` is missing, check that you installed the `CliEntry` component. Use a fresh consumer build directory if you change SDKs or linkage. The examples stage required Runtime DLLs for a shared SDK.

[Build your first app](First-managed-application.md) · [Installed example quickstart](../../examples/installed_sdk/quickstart/README.md) · [Home](Home.md)
