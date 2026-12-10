# Parity Vault

Vault records incremental snapshots, compares committed trees, verifies blobs and restores selected entries into an approved destination. The Windows x64 reference uses fixed local NTFS. Its native CLI and optional authenticated MCP endpoint share the same typed actions and live repository. [Format and resource contract](../../docs/architecture/vault-format-1.md)

## Build and try the reference application

Use Visual Studio 2026 with the C++ desktop workload, the project CMake presets, and Python 3.10 or later for the ActionBaker manifest and fixtures. Build the optional source example in Windows Command Prompt at the Runtime root.

```bat
git submodule update --init third_party/spdlog third_party/cpp-httplib third_party/nlohmann-json
cmake --preset win-headless-debug -B build/vault-reference -DPARITY_BUILD_VAULT=ON -DPARITY_ENABLE_CLI=ON -DPARITY_ENABLE_MCP=ON -DPARITY_BUILD_ACTION_BAKER=ON
cmake --build build/vault-reference --config Release --target parity_vault_cli parity_vault_manifest
```

Copy the [sample configuration](vault-policy.example.json) from the Runtime root.

```bat
copy examples\vault\vault-policy.example.json build\vault-local-policy.json
```

Edit the three local paths to existing directories on fixed NTFS. Use an empty repository and restore directory, and put disposable files in the source. Run the initializer once. It prints `Vault repository initialized`. The launcher builds the same executable and starts the interactive session. Exit it with `:quit` before running a one-shot command against the same repository.

```bat
set "PARITY_VAULT_CONFIG=%CD%\build\vault-local-policy.json"
build\vault-reference\Release\parity_vault_cli.exe --headless -- --initialize
RunExamples.bat --example vault
build\vault-reference\Release\parity_vault_cli.exe --help
build\vault-reference\Release\parity_vault_cli.exe --parity-output=json repository status
```

1. Use `profile define --help`, then use the repository revision from `repository status` to define a profile with source `10`, a name, and the required exclusions. The sample policy requires the `Excluded` directory. Use `--parity-args-json` for the list of path components. See the [Command Prompt JSON example](../../docs/wiki/Vault-walkthrough.md#2-back-up-a-file-then-change-it) for quote escaping. Untagged paths and grant configuration are local startup inputs.
2. Run `--parity-output=json snapshot create --profile <profile-id>`. A one-shot command reports the terminal result and committed snapshot ID. A persistent interactive or headless session returns an admission receipt first. Follow it with `job get` and `job result`. Change a disposable source file and take a second snapshot. Compare with `snapshot compare --before <old-id> --after <new-id>`, then check a committed snapshot with `snapshot verify --snapshot <snapshot-id>`.
3. Use `snapshot entries` to look up individual entry IDs. Use `snapshot restore --help` to supply a snapshot, allowed destination `20` and a selection. Compare the restored bytes with the originals. Repeating the same restore preserves any existing destination bytes. A one-shot restore with no successful entries exits with code `4`.
4. Use `schedule define --help` to set a daily UTC occurrence with the current revision. Keep the session running for the occurrence. Use `schedule get` to see its disposition and `schedule set_enabled --help` to disable or re-enable it. After a restart inspect `job list` and `snapshot list` before retrying work.

For the same-session agent scenario, explicitly enable the agent, approved resources and a known port in a copy of the policy. Supply `PARITY_VAULT_MCP_BEARER` privately in the process environment. Start `build\vault-reference\Release\parity_vault_cli.exe --interactive -- --mcp` and connect an authenticated Streamable HTTP client to `http://127.0.0.1:<port>/mcp`. Keep the operator in that interactive session while the client reads a committed snapshot, or run `--headless -- --mcp` for an agent-only session. CLI and MCP have separate principals and resource scopes. External backup and restore require their explicit policy. Keep the token out of command arguments, repository data, logs and saved client configuration.

## Build the independent private bundle

Produce a Windows static or shared Runtime SDK with the optional CLI, MCP, ResourceGrants and ActionBaker together with `PARITY_INSTALL_SDK_VAULT_EXAMPLE=ON`. Use the matching SDK configuration. Move the installed Vault source and SDK to independent directories, then build the source using imported `ParityRuntime` targets. The source and binary instructions are shipped with the example. [Runtime SDK options](../../docs/windows-sdk.md) · [Standalone bundle guide](PackageGuide.md)

## Build and verify

Use the Windows x64 MSVC preset, fixed local NTFS fixture storage, and the existing spdlog and nlohmann/json pins. From the Runtime checkout:

```bat
git submodule update --init third_party/spdlog third_party/nlohmann-json
cmake --preset win-headless-debug -B build/vault -DPARITY_BUILD_VAULT=ON -DPARITY_BUILD_TESTS=ON
cmake --build build/vault --config Debug --target parity_vault_tests
ctest --test-dir build/vault -C Debug --output-on-failure -R "^parity[.]integration[.]vault_repository"
```

The Python fixture drives the native library against disposable NTFS roots. It checks source and restored bytes, file timestamps, digest failures, bounded comparison pages, exclusive ownership, durable job outcomes and interrupted publication. The managed fixture uses a fake UTC clock to exercise schedule rules and a real headless owner loop to observe cancellation, wake, idle and shutdown. Python runs the fixture. The optional `parity_vault` target has no CLI, MCP, Python or GUI runtime dependency.

## Use the domain boundary

A trusted local owner configures a `ResourcePurpose::Read` source and a separate `ResourcePurpose::RepositoryWrite` root with `LocalResourceGrants`. Acquire both leases from the same grant table and principal. Call `Repository::Initialize` for the first authorized open, and `Repository::Open` on later starts. With a current catalog generation, call `SaveProfile` and `Backup` on the owner thread. Keep the repository alive while using its profile and snapshot views. A successful backup returns the committed snapshot ID and counts. Opening a repository already held by another process returns a conflict.

Call `LoadSnapshot` to open an immutable entry view and `Compare` to save a comparison summary and page its changes. `SnapshotView::Verify` reports a bounded integrity result. `Repository::Diagnose` can explain a missing object even when normal open refuses the catalog. Restore takes committed entry IDs and a separate `RestoreWrite` lease. A selected directory recreates that entry. Select individual files to restore their content.

`JobService` owns one repository for a managed session. Register it with `AppContext::AddService` and consume ready work from the owner turn. The worker prepares data and streams blobs. The owner persists effects and a terminal state. Daily schedules operate during the managed session, use UTC, and skip missed and busy windows. The fixture runner uses disposable roots.
