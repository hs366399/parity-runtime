# Examples

Start with an example that matches the kind of application you want to build. From the Runtime checkout, list the available IDs and select one. The launcher builds the requested target and initializes the pinned dependencies it needs.

**Windows (Command Prompt)**

```bat
RunExamples.bat --list
RunExamples.bat --example hello-world-console
```

**Linux (Bash)**

```bash
./RunExamples.sh --list
./RunExamples.sh --example hello-world-console
```

Use `--config Debug` for a Debug build, or `--build-only` to compile without running. Arguments after a standalone `--` go to the selected executable. [Windows tools and verification scope](System-requirements.md)

## Start a new program

| Launcher ID | What to try |
| --- | --- |
| `hello-world-console` | Run the built-in greeting, then [create an independent Hello World](First-managed-application.md). |
| `counter` | Observe two native calls changing the same Counter. [Counter source](../../examples/counter/README.md) |
| `cli-counter` | Inspect generated help and increment the same value across interactive commands. [Counter CLI](Counter-CLI.md) |
| `cli-mcp-counter` | Enable optional authenticated loopback access and read the same live value through a client. [Local MCP setup](Connect-a-local-MCP-client.md) |

## Integrate Runtime into an existing program

| Launcher ID | What to try |
| --- | --- |
| `integration-custom-main` | See the host run before and after a blocking Runtime session. Try `-- --fail-start` to see the host handle startup failure. [Use your own main](Use-your-own-main.md) |
| `integration-host-loop` | Interleave host updates with Runtime turns and a timer. Try `-- --close-early` to stop with the timer pending. [Host-owned event loop](Host-owned-event-loop.md) |

Both integration examples also build from a [standalone installed-SDK project](Use-your-own-main.md#build-both-examples-with-an-installed-sdk).

## Explore longer-running applications

| Launcher ID | What to try |
| --- | --- |
| `background-jobs` | See a worker hand back a result to the owner. [Background Jobs](../../examples/background_jobs/README.md) |
| `cli-background-jobs` | Start a job, inspect progress and request cancellation from the CLI. [State and background jobs](Developer-reference.md#state-workers-and-background-jobs) |
| `vault` | Back up, compare, verify and restore disposable files on fixed local NTFS. Prepare the repository and policy from the [Vault walkthrough](Vault-walkthrough.md) before starting the interactive example. |

See the [example registry](../../tools/examples/registry.json) for the complete list and platform availability. This revision's integration examples were verified on Windows. [Troubleshooting](Troubleshooting.md) · [Home](Home.md)
