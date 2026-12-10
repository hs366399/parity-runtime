# Parity Vault private example

This native Windows x64 example requires a fixed local NTFS volume, MSVC runtime libraries appropriate to the SDK, and explicit access to the source, repository and restore location. Use a disposable source first. Vault opens the repository exclusively and restores selected entries with create-new semantics.

## Build from the installed example source

Use Visual Studio 2026 with the C++ desktop workload, CMake 4.2 or later for the Visual Studio 2026 generator and Python 3.10 or later for ActionBaker. In Windows Command Prompt, set `RuntimeSdk` to your installed SDK. Replace the example path below. From a writable workspace, configure directly from the installed Vault sources. Use the configuration that matches your SDK.

```bat
set "RuntimeSdk=C:\SDKs\Parity Runtime"
cmake -S "%RuntimeSdk%\share\Parity\examples\vault" -B vault-build -G "Visual Studio 18 2026" -A x64 "-DParityRuntime_DIR=%RuntimeSdk%/lib/cmake/ParityRuntime" -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build vault-build --config Release
cmake --install vault-build --config Release --prefix vault-bundle
```

## Run the binary bundle

Open Command Prompt at the extracted bundle root. Copy the sample to a local policy file. ```bat
copy share\vault-policy.example.json vault-policy.json
```

Edit the three absolute paths to three existing, separate directories on fixed NTFS. Keep the repository empty on first use and put a few disposable files in the source. The sample policy starts with agent access disabled.

```bat
set "PARITY_VAULT_CONFIG=%CD%\vault-policy.json"
bin\parity_vault_cli.exe --headless -- --initialize
bin\parity_vault_cli.exe --help
bin\parity_vault_cli.exe --interactive
```

The initializer prints `Vault repository initialized`. Inside the interactive session use `repository status`, `:help` and `:quit`. Use the help for any command to see its exact arguments. A job command in the interactive session gives a receipt suitable for `job get` and `job result`. A one-shot command waits for a job it admits and prints the terminal result. `schedule define` uses UTC and schedules run during the active session. After interruption, reopen the repository and inspect `job list` and `snapshot list` before retrying an operation.

The bundled fixture creates and discards its own roots on the volume of the current directory. It exercises the executable and checks the archived manifest on that volume. Run it from the bundle root.

```bat
python -B share\ReferenceTests.py bin\parity_vault_cli.exe --manifest share\parity_vault_manifest.json
```

Keep credentials in local process environment. For an explicitly enabled local agent, use an approved port and policy, set `PARITY_VAULT_MCP_BEARER`, and run `--interactive -- --mcp` or `--headless -- --mcp`. The client connects to `http://127.0.0.1:<port>/mcp` with the bearer token. Only the resources and operations enabled by the local policy appear to that principal.
