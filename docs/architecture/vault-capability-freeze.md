# Vault capability freeze

The M24.01 inventory is based on the production bindings integrated by PR #107 at `81c2c13590916ff82940a5c73cd0623d0514ace9`. The canonical ActionBaker JSON SHA-256 is `cea17fe314ba4d8dc30fb34879970f6d6e56496969885cf9f5cdbb462db04bf2` for the fixed Windows NTFS profile. The generated manifest supplies the exact typed arguments, results, numeric bounds, action descriptions and schema revisions. The independent HTTP fixture compares complete input and output schemas and risk hints against it. [Typed bindings](../../examples/vault/VaultSurface.h) · [Wire records](../../examples/vault/VaultWire.h) · [Conformance fixture](../../examples/vault/ReferenceTests.py)

Each ActionID below is also its authorized MCP tool name. CLI arguments use the exact names shown, via named options or `--parity-args-json`. `?` marks optional values. The MCP projection declares optional keys as required nullable fields. Native targets are methods of `VaultSurface`; the single binding declaration supplies all projections.

| ID and tool | CLI words and arguments | Native handler | Risk and independent effect or result |
| --- | --- | --- | --- |
| V01 `repository.status` | `repository status` | `Status` | Read. Compare identity to the catalog header and revision/count to committed records. |
| V02 `profile.define` | `profile define` `name`, `source`, `exclusions`, `expectedRevision`, `profile?` | `DefineProfile` | Reversible. Read the committed profile under the approved source. |
| V03 `profile.list` | `profile list` `cursor?`, `limit?` | `Profiles` | Read. Check visible profile IDs against the prepared public/private profiles. |
| V04 `profile.get` | `profile get` `profile` | `Profile` | Read. Compare name, source and enabled state with known profile and reject inaccessible IDs. |
| V05 `profile.set_enabled` | `profile set_enabled` `profile`, `enabled`, `expectedRevision` | `EnableProfile` | Reversible. Check revised profile, preserved snapshots and stale revision refusal. |
| V06 `snapshot.create` | `snapshot create` `profile` | `Capture` | External effect. Check committed identity, independently hashed objects, exclusions and reuse. |
| V07 `snapshot.list` | `snapshot list` `profile`, `cursor?`, `limit?` | `Snapshots` | Read. Compare prepared committed IDs and scope. |
| V08 `snapshot.get` | `snapshot get` `snapshot` | `Snapshot` | Read. Read back committed snapshot metadata and byte counts. |
| V09 `snapshot.entries` | `snapshot entries` `snapshot`, `cursor?`, `limit?` | `Entries` | Read. Compare paged identities, names and digests with the source bytes. |
| V10 `snapshot.compare` | `snapshot compare` `before`, `after` | `Compare` | Reversible. Check persisted job history and expected changed paths. |
| V11 `snapshot.verify` | `snapshot verify` `snapshot` | `Verify` | Reversible. Read persisted job outcome and validate blob integrity independently. |
| V12 `snapshot.restore` | `snapshot restore` `snapshot`, `destination`, `entries` | `Restore` | External effect. Compare selected restored bytes and check untouched source and other destinations. |
| V13 `job.list` | `job list` `cursor?`, `limit?` | `Jobs` | Read. Compare caller-visible job history. |
| V14 `job.get` | `job get` `job` | `Job` | Read. Observe active and terminal states against persisted job receipts. |
| V15 `job.cancel` | `job cancel` `job` | `Cancel` | Reversible. Observe active cancellation, failed cross-principal cancellation, terminal receipt and preserved snapshot state. |
| V16 `job.result` | `job result` `job`, `cursor?`, `limit?` | `Outcome` | Read. Compare typed terminal result, comparison pages or selected restore receipts. |
| V17 `schedule.define` | `schedule define` `profile`, `hour`, `minute`, `expectedRevision` | `DefineSchedule` | Reversible. Check the persisted UTC rule for the approved profile. |
| V18 `schedule.list` | `schedule list` `cursor?`, `limit?` | `Schedules` | Read. Compare caller-visible schedule IDs. |
| V19 `schedule.get` | `schedule get` `schedule` | `Schedule` | Read. Check recurrence and enablement against the configured rule. |
| V20 `schedule.set_enabled` | `schedule set_enabled` `schedule`, `enabled`, `expectedRevision` | `EnableSchedule` | Reversible. Check current state and post-reopen metadata. |

## Permission and result boundaries

- Discovery and execution use the verified principal, current role policy, repository identity and purpose-specific leases. Source, snapshot, job and schedule scopes filter before paging. Agent backup and restore also require explicit effect approval and permitted resources. An operator's optional observation of an agent job gives read access. The admitting principal retains cancellation authority.
- Revision-checked configuration changes and stable scoped cursors preserve observed preconditions. Revisions are decimal strings. The action and wire budgets constrain input and output. The domain caps restore selection at 1–64 and pages at 16 rows, with a six-row cap for long result pages. [Limits and stable outcome contract](vault-format-1.md)
- Unauthorized, unavailable, stale or invalid calls preserve durable effects. The wire uses the governed error and disclosure contract. Missing and inaccessible IDs use the same scoped result where needed to protect identity. [Managed MCP contract](../managed-mcp.md)
- Repository initialization, grant establishment/revocation, configuration of local resource paths and policy, and listener/bearer setup are operator administration. These exclusions leave the deterministic Vault denominator at 20.

## Beginner examples

Counter declares `counter.increment`, `counter.decrement`, `counter.reset` and `counter.query` once for native registration, CLI commands and its canonical manifest. The combined beginner MCP role discovers `counter.query`. CLI remains available for the human's governed mutations in the same process. Background Jobs declares `background.start`, `background.status` and `background.cancel`; its checked-in interactive tutorial uses native/CLI projections. Hello World exercises managed start and stop and declares no business capabilities. [Counter declarations](../../examples/counter/CounterActions.h) · [Background Jobs declarations](../../examples/background_jobs/JobActions.h) · [Hello World](../../examples/hello_world/README.md)
