# Managed local MCP

Link `Parity::ManagedMcp` to add a local agent endpoint to a `ManagedApplicationModule`. It uses the session's existing dispatcher and registered action definitions. Link `Parity::CliEntry` as well to enable human CLI modes. Build the source with `PARITY_ENABLE_MCP=ON` or request the `ManagedMcp` component from a Windows SDK built with that option. Custom hosts can use `Parity::Mcp` directly. [Windows SDK](windows-sdk.md)

## Configure an application

During `ComposeManaged`, bind the application actions, issue a dedicated agent principal with explicit grants, then call `Mcp::EnableManagedServer` when an application launch option requests it. Return failures from these steps to the application host. An existing CLI principal has its own grants. This fragment assumes the application has already validated its launch configuration and obtained the per-launch credential through private process configuration.

```cpp
auto principal = context.Actions()->Registry().Authority()->Issue(
    "counter.agent", {.read = true});
if (!principal)
{
    return Result<void>::Failure(principal.GetError());
}
return Mcp::EnableManagedServer(
    context, {std::move(principal).TakeValue(), bearer, port});
```

The application supplies 32 random bytes encoded as 64 hex characters. The bearer is borrowed for the composition call and required by every HTTP request. Use a new bearer for each endpoint launch and pass it privately to the client. A port of zero requests an ephemeral port. An optional `onReady` callback receives the bound port during startup and may report a failure. Its owner-thread callback finishes before the application can dispatch tool requests.

The service starts after domain services and stops before the session retires Actions or stops the domain. A pending request can lose its HTTP response during shutdown. Running actions retain the existing cooperative cancellation and deadline behavior. A host using `Application::Tick` drives the same dispatcher and is responsible for scheduling owner ticks. An application callback that returns `Stop` ends the session.

## Use the Counter

Enable both `PARITY_ENABLE_MCP` and `PARITY_ENABLE_CLI` for the Counter CLI build. The Counter exposes the read-only `counter.query` tool to its agent principal. Its interactive CLI can also make reversible changes. Both access the same Counter instance in the combined mode. [Build and launch commands](../examples/counter/README.md#managed-cli-and-mcp)

The client connects to `http://127.0.0.1:<port>/mcp` with the bearer in its authorization header. For Codex CLI 0.144.5, configure the URL and point `bearer_token_env_var` at `PARITY_MCP_COUNTER_BEARER`. Replace `8765` below with the existing Counter listener's port. Provide the fresh bearer privately in both processes' environments. The [Counter walkthrough](wiki/Connect-a-local-MCP-client.md) shows how to start both from Command Prompt. The TOML below stores the environment variable name. Keep the credential itself out of the configuration.

```toml
[mcp_servers.parity]
url = "http://127.0.0.1:8765/mcp"
bearer_token_env_var = "PARITY_MCP_COUNTER_BEARER"
```

The endpoint uses the JSON response path of MCP `2025-11-25` Streamable HTTP. HTTP carries protocol responses, and the application's stdout remains available for human CLI results. The server accepts notifications with an empty HTTP 202, and authenticated GET returns 405 with `Allow: POST`. Agents connect to the running app using its URL. Supported capabilities are governed tools with paged discovery on request. Refresh discovery from the first page after a policy or availability change. The HTTP profile keeps stdio, SSE, HTTP session IDs, generic FileOpen and Path-bearing declarations out of scope. [Codex client configuration](https://learn.chatgpt.com/docs/extend/mcp?surface=cli)

## Require a state revision

Declare `expectedRevision` as a required ordinary string argument on a mutation that needs a precondition. Return the revision in the result of its paired query. For example, a query can return `"9007199254740993"`. The MCP caller includes that exact string in the tool's `arguments` object, and the CLI uses `--expectedRevision 9007199254740993`. The common operation parses canonical unsigned 64-bit decimal text and checks current owner state before applying the effect. Malformed text fails with `invalid_arguments`. A stale token returns `conflict` with `stale_revision`. The existing native context precondition and CLI `--parity-if-revision` remain available to operations that use them.

## Observe and cancel background work

Use a typed Start tool to admit the work and return a session-local job ID. A typed Status tool observes work and terminal outcomes. A typed Cancel tool requests cooperative cancellation. The application retains its existing worker and bounded terminal record. When a client loses a Start response, confirm the outcome through an authorized domain query before attempting another mutation. Disconnect and RPC cancellation can leave an admitted job active. The admitted job can be canceled by its job ID. A committed terminal result remains authoritative. [Background Jobs bindings](../examples/background_jobs/JobActions.h)

## Configure explicit local resources

`Parity::ResourceGrants` composes the existing Actions authority and Files. The Windows SDK can include this optional component for the verified NTFS slice. Trusted local configuration establishes a pinned NTFS resource root with an exact registry-issued principal, resource ID, and read, repository-write or restore-write purpose. Domain actions use the ID and a vetted root-relative entry. Applications can expose purpose-specific operations while the MCP adapter filters generic FileOpen and Path declarations.

Acquire and revoke grants on the authority owner. A lease can read a prefix of up to 64 KiB or prepare a new file from a caller-owned buffer. A worker may stage the file. The owner publishes it after checking the live grant again, and a collision preserves the existing target. Both resource revocation and session shutdown cancel outstanding leases. Apps that pass worker data to an external client must check authority again before publication. Keep payload bounds and retained results in the domain contract. The initial Windows scope excludes replacement, generic directory mutation, and crash recovery for staging. [Threat model](security/threat-model.md)
