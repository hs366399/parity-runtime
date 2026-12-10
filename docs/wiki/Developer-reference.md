# Runtime developer reference

Use this reference after [building Hello World](Build-from-source.md) and [running Counter](Counter-CLI.md). The public headers under `include/Parity` are the API. The subsystem articles linked here describe the contracts and verification. The examples demonstrate how to assemble them.

| Layer | Public entry points |
| --- | --- |
| Core | `Parity::Core`, headers under `Parity/Core` |
| Lifecycle | `Parity::App`, `Parity::ManagedApp`, and the optional process entry target `Parity::Entry` |
| Semantics | `Parity::Actions`, `Parity::State`, `Parity::Cli` and `Parity::CliEntry` |
| Local agent | `Parity::Mcp`, `Parity::ManagedMcp` |
| Files and grants | `Parity::Files`, optional Windows `Parity::ResourceGrants` |
| Manifest build tool | `Parity::ActionBakerEntry` with the installed `ActionBaker` component |

`<Parity/Runtime.h>` and the `Parity::Runtime` aggregate cover Core, App, Actions and State. Request additional targets explicitly. [Public header map](../../include/Parity/README.md) · [SDK guide](../windows-sdk.md)

## Core, ownership and diagnostics

Create owned objects through `ObjectManager::CreateRoot` and `CreateChild`. Use `ObjectHandle` and `ObjectRef` for lookup across lifetime boundaries. Handle identity includes a generation, and resolving a retired or reissued slot safely fails. The registry also offers borrowed registration with an explicit lifetime. Use the type registry to attach and query metadata. The owner must retire callbacks and object registrations before destruction.

Use `Delegate` for typed invocation and `Event` for a subscription with explicit lifetime. Deliver callbacks within their documented ownership rules. Return `Result<T>` or `Result<void>` from recoverable operations and inspect `Error` before extracting a value. Reserve process stdout for responses in CLI programs and send application diagnostics to stderr. Use structured codes and safe local context to diagnose a failed operation. Physical paths and credentials stay out of wire error details. [Threading and shutdown](../architecture/threading.md)

## Applications, hosting and services

An executable linked with `Parity::Entry` supplies `Parity::CreateApplication`. Its `ApplicationDefinition` names the application and owns its module. Managed modules register domain services with `AppContext` and optionally bind Actions and State in `ComposeManaged`. Service startup follows registration order, with rollback on failure and reverse-order teardown. Retire action scopes before freeing the services borrowed by handlers.

Use `--headless` for the console path and `--` for explicit application-argument forwarding. For a custom process entry, supply your factory, arguments and optional stop token to `RunApplication`. A host that owns its loop can call `Application::Start`, drive `Tick`, use `NextDeadline` for scheduling, and request `Stop`. `Tick` dispatches ready owner work without a platform pump or wait. `AppContext::Wake` wakes the existing Runtime wait path. A foreign host must arrange its own owner turns. [Custom-main lesson](Use-your-own-main.md) · [Host-owned loop lesson](Host-owned-event-loop.md) · [Application lifecycle](Application-lifecycle.md)

## Actions and manifests

Define an `ActionDefinition<R(Args...)>` with a stable dot-qualified ActionID, declared parameter names and constraints, result shape and risk. A binding pairs the definition with the real handler. Use ordinary typed bindings for service methods, and contextual bindings when the operation needs verified invocation context. Register the binding once in the managed session. Authorize every invocation through its caller principal, availability and approval policy. Returning an error preserves the contract of the underlying operation. [Counter definitions](../../examples/counter/CounterActions.h)

An action requests a business operation. An event reports an occurrence to subscribed owners. A State property exposes authoritative data and revisioned observations. Keep presentation selections and transient UI activity out of business descriptors unless they independently carry domain meaning.

Counter's host exporter uses the same declarations as the running application. Build it from the Runtime checkout, then compare the generated manifest against the checked-in baseline. [Build and compare the manifest](../action-baker.md#compatibility-check)

The compatibility check returns 0 for the matching baseline, 1 for a breaking change and 2 for a malformed or unsupported artifact. An installed optional ActionBaker can build the same exporter. The JSON schema revision and SHA-256 are separate from the SDK version. Preserve public ActionIDs and record incompatible input or result changes with the schema decision. [Host provider and installed helper](../action-baker.md)

## State, workers and background jobs

One owner commits updates through `StateDomain`. Read current fields through `PropertyBinding<T>` while the binding is live, or take an immutable `PropertySnapshot<T>` for a detached value. Use revisioned collection pages with bounded sizes. A caller planning a mutation from an observation can submit its expected revision. After a stale result, read fresh state before retrying the decision.

A worker owns its inputs, posts bounded progress or a result and wakes the owner. `TelemetryMailbox<T>` keeps the latest pending sample and uses monotonic timestamps. Telemetry updates leave the authoritative revision unchanged. A terminal result is committed by the owner. Keep a stable job ID so the caller can reobserve the outcome after a late reply or cancellation request.

Build and run the Background Jobs sample using the normal Windows launcher. It reports `Checksum 6734858680159` when its synthetic job succeeds. The companion interactive CLI supports `background start`, `background status` and `background cancel`. Use the returned job ID. A successfully committed terminal result survives a late cancellation request.

**Windows (Command Prompt)**

```bat
RunExamples.bat --example background-jobs
RunExamples.bat --example cli-background-jobs
```

**Linux (Bash)**

```bash
./RunExamples.sh --example background-jobs
```

The example binds one job inventory to the same owner and worker. Vault extends the pattern with persisted, caller-scoped jobs, allowing an operator to observe an agent job when explicitly granted. Run its tutorial for the real same-session scenario and file-based oracle. [Background job example](../../examples/background_jobs/README.md) · [Vault walkthrough](Vault-walkthrough.md)

## CLI, MCP and resource policy

Component-wise ActionIDs become case-sensitive CLI words. Supply exact named flags, positional arguments after `--`, or an object via `--parity-args-json`. Machine mode uses `--parity-output=json` before the command. Help reflects authorized live definitions. A one-shot command creates its own managed session and an interactive command keeps one session. Codes 0, 2, 3, 4, 5 and 130 cover success, invalid invocation, permission denial, failure, publication failure and interruption. Observe durable state after a publication error before attempting a new mutation. [CLI syntax, limits and output](../native-cli.md)

Opt in to managed MCP during composition. The verified profile is authenticated IPv4 loopback Streamable HTTP with protocol `2025-11-25`. The adapter derives discovery, arguments and results from registered actions after filtering for the current caller. Counter exposes the agent query and keeps human mutations under the CLI principal. Use a disposable bearer in the environment, refresh paged discovery after policy changes, and confirm domain outcomes when a transport request is interrupted. [Managed MCP](../managed-mcp.md) · [First connection](Connect-a-local-MCP-client.md)

For the verified fixed Windows NTFS profile, `LocalResourceGrants` grants purpose-specific access to a pinned root. Trusted startup chooses roots, caller identities and purposes. Business actions receive resource IDs and validated relative selections. Root identities and lease revocation are checked at effects. Vault separates sources, repository writes and create-new restore destinations. Initialization and grants are local administration. [File and resource contracts](../architecture/vault-format-1.md) · [Runtime threat model](../security/threat-model.md)

## SDK, performance and maintenance

Use one compatible Runtime instance in a host process. The Windows SDK requires matched MSVC, x64 architecture, build configuration, linkage and DLL CRT. Rebuild the host and Parity-dependent modules when the SDK changes. Keep legacy `Parity` and canonical `ParityRuntime` configurations in the same verified prefix. [Package setup](Use-the-Windows-SDK.md) · [Version and ABI policy](../sdk-versioning.md)

Compare measurements from identical workloads and declared configurations. Measure native dispatch, CLI startup and authenticated MCP separately. For Vault, report input sizes, elapsed time and storage reuse alongside the platform and SDK configuration.

Use the project contribution guide for source layout, coding conventions and reviewed changes. Runtime uses Apache-2.0. For security-sensitive findings use private contact with the maintainer pending the approved public reporting entry point. [Contributing](../../CONTRIBUTING.md) · [License](../../LICENSE) · [Home](Home.md)
