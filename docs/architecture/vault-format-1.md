# Parity Vault format 1 contract


## On-disk format

The dedicated repository contains a fixed `vault.lock` file, a `vault.json` identity record, `commit-<generation>.json` records, and `blob-<sha256>` files. Different source files with the same size and SHA-256 share an object. A new file is read once for identification and again into its stage on a cache miss. Vault compares the two same-handle metadata samples and hashes, then verifies retained object size and digest before reuse. One successful verification per object per snapshot is sufficient under the repository's exclusive ownership policy. Flushed `.parity-stage-<pid>-<ordinal>` files may survive process termination. Their names never constitute catalog entries.

Each metadata file begins with 64 lowercase SHA-256 hex digits and LF, followed by compact UTF-8 JSON. Canonical serialization uses sorted object keys. On read Vault checks the exact body digest, canonical bytes, field structure, types and bounds. The marker contains format and repository ID. A commit contains format, repository ID, contiguous generation starting at 1, kind and kind-specific value. Profile values have ID, name, source ID, enabled status and relative exclusions. Snapshot values have a summary and ordered entries. A file entry has a component path, entry ID, length, digest and UTC last-write `FILETIME` in 100 ns ticks since 1601. Directory entries preserve structure and carry no timestamps or file content. Reopen checks referenced regular objects and their sizes. Full digest verification runs during reuse and belongs to the user-facing verify operation at M23.11.

Repository, profile and snapshot identifiers use independent 128-bit system random values with a kind prefix. An entry ID derives from the first 128 bits of SHA-256 of the snapshot ID and slash-separated path components. IDs and revisions stay stable across reopen. Profiles keep their source association through updates. Trusted administration assigns a new source ID and profile for a different physical root so existing snapshots cannot inherit broader access on restart. Each mutation's leases come from the same active principal and grant table. That table pins and checks disjoint source, repository and destination roots.

The reference profile bounds the repository to 65,536 directory entries and 8,192 generations, and limits each metadata file to 4 MiB including checksum. A capture allows 16,384 inspected entries, 48 relative components, 2,048 UTF-8 path bytes including separators, and 1 TiB per file. The snapshot-wide logical byte bound is 1 PiB. Overflow, invalid input or unsupported entries fail without final publication. Vault reserves space for the final catalog entry before publishing objects. Directories and source handles are read-only. Unsupported directory records fail during strict enumeration even when their names would otherwise match an exclusion.

## Comparison, restore and job records

`comparison` stores a stable ID, both committed snapshot IDs and result counts. The in-memory comparison holds the two immutable manifests. Paging seeks by the last emitted path and merges only enough ordered changes for the next page. The list of profiles, schedules, jobs and snapshots binds its cursor to the catalog generation. Snapshot entries and comparison changes stay pageable after reopen through their immutable IDs.

`restore.begin` lists a bounded ordered selection, `restore.intent` identifies the entry about to be attempted, and `restore.item` records whether the entry was published. `restore.finish` records terminal disposition. The owner reserves capacity for these records before writing to a destination. A durable intent without a receipt yields an unconfirmed entry. Subsequent untouched entries stay pending. Reopen leaves outputs alone and does not replay the effect. Parent directories are created handle-relative and may remain after a partial restore. File last-write timestamps come from the manifest. Full restore-by-selection receives a separate destination lease and uses create-new publication. Legacy profiles and snapshots remain readable.

`schedule` stores a daily UTC time and the last claimed date. `job.begin` combines scheduled admission and its date claim in a single record. `snapshot.job` and `comparison.job` link the authoritative effect to its job. Restore receipts use the job ID for managed restores. `job.finish` stores the result reference, outcome and finite telemetry summary. Restart preserves known completions and marks unfinished jobs interrupted. The service tests the current UTC minute from a steady App timer and skips windows missed while stopped or busy. A backward wall-clock adjustment cannot repeat a handled window, and the last durable claimed day persists across restarts.

## Capability inventory

The one shared binding for each action uses the following domain types. The full projection is M23.13. IDs are typed strings, with a kind and a lowercase 32-digit hexadecimal value, scoped to the authorized repository. Byte counts and durable revisions use canonical unsigned decimal strings. Timestamps are UTC. Queries require read capability and the corresponding resource policy. Effects require that operation's explicit grant. Mutations that change profiles or schedules take `expectedRevision` for the repository generation. Stale tokens fail before effects. Job admission validates the current profile, grants and selection on the domain owner.

| ID | Action | Required inputs and optional inputs | Result | Effect and required scope |
| --- | --- | --- | --- | --- |
| V01 | `repository.status` | None | Repository ID, format, revision, snapshot count | Read authorized repository |
| V02 | `profile.define` | Name, source resource ID, exclusions, expected revision, optional profile ID | Profile summary | Update authorized profiles with an existing source grant |
| V03 | `profile.list` | Page | Profile page and revision | Read authorized profiles |
| V04 | `profile.get` | Profile ID | Profile summary and revision | Read authorized profile |
| V05 | `profile.set_enabled` | Profile ID, enabled boolean, expected revision | Profile summary | Change eligibility for future manual and scheduled runs |
| V06 | `snapshot.create` | Profile ID | Job ID | Admit snapshot with current source and repository grants |
| V07 | `snapshot.list` | Profile ID, page | Snapshot summaries and revision | Read committed authorized profile history |
| V08 | `snapshot.get` | Snapshot ID | Snapshot summary | Read authorized committed snapshot |
| V09 | `snapshot.entries` | Snapshot ID, page | Entry metadata page | Read immutable committed snapshot |
| V10 | `snapshot.compare` | Old and new snapshot IDs | Job ID | Read both authorized snapshots and record job history |
| V11 | `snapshot.verify` | Snapshot ID | Job ID | Read authorized repository objects and record job history |
| V12 | `snapshot.restore` | Snapshot ID, destination resource ID, entry ID selection | Job ID | Approved restore effect with separate destination grant |
| V13 | `job.list` | Page | Job summaries | Read only jobs within the current principal's scope |
| V14 | `job.get` | Job ID | Job phase, progress and disposition | Read authorized job |
| V15 | `job.cancel` | Job ID | Cancellation requested or terminal conflict | Request cooperative cancellation of authorized job |
| V16 | `job.result` | Job ID, page | Typed outcome and optional result page | Read authorized terminal result or report pending |
| V17 | `schedule.define` | Profile ID, UTC hour and minute, expected revision | Schedule summary | Define/update one daily schedule for authorized profile |
| V18 | `schedule.list` | Page | Schedule summaries and revision | Read authorized schedules |
| V19 | `schedule.get` | Schedule ID | Schedule summary and revision | Read authorized schedule |
| V20 | `schedule.set_enabled` | Schedule ID, enabled boolean, expected revision | Schedule summary | Change future admission under current profile policy |

Local-only administration consists of initializing a repository and establishing or revoking source, repository and destination grants. Those operations are outside V01–V20. Resource IDs have no authority by themselves. The application rebinds trusted local configuration on startup and never persists principal credentials in the catalog. A single service holds the catalog lock. Separate CLI and agent principals acquire purpose-specific leases and prove the same native repository root and grant table. Durable job and schedule records may include a verified logical owner. Legacy actorless history remains operator-local. Agent observation and external backup or restore require their explicit policies. A configured operator observation grant covers reads of eligible agent jobs. Cancellation still requires job ownership.

Pages contain up to 16 items. Entry pages and long job-result pages use a ceiling of six within the existing action and transport budgets. Base64url cursors bind the caller, view, ordered key and repository revision. Each page rechecks live scope. Stale and mismatched cursors are refused. An authorized missing item and an inaccessible item use the same external reason where disclosure would reveal an identifier. A profile summary includes ID, bounded name, enabled status, allowed source ID and revision. A snapshot summary includes ID, profile ID, time, entry count and logical bytes. An entry includes stable ID, kind, relative UTF-8 name, size, last-write time and content digest where applicable. File-derived names remain untrusted data. Job outcomes include status, reason and bounded operation-specific counts, with an optional immutable result page. Schedules expose the UTC recurrence, enabled state, next eligible occurrence and prior disposition. Restore selections use 1–64 entry IDs. Profile names are 1–128 UTF-8 bytes, with up to 32 exclusions and a 3,000-byte encoded exclusion budget on the CLI and MCP surface.

A one-shot long operation holds its process open until the terminal result or orderly interruption. A persistent session admits at most one active operation and rejects overlapping writer work. Job phases are admitted, running, cancelling and terminal. The terminal states distinguish success, failure, cancelled and interrupted. Authoritative results publish on the domain owner. A daily UTC occurrence is claimed persistently before admission. Disabled profiles block new jobs and leave existing snapshots addressable. Missed occurrences are skipped and a claimed occurrence is never silently retried after restart.

## Acceptance oracles

- Validate IDs, version, record lengths and expected revisions independently of application help or result strings. Reopen and confirm catalog IDs and history are unchanged.
- Compare snapshot references and emitted contents against a fixture manifest and an independent SHA-256 calculation. Cover empty files and folders, changed data with unchanged metadata, Unicode, larger files, exclusions, no source mutation and reused objects.
- Hold the repository in one process and open it from another. Interrupt a child before and after final publication. Assert visibility, recovery and the state of prior snapshots against independent directory and byte observations. Exercise normal errors, revocation and cancellation in disposable roots.
- At M23.10–M23.14, use prepared comparison, verification, restore, job, fake-clock schedule and surface parity fixtures with independently known outcomes. Retain release-only external evaluation at M24.
