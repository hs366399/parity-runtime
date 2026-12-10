# Back up and restore files with Parity Vault

Vault is the Windows x64 reference application for fixed local NTFS. It uses the same repository for the human CLI and optional local agent access. Use disposable data for this walkthrough.

## 1. Build Vault and create a workshop

In Windows Command Prompt at the Runtime root, build Vault and its action manifest. Keep the absolute executable path in `Vault` so you can invoke it from the workshop. If you have a [Vault bundle](../../examples/vault/PackageGuide.md), set `Vault` to the absolute path of its `bin\parity_vault_cli.exe` instead.

```bat
git submodule update --init third_party/spdlog third_party/cpp-httplib third_party/nlohmann-json
cmake --preset win-headless-debug -B build/vault-walkthrough -DPARITY_BUILD_VAULT=ON -DPARITY_ENABLE_CLI=ON -DPARITY_ENABLE_MCP=ON -DPARITY_BUILD_ACTION_BAKER=ON -DPARITY_BUILD_TESTS=OFF
cmake --build build/vault-walkthrough --config Release --target parity_vault_cli parity_vault_manifest
set "Vault=%CD%\build\vault-walkthrough\Release\parity_vault_cli.exe"
```

From a writable directory on fixed local NTFS, create a new workshop. Use a fresh name if the directory already exists.

```bat
mkdir vault-workshop
cd vault-workshop
mkdir source repository restore
echo first version>source\notes.txt
copy source\notes.txt original.txt
cd
```

The last command prints the full workshop path. Save the following as `vault-policy.json` in that directory. Replace the three example paths with your absolute workshop paths, doubling backslashes as shown. The agent starts disabled.

```json
{
  "repository": "C:\\Vault Workshop\\repository",
  "localRestore": true,
  "sources": [{ "id": "10", "path": "C:\\Vault Workshop\\source", "agent": false, "exclusions": [] }],
  "destinations": [{ "id": "20", "path": "C:\\Vault Workshop\\restore", "agent": false }],
  "agent": { "enabled": false, "write": false, "backup": false, "restore": false, "port": 8767 }
}
```

Initialize the empty repository once. Vault prints `Vault repository initialized`. From the workshop, set the policy path again if you open a new prompt. Set `Vault` again to the absolute executable path too.

```bat
set "PARITY_VAULT_CONFIG=%CD%\vault-policy.json"
"%Vault%" --headless -- --initialize
"%Vault%" --parity-output=json repository status
```

## 2. Back up a file, then change it

A new repository reports a revision of `0`. Use the reported revision in the JSON if it differs. The quoted JSON is one Command Prompt argument, including the empty exclusions list.

```bat
"%Vault%" --parity-output=json profile define --parity-args-json "{\"name\":\"Walkthrough\",\"source\":\"10\",\"exclusions\":[],\"expectedRevision\":\"0\"}"
```

Replace `PROFILE_ID` with the returned `value.id` before running the commands below. The first backup reports `terminal.status` of `succeeded` and puts the committed snapshot ID in `terminal.result`.

```bat
"%Vault%" --parity-output=json snapshot create --profile PROFILE_ID
"%Vault%" --parity-output=json snapshot create --profile PROFILE_ID
```

The second backup commits a different snapshot. Run `snapshot get --snapshot` with the second ID to check that `storedBytes` is `0`. Then change the file and take another snapshot.

```bat
echo second version>source\notes.txt
"%Vault%" --parity-output=json snapshot create --profile PROFILE_ID
```

Replace `FIRST_ID` and `UPDATED_ID` with the first and third snapshot IDs. After comparing them, use the returned `job` ID in place of `JOB_ID`. The comparison reports one modified file, `notes.txt`.

```bat
"%Vault%" --parity-output=json snapshot compare --before FIRST_ID --after UPDATED_ID
"%Vault%" --parity-output=json job result --job JOB_ID
```

One-shot commands wait for their admitted jobs. An interactive session returns a receipt first. Use `job get` and `job result` to observe it. Close any interactive session before running one-shot commands against the same repository.

## 3. Verify and restore the first version

Use your first snapshot ID in place of `FIRST_ID`. Verification reports `terminal.integrity` of `none`. In the entry list, find the ID for `notes.txt`.

```bat
"%Vault%" --parity-output=json snapshot verify --snapshot FIRST_ID
"%Vault%" --parity-output=json snapshot entries --snapshot FIRST_ID
```

Replace `FIRST_ID` and `ENTRY_ID` in the restore command. Destination `20` is the restore directory granted in the policy. Compare the restored file with the saved original. `fc` should report no differences. The live source still contains `second version`.

```bat
"%Vault%" --parity-output=json snapshot restore --parity-args-json "{\"snapshot\":\"FIRST_ID\",\"destination\":\"20\",\"entries\":[\"ENTRY_ID\"]}"
fc /b original.txt restore\notes.txt
```

Repeating this one-file restore exits with code `4` and preserves the destination bytes. Run `fc /b` again to check. After an interruption, reopen the repository and use `job list`, `job result`, and `snapshot list` to check committed outcomes before retrying. A restore intent without a receipt is unconfirmed. Inspect the destination before deciding how to proceed. [Repository and recovery contract](../architecture/vault-format-1.md)

## 4. Schedule a backup

Run `repository status` and replace `REVISION` with the current revision. Replace `PROFILE_ID` with your profile ID. The example schedules a backup at 12:15 UTC. Change the time to a UTC time when Vault will be running.

```bat
"%Vault%" --parity-output=json repository status
"%Vault%" --parity-output=json schedule define --profile PROFILE_ID --hour 12 --minute 15 --expectedRevision REVISION
```

Use the returned schedule ID in both commands below. Use the schedule's returned revision for `REVISION` when disabling it. The readback should report the time you set. Schedules run during an active Vault session and skip missed or busy occurrences.

```bat
"%Vault%" --parity-output=json schedule get --schedule SCHEDULE_ID
"%Vault%" --parity-output=json schedule set_enabled --schedule SCHEDULE_ID --enabled false --expectedRevision REVISION
```

## 5. Observe the same snapshot through MCP

For this optional exercise, edit the workshop policy to set the agent's `enabled` flag and source `10`'s `agent` flag to `true`. Keep `write`, `backup`, and `restore` disabled. Use a free port and match it in the client. From the workshop's Command Prompt, generate a fresh bearer and start Vault in a child console. Enter the loop directly in Command Prompt.

```bat
for /f %T in ('python -c "import secrets; print(secrets.token_hex(32))"') do @set "PARITY_VAULT_MCP_BEARER=%T"
start "Parity Vault" "%Vault%" --interactive -- --mcp
```

In the child console, run `snapshot list --profile PROFILE_ID` with your profile ID. From the parent prompt, start an authenticated Streamable HTTP client using `http://127.0.0.1:8767/mcp`, MCP protocol `2025-11-25`, and the bearer from `PARITY_VAULT_MCP_BEARER`. Ask the client to read `snapshot.get` for the first snapshot and compare the result. The policy grants the agent reads for authorized metadata. Mutation and restore remain under the operator's principal.

Type `:quit` in Vault's console when finished, then clear the parent prompt's bearer.

```bat
set "PARITY_VAULT_MCP_BEARER="
```

## Run the automated fixture

From the Runtime source root in Command Prompt, run the existing fixture against the executable and manifest built in step 1. It uses its own disposable NTFS roots and verifies authorized and denied CLI/MCP operations, incremental storage, scheduling, and restored bytes. A passing run exits successfully.

```bat
python -B examples\vault\ReferenceTests.py build\vault-walkthrough\Release\parity_vault_cli.exe --manifest build\vault-walkthrough\examples\vault\manifests\Release\parity_vault_manifest.json
```

[Capability and grant map](../architecture/vault-capability-freeze.md) · [Home](Home.md)
