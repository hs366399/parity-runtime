# Parity Runtime SDK quickstart

This folder contains runnable native examples and a standalone CMake project. Copy it from the installed SDK before editing or building it. Use the MSVC compiler, configuration and DLL CRT that match the SDK. For a Debug install, replace `Release` with `Debug` throughout. The examples use the `Parity::` targets exported by `ParityRuntime`.

Open Windows Command Prompt in a writable working directory. Replace the SDK path with your installation directory. Copy the example sources to a new folder.

```bat
set "RuntimeSdk=C:\SDKs\Parity Runtime"
mkdir parity-examples
xcopy "%RuntimeSdk%\share\Parity\examples\*" "parity-examples" /E /I
cd parity-examples
```

Configure and build in the copied project. Then switch to the executable directory for the remaining commands.

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 "-DParityRuntime_DIR=%RuntimeSdk%/lib/cmake/ParityRuntime" -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build --config Release
cd build\Release
```

The project stages the matching Runtime DLLs beside each executable when the installed SDK uses shared linkage. Run these applications on the local machine.

```bat
parity_hello_world.exe --headless
parity_counter.exe --headless
parity_background_jobs.exe --headless
parity_hello_world_custom_main.exe
```

HelloWorld uses the framework-owned Entry. Both greeting executables print `Hello from Parity HelloWorld (headless)`. Native Counter ends with `Counter value is 7`. Background Jobs prints `Checksum 6734858680159`. The custom-main example starts the same managed module with `RunApplication` and supplies its own process entry. Counter demonstrates direct and queued calls over one typed action inventory. Background Jobs publishes progress and a final checksum through the authoritative State owner.

## Optional CLI

Use an SDK with the `Cli` and `CliEntry` components to build the interactive examples. The CLI projects commands and help from the existing typed declarations.

```bat
parity_cli_counter.exe counter increment --help
parity_cli_counter.exe --parity-output=json counter increment --amount 0
parity_cli_counter.exe --interactive
```

The generated help lists `amount` as a required `int64` from `1` to `9223372036854775807`. The zero amount exits with code `2` and returns this result.

```json
{"schema":1,"ok":false,"error":{"code":"invalid_arguments","reason":"argument_out_of_range"}}
```

In the interactive process, run `counter increment --amount 7`, `counter query`, then `:quit`. Both commands print `7` in that session. Start `parity_cli_background_jobs.exe --interactive` to try `background start --batches 1`. Use the returned ID with `background status --id 1` before leaving the session with `:quit`.

## Optional authenticated MCP

Use an SDK with `Mcp` and `ManagedMcp` in addition to CLI. Give the application and client the same fresh 64-character hexadecimal bearer through the private `PARITY_MCP_COUNTER_BEARER` environment variable. Enter the following directly in Command Prompt. It generates the bearer without printing it and starts Counter in a child console. Start your client from the first prompt so it inherits the same bearer.

```bat
for /f %T in ('python -c "import secrets; print(secrets.token_hex(32))"') do @set "PARITY_MCP_COUNTER_BEARER=%T"
start "Parity Counter" parity_cli_counter.exe --interactive -- --mcp 8765
```

An authenticated MCP `2025-11-25` client can connect to `http://127.0.0.1:8765/mcp`. Its `tools/list` shows the authorized `counter.query` tool. Call it with `{}` after locally incrementing the Counter to read the same value. The CLI's reversible operations stay under its separate human principal. Type `:quit` in the Counter console when finished and clear the variable in the first prompt with `set "PARITY_MCP_COUNTER_BEARER="`. The example binds declarations and enables the managed listener through Parity. No agent service or credentials are required for the headless and CLI-only commands.

## Optional manifest export

An SDK with the `ActionBaker` component builds the Counter exporter with the existing `ManifestProvider.cpp` and Python 3.10 or later. Find the generated manifest in `build/counter/manifests/Release/parity_counter_manifest.json`. The provider reads the same Counter declarations without launching the Counter application. A different app supplies its own `DescribeApplicationActions()` and links `Parity::ActionBakerEntry`.
