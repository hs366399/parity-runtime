# Native CLI invocation

`Parity::Cli` lets a managed application or an embedded host invoke its existing typed actions from command tokens. Enable it for a source build with `PARITY_ENABLE_CLI=ON` and initialize the pinned `third_party/nlohmann-json` submodule, or request the `Cli` component from an SDK built with that option. The adapter uses the existing Runtime registry and dispatcher. [Windows SDK](windows-sdk.md)

## Command tokens

Each dot-separated part of an ActionID becomes an exact, case-sensitive command word. For example, `counter.increment` projects to `counter increment`. The token span starts with the command words. Choose one way to supply business arguments.

| Form | Example |
| --- | --- |
| Named scalars using exact descriptor names | `counter increment --amount 3` or `counter increment --amount=3` |
| Positional scalars in descriptor order after `--` | `counter increment -- 3` |
| A JSON object with exact argument keys | See the shell examples below. |

For a program that declares the Counter actions, these commands pass the same JSON object as one argument. Run them from the directory containing the executable. The Bash example shows POSIX quoting for a CLI build. Native Linux CLI verification remains open.

**Windows (Command Prompt)**

```bat
parity_cli_counter.exe counter increment --parity-args-json "{\"amount\":3}"
```

**Linux (Bash)**

```bash
./parity_cli_counter counter increment --parity-args-json '{"amount":3}'
```

The optional `--parity-if-revision` control supplies the expected domain revision as an unsigned decimal value. Put it before positional `--` when using positional mode. Everything after the separator is data. To pass a scalar text starting with `--` by name, attach it with `=`.

Scalars require explicit values. Use `true` or `false` for booleans and the declared symbol for an enum. A missing top-level optional is empty. A scalar value spelled `null` is literal text. Use the JSON object for explicit nulls, records and arrays. Shared codecs apply nested field rules. In JSON, use `1.0` or `1e0` for a floating field and an integer token for an integer field.

The CLI validates UTF-8 and uses the existing caps of 64 tokens, 4,096 bytes per token and 32 KiB in total. The entire decoded argument object uses one shared codec budget. Admission diagnostics can identify a one-based token index or a safe declared name. The parser avoids reflecting supplied values or JSON fragments.

## Call from a managed or embedded session

Include `<Parity/Cli/Cli.h>` and link `Parity::Cli`. Issue a local principal through the session's `ActionAuthority` with explicit grants. Supply it together with a bounded invocation ID in `Parity::Cli::Caller`. Call `Invoke` on the Runtime owner while its dispatcher is idle, or call `Submit` and let the next owner turn run the command. The ticket settles with the native named result. Revocation, cancellation and registration retirement are checked through the existing dispatcher. [Managed and embedded verification source](../tests/cli/CliDispatchTests.cpp)

## Run one command from the process

Link the executable with `Parity::CliEntry`, available in the source and installed CLI profiles. Include `<Parity/Cli/Entry.h>` and supply `Parity::CreateApplication()` and `Parity::Cli::ConfigureEntry()`. The application factory returns a managed module with Actions enabled. `ConfigureEntry()` supplies the program name, local principal identity and explicit grants. Reserve stdout for the CLI response and route application logs and progress to stderr. The existing `Parity::Entry` remains available for applications using legacy launch.

```cpp
Parity::Cli::EntryOptions Parity::Cli::ConfigureEntry() noexcept
{
    return {"my-tool", "local_console", {.read = true, .mutateReversible = true}};
}
```

For an application declaring the Counter actions, use these process forms.

```text
my-tool --version
my-tool --help
my-tool counter increment --help
my-tool counter increment --amount 3
my-tool --parity-output=json counter increment --amount 3
my-tool --headless -- application-arguments
```

One-shot actions and help start a headless session and close it before the response is published. Help uses the authorized live catalog, so it needs the application's local services to start. `--version` skips startup. Startup composition and services prepare the session without running the ordinary module tick or its timers for these routes. Applications own resource configuration and coordination of concurrent processes. Command values never enter startup arguments. Using the existing `--` forwarding form puts literal values in startup arguments and follows the existing launch path. The CLI creates no listener.

## Process result and exit status

Human text is the default. `--parity-output=json` must precede the command and selects one UTF-8 JSON object with a final LF on stdout. It applies to success and failure. Stdout is empty for human errors, with messages and usage hints on stderr. Machine error reasons and human token positions identify safe failures without copying application error text, paths or supplied values. A wide integer is emitted as exact decimal digits. Use a JSON reader that preserves integers if scripts handle 64-bit results.

| Exit | Meaning |
| --- | --- |
| 0 | Successful response, including help and version |
| 2 | Invalid command or arguments |
| 3 | Access or approval denied |
| 4 | Startup, action or infrastructure failure |
| 5 | Publication failure |
| 130 | Cooperative cancellation |

Version 1 machine success is `{"schema":1,"ok":true,"value":3}`. Failure is `{"schema":1,"ok":false,"error":{"code":"not_found","reason":"cli_unknown_command"}}`. Error `reason` appears when an approved reason applies. Each complete response fits within 64 KiB, including its LF. Large collections should be returned through a paged action. If the action succeeded but its result could not be rendered, the machine failure includes `"action_completed":true`. Use a domain query to confirm committed effects before deciding whether another action is appropriate. A failed OS write can leave an incomplete stream. A job start returns the declared job acknowledgement or ID.

Embedded applications can format values with `<Parity/Cli/Output.h>` and generate authorized help with `<Parity/Cli/Help.h>`.

## Run an interactive session

Start with `my-tool --interactive [-- APP_ARGS…]`. This starts a headless managed session and preserves its state across commands. An explicit `--` forwards startup arguments. Type `:help` for authorized commands, `COMMAND --help` for details, or `:quit` to close. Interactive responses are human-readable. The machine output flag is for one-shot commands.

Enter one UTF-8 command per line. Spaces and tabs separate tokens outside quotes. Single quotes preserve their contents. In double quotes, `\"` and `\\` escape a quote or backslash. Other backslashes are literal. Adjacent quoted and unquoted spans form one token. For example:

```text
counter increment --amount=7
counter decrement -- 3
counter query
fixture select_many --parity-args-json '{"paths":["a b.wav"],"mode":"fast"}'
:quit
```

Each line is bounded to 32 KiB with the same token limits as one-shot commands. Blank lines are ignored. Invalid or overlong lines report a safe diagnostic and the next line can proceed. Job IDs and status are defined by the application. Start, observe and cancel a background job through its typed commands in the same session.

The input queue holds up to eight lines. Responses are written in receive order, while the managed owner continues timers, State and other work under I/O backpressure. EOF processes buffered lines in order. `:quit` discards lines after it. Ctrl+C requests cooperative session stop and returns 130. An output stall or an unrenderable action result returns 5. If the action already succeeded, the diagnostic says so. Use the Windows console or local anonymous byte pipes for interactive I/O. Native Linux terminal and pipe verification remains open.
