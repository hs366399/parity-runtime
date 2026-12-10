# Counter CLI

Build Counter using the [Counter source build](Build-from-source.md#build-counter-for-the-cli-and-optional-mcp-walkthroughs) or the [SDK examples with CLI and MCP](Use-the-Windows-SDK.md#run-the-sdk-examples-with-cli-and-mcp). Open Command Prompt in the folder containing `parity_cli_counter.exe` (`build\wiki-counter\Debug` for the source build or `counter-workshop\build\Release` for the SDK lesson). The CLI adapts the Counter actions registered by the managed application. Ask the executable for its current command grammar.

```bat
parity_cli_counter.exe --help
parity_cli_counter.exe counter increment --help
parity_cli_counter.exe --parity-output=json counter increment --amount 0
```

The command help lists `--amount` as a required `int64` from 1 to 9,223,372,036,854,775,807. Zero returns `invalid_arguments` with reason `argument_out_of_range` and exit code 2.

For commands that share one Counter instance, enter interactive mode.

```bat
parity_cli_counter.exe --interactive
```

Enter the following lines at its input. The increment and the query each return `7` within that process.

```text
counter increment --amount 7
counter query
:quit
```

Type `:quit` to return to Command Prompt. One-shot invocations start a new managed session. Use the interactive command if a later command should see the same in-memory value.

[Connect a local MCP client](Connect-a-local-MCP-client.md) · [Home](Home.md)
