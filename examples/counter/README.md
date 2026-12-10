# Headless Counter

`parity_counter` runs a deterministic console demonstration using `Parity::ManagedApp` and `Parity::Entry`. The application grants its owner and worker separate reversible-mutation principals. The owner increments the Counter to 4. The worker submits a second increment through the same registered action. The managed tick delivers it on the owner thread and checks that the value is 7.

## Build and run

From the Runtime checkout, run `RunExamples.bat --example counter` on Windows or `./RunExamples.sh --example counter` on Linux. The launcher defaults to Release. For a manual build initialize `third_party/spdlog` with `git submodule update --init third_party/spdlog`.

Enable the executable with `PARITY_BUILD_EXAMPLES`. In Windows Command Prompt, use the headless preset from the Runtime root.

```bat
cmake --preset win-headless-debug -B build/counter-win -DPARITY_BUILD_EXAMPLES=ON
cmake --build build/counter-win --config Debug --target parity_counter
build\counter-win\Debug\parity_counter.exe
```

On Linux with a C++20 compiler and Ninja, use Bash at the Runtime root. Independent native Linux verification remains open.

```bash
cmake --preset portable-core-debug -B build/counter-portable -DPARITY_BUILD_EXAMPLES=ON
cmake --build build/counter-portable --target parity_counter
./build/counter-portable/parity_counter
```

A successful run prints these three lines.

```text
Direct increment returned 4
Queued increment returned 7
Counter value is 7
```

## Service actions

| Action ID | Arguments | Success value | Declared risk |
| --- | --- | --- | --- |
| `counter.increment` | Positive signed 64-bit amount | Value after increment | Reversible mutation |
| `counter.decrement` | Positive signed 64-bit amount | Value after decrement | Reversible mutation |
| `counter.reset` | None | Zero | Destructive mutation |
| `counter.query` | None | Current value | Read |

The value starts at zero and can span the signed 64-bit range. A zero or negative amount returns `InvalidArguments`. An arithmetic overflow or underflow returns `Conflict`. The value is unchanged on failure.

The service's domain revision advances on each change. A reset at zero preserves the revision. All four bindings can check an expected domain revision. The headless policy fixture uses the same actions for a governed named caller and a typed caller, with explicit approval for reset.

`CounterActions.h` pairs each definition with a typed handler and its live revision hook. The console calls `ManagedAppContext::BindActions` during composition. The same inventory supplies `DescribeCounterActions()` to ActionBaker without creating a Counter or evaluating live hooks. Low-level callers of `BindCounter()` own the returned scope and keep the service alive until that scope closes. The business fixture links only Actions.

## Test

The regular CTest suite builds the service and its test fixture when `PARITY_BUILD_TESTS` is enabled. It checks the shared caller path, numeric boundaries, partial registration rollback, a full queue, cancellations, reentry, and teardown. Run it from the Runtime checkout after configuring and building the headless preset with tests enabled.

**Windows (Command Prompt)**

```bat
ctest --preset win-headless-debug -R "^parity[.]integration[.]counter_"
```

**Linux (Bash)**

```bash
ctest --preset portable-core-debug -R '^parity[.]integration[.]counter_'
```

The authenticated MCP Counter proof reuses this service. The independent HTTP client and Codex CLI exercised its actions over loopback.

## MCP Counter

On Windows, run the launcher with an installed, signed-in Codex CLI:

```bat
RunExamples.bat --example mcp-counter
RunExamples.bat --example mcp-counter --prompt "Use counter.query to read the current value."
```

The launcher creates a disposable headless Counter and a single Codex CLI run with per-run Streamable HTTP configuration. Both child processes receive the same fresh bearer through `PARITY_MCP_COUNTER_BEARER`. The process pair uses the local loopback endpoint and its lifetime ends with the launcher. Choose `--codex <path-to-codex.exe>` to select another installed CLI. The default host profile grants reads. `--mutable` selects the existing mutable Counter profile. Codex tool approvals remain in force. [Codex MCP configuration](https://learn.chatgpt.com/docs/extend/mcp?surface=cli)

For a manual build, the example target requires MCP and the pinned HTTP and JSON submodules. The connection helper accepts the built host executable.

```bat
git submodule update --init third_party/spdlog third_party/cpp-httplib third_party/nlohmann-json
cmake --preset win-debug -B build/mcp-counter -DPARITY_BUILD_EXAMPLES=ON -DPARITY_ENABLE_MCP=ON -DPARITY_BUILD_TESTS=OFF
cmake --build build/mcp-counter --config Release --target parity_mcp_counter_host
python -B tools/examples/counter_session.py .\build\mcp-counter\Release\parity_mcp_counter_host.exe
```

The native host accepts `read-only` or `counter`. It reads the launch credential from its environment, reports readiness with the bound port, and stops when stdin closes.

## Interactive CLI

On Windows, run `RunExamples.bat --example cli-counter`. The launcher enables the optional source CLI and initializes the pinned JSON and logging dependencies. For a direct build, initialize both with `git submodule update --init third_party/spdlog third_party/nlohmann-json`, configure with `cmake --preset win-headless-debug -DPARITY_BUILD_EXAMPLES=ON -DPARITY_ENABLE_CLI=ON`, then run `cmake --build --preset win-headless-debug --target parity_cli_counter`. Start `build\win-headless-debug\Debug\parity_cli_counter.exe --interactive`. [CLI syntax](../../docs/native-cli.md#run-an-interactive-session)

```text
counter increment --amount 7
counter decrement -- 3
counter query
:quit
```

The session returns `7`, `4`, then `4`. A fresh process starts at zero. The CLI module uses the same `CounterActionDetails::bindings` as the managed demo and ActionBaker. Its local principal can read and make reversible changes. The launcher advertises the verified Windows configuration. Native Linux evidence remains open. [CLI module](CliMain.cpp)

## Managed CLI and MCP

From Command Prompt, [generate a fresh bearer and configure your client](../../docs/wiki/Connect-a-local-MCP-client.md#start-counter). Both processes need the same private `PARITY_MCP_COUNTER_BEARER` environment variable. Choose the launcher or manual build from the Runtime root in Command Prompt. The Windows launcher starts the combined interactive session on port 8765. In a manual build, choose a free port with the application option `--mcp PORT`.

```bat
RunExamples.bat --example cli-mcp-counter
```

```bat
git submodule update --init third_party/spdlog third_party/cpp-httplib third_party/nlohmann-json
cmake --preset win-headless-debug -B build/managed-counter -DPARITY_BUILD_EXAMPLES=ON -DPARITY_ENABLE_CLI=ON -DPARITY_ENABLE_MCP=ON
cmake --build build/managed-counter --config Debug --target parity_cli_counter
build\managed-counter\Debug\parity_cli_counter.exe --interactive -- --mcp 8765
```

Enter `counter increment --amount 7` in the console, then call `counter.query` on the local client. Its structured result reports value 7 with no change from the query. `counter query` in the console reads the same value. The agent grant permits queries. `:quit` shuts down both frontends.

To serve the same read-only tools without the interactive console, use `--headless -- --mcp 8765`. Ctrl+C or Ctrl+Break ends that session on Windows. A one-shot CLI command or an interactive session without the explicit application option runs without a listener. [Managed MCP setup](../../docs/managed-mcp.md)
