# Installed Windows Runtime SDK

Install this opt-in package from a pinned Runtime checkout with native Windows x64 MSVC, the default DLL CRT and CMake 3.25 or later. The Visual Studio 2026 generator in these commands requires CMake 4.2 or later. Use the same MSVC compiler version and configuration in the producer and consumer. Use a fresh dedicated prefix for each configuration, linkage and feature set.

## Produce the SDK

From the Runtime root in Windows Command Prompt, build into dedicated directories. Replace the example installation paths with writable locations for the SDK.

```bat
git submodule update --init third_party/spdlog
cmake -S . -B build/sdk-static -G "Visual Studio 18 2026" -A x64 -DPARITY_INSTALL_SDK=ON -DPARITY_BUILD_TESTS=OFF
cmake --build build/sdk-static --config Debug
cmake --install build/sdk-static --config Debug --prefix "C:/SDKs/Parity Runtime Static Debug"

cmake -S . -B build/sdk-shared -G "Visual Studio 18 2026" -A x64 -DPARITY_INSTALL_SDK=ON -DPARITY_BUILD_TESTS=OFF -DPARITY_BUILD_SHARED=ON
cmake --build build/sdk-shared --config Release
cmake --install build/sdk-shared --config Release --prefix "C:/SDKs/Parity Runtime Shared Release"
```

Both install commands provide the `ParityRuntime` package and the legacy `Parity` package name for the same Runtime targets. Use `--component Runtime` to install the canonical package. It exports Core, App, ManagedApp, Entry, Actions, State, Files, and the Runtime aggregate. It includes headers, configuration receipts, libraries, the canonical manifest verifier, the Entry template, examples, and notices. Keep each configuration and linkage in its own prefix.

| Producer option | Additional CMake components |
| --- | --- |
| `PARITY_ENABLE_CLI=ON` | `Cli`, `CliEntry` |
| `PARITY_ENABLE_MCP=ON` | `Mcp`, `ManagedMcp` |
| `PARITY_INSTALL_SDK_RESOURCE_GRANTS=ON` | `ResourceGrants` for the verified local Windows NTFS profile |
| `PARITY_BUILD_ACTION_BAKER=ON` | `ActionBaker`, with `Parity::ActionBakerEntry`, the provider declaration and the manifest build helper |

For a complete package, initialize the pinned CLI and MCP submodules and add all four options to the producer configure. The consumers use the installed SDK and the Windows toolchain without initializing vendor submodules. Python 3.10 or later is needed to build the optional manifest export. The static MCP component carries its system link dependencies. [Pinned dependencies](../third_party/manifest.md)

```bat
git submodule update --init third_party/spdlog third_party/nlohmann-json third_party/cpp-httplib
cmake -S . -B build/sdk-full -G "Visual Studio 18 2026" -A x64 -DPARITY_INSTALL_SDK=ON -DPARITY_BUILD_TESTS=OFF -DPARITY_ENABLE_CLI=ON -DPARITY_ENABLE_MCP=ON -DPARITY_INSTALL_SDK_RESOURCE_GRANTS=ON -DPARITY_BUILD_ACTION_BAKER=ON
cmake --build build/sdk-full --config Release
cmake --install build/sdk-full --config Release --prefix "C:/SDKs/Parity Runtime"
```

With those four options enabled, add `PARITY_INSTALL_SDK_VAULT_EXAMPLE=ON` to stage the private Vault example source in `share/Parity/examples/vault`. A full SDK install includes the optional `VaultExample` install component. Build the independent example against the relocated SDK and use the packaged guide to try it on fixed NTFS. [Vault bundle guide](../examples/vault/PackageGuide.md)

## Consume the installed package

```cmake
find_package(ParityRuntime CONFIG REQUIRED COMPONENTS Runtime Entry)
target_link_libraries(my_console PRIVATE Parity::Runtime Parity::Entry)
```

`Parity::Runtime` supplies the Runtime umbrella, including `Parity::ManagedApp`. To request managed composition directly, use `find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ManagedApp)` and link `Parity::ManagedApp`. Link `Parity::Entry` explicitly for framework-owned `main`. A custom main can link `Parity::App` and call `RunApplication(factory, mode, arguments, stop)`, with `Parity::ManagedApp` as an additional dependency only for managed modules. Set `CMAKE_CONFIGURATION_TYPES` to the installed configuration for Visual Studio or `CMAKE_BUILD_TYPE` for a single-configuration generator. The managed Entry template resolves `ParityRuntime` and stages shared Runtime DLLs beside its executable.

For the CLI and managed MCP together, request and link their components explicitly. Use the same authorized managed session for both surfaces. [Managed MCP setup](managed-mcp.md)

```cmake
find_package(ParityRuntime CONFIG REQUIRED COMPONENTS CliEntry ManagedMcp)
target_link_libraries(my_console PRIVATE Parity::CliEntry Parity::ManagedMcp)
```

To try the supplied Entry template, open Command Prompt in a writable directory outside the checkout. Replace the SDK path below with your installed static Debug SDK. Copy the sources into a new project and configure it.

```bat
set "RuntimeSdk=C:\SDKs\Parity Runtime Static Debug"
mkdir parity-app
xcopy "%RuntimeSdk%\share\Parity\templates\entry\*" "parity-app" /E /I
cd parity-app
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 "-DParityRuntime_DIR=%RuntimeSdk%/lib/cmake/ParityRuntime" -DCMAKE_CONFIGURATION_TYPES=Debug
cmake --build build --config Debug
build\Debug\parity_entry_app.exe --headless
```

The template starts one managed session and exits successfully.

## Verify a relocated consumer

This advanced package audit uses PowerShell 7. From Windows Command Prompt at the Runtime root, invoke the existing scripts explicitly. Choose fresh, writable output directories outside the producer checkout. The first command verifies the managed Entry, managed action, App-only custom main, and business consumers against the canonical Runtime package. The second moves the installed prefix, runs the same consumers through the compatibility package, and verifies negative package probes.

```bat
pwsh -NoProfile -File tests\installed_sdk\Verify.ps1 -SdkBuild build/sdk-static -Configuration Debug -OutputDirectory "../parity-static-evidence" -Split
pwsh -NoProfile -File tests\installed_sdk\Verify.ps1 -SdkBuild build/sdk-shared -Configuration Release -OutputDirectory "../parity-shared-evidence" -Audit
```

The business fixture resolves the same typed action in both profiles. The shared fixture verifies canceling queued work, revoking registration, destroying action references and module-owned objects, unloading, and reloading the local business DLL.

## Run the installed examples

Copy `share/Parity/examples` out of the installed prefix and configure it as an independent project. It builds the same HelloWorld, Counter and Background Jobs sources as the source launcher, plus the custom-main HelloWorld. A package with CLI, managed MCP, or ActionBaker adds the corresponding example modes. The guide gives the standalone commands and explains how to run the examples before connecting an authenticated client. [Standalone quickstart](../examples/installed_sdk/quickstart/README.md)

Use `-Audit -Quickstart Complete` to run the complete profile's package-only examples, independent HTTP client, native NTFS fixture and Counter ActionBaker digest check. Use `-Audit -Quickstart Minimal` to check the base package and absent optional components. Set `-Python` to the compatible Python executable when needed. A relocated development-host check exercises packaging and isolation from the checkout. Clean Windows, native Linux and the genuine tagged upgrade stay at their acceptance gates.

## Local Windows verification

The M23.04–M23.06 checks used native Windows x64 MSVC 19.51.36260.0, Windows SDK 10.0.26100.0, CMake 4.3.0 and the default DLL CRT. Each consumer built in a fresh directory outside the checkout. The separate package-only example project copied sources from the installed prefix and resolved the canonical package there.

| Release profile | Verified evidence |
| --- | --- |
| Full static and full shared, relocated | Five SDK fixtures each covering Entry, managed actions, App-only custom main, business linkage and local NTFS grants. The shared business fixture retired and unloaded its DLL, then reloaded it. Both projects separately passed the examples, generated CLI help and controlled errors, interactive jobs, authenticated MCP discovery and same-session results, and installed ActionBaker. |
| Minimal static, relocated | Four SDK fixtures and four headless or custom-main examples passed. The optional `ManagedMcp` request was refused. The base package imported no optional targets. |
| Full static, canonical component install | Five SDK fixtures and the complete example and manifest checks passed using `--component Runtime` and the single `ParityRuntime` package. |

The local audits rejected the wrong configuration, DLL CRT, an incompatible requested version, duplicate receipt rows, mismatched version header or Core library, and a different loaded Runtime prefix. The full profiles also refused substituted MCP libraries. The shared profile refused substituted Core and MCP DLLs. An independently configured clang-cl 22.1.3 consumer reached the MSVC compiler guard and was refused. Disposable uninstall removed the second install and preserved its neighbor.

PE imports showed Winsock in the statically linked Counter and in the shared MCP DLL. The shared Counter resolved the staged Parity DLLs, including CLI and MCP. The inspected imports and CMake exports retained the graphics-free Runtime boundary. The installed Counter host generated the established manifest hash `B66F37820A1FE3D811BE1049186A82A69258DFCE5C824C08257BAE574CA44283` in both linkages. The source launcher also ran all four introductory programs on Windows.

## Package compatibility and uninstall

Configure checks the MSVC compiler version, configuration, DLL CRT, and the generated version header and library/DLL hashes in the package receipt. `-Audit` exercises receipt mismatches, configuration and CRT rejection, a second Runtime prefix, and uninstall of a disposable prefix. To uninstall an SDK, remove the dedicated prefix after confirming it contains only that installation. M17.08 clean Windows and tagged SDK upgrade verification remain open at M23.05. [SDK versioning policy](sdk-versioning.md)
