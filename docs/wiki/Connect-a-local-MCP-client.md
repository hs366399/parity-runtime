# Connect a local MCP client

Counter's human CLI and authenticated local MCP endpoint share one in-memory Counter. The agent grant permits `counter.query`. The human CLI can increment the value and then watch the agent read it.

## Start Counter

1. Open Windows Command Prompt in the folder containing `parity_cli_counter.exe` from the [Counter build](Counter-CLI.md). Generate a fresh bearer for this launch. The command uses Python to generate the secret without displaying it. Enter it directly in Command Prompt, where the loop variable uses one percent sign.

```bat
for /f %T in ('python -c "import secrets; print(secrets.token_hex(32))"') do @set "PARITY_MCP_COUNTER_BEARER=%T"
```

2. Choose a free nonzero port. Start Counter in a second console so it inherits the bearer and the first prompt stays available for the client.

```bat
start "Parity Counter" parity_cli_counter.exe --interactive -- --mcp 8765
```

3. In Counter's console, enter this command. It returns `7`.

```text
counter increment --amount 7
```

## Read the value from the client

Start a Streamable HTTP client from the first prompt so it inherits the bearer. Configure it to use `http://127.0.0.1:8765/mcp`, MCP protocol `2025-11-25`, and the bearer from `PARITY_MCP_COUNTER_BEARER`. Use the same port in both places. The [managed MCP guide](../managed-mcp.md#use-the-counter) includes a Codex CLI configuration example.

Authorized discovery with `tools/list` shows `counter.query`. Call it with `{}` and compare the response with `counter query` in Counter's console. The tool returns `value` of `7` and `changed` of `false`.

Type `:quit` in Counter's console when finished, then clear the bearer from the first prompt.

```bat
set "PARITY_MCP_COUNTER_BEARER="
```

If startup fails, check the port and verify the build enabled MCP. For an authentication error, confirm both processes inherited the same fresh bearer and the client uses the exact IPv4 loopback URL. Keep the bearer out of command arguments, saved client configuration, and logs.

## Check the connection without a signed-in client

From the Runtime source root in Command Prompt, run the independent fixture against the source build. It opens a separate listener with a fresh credential, exercises the human command, and checks the visible tool catalog and the shared value. A passing run exits successfully.

```bat
python -B tests\mcp\ManagedCounterClient.py build\wiki-counter\Debug\parity_cli_counter.exe combined
```

[Counter CLI](Counter-CLI.md) · [Home](Home.md)
