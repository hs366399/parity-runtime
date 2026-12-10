# Run Runtime in a host-owned event loop

Keep the host's event or update loop in control. This console example prints its own updates, calls Runtime for one turn at a time, and waits for a Runtime timer in the host. A GUI toolkit or engine would use its own timer or scheduling callback in that same place.

## Try the example

From the Runtime checkout, run:

**Windows (Command Prompt)**

```bat
RunExamples.bat --example integration-host-loop
```

**Linux (Bash)**

```bash
./RunExamples.sh --example integration-host-loop
```

Or [build both integration examples against an installed SDK](Use-your-own-main.md#build-both-examples-with-an-installed-sdk) and run `build\Release\parity_integration_host_loop.exe` from the standalone project directory.

```text
Host: update
Runtime: timer scheduled
Host: wait for timer
Host: update
Runtime: timer fired
Host: shutdown
```

If the deadline has already arrived by the end of the first turn, the host advances directly to the next update and the wait line is absent. [Full C++ source](../../examples/integration/HostLoop.cpp)

## Schedule one Runtime turn at a time

The example links `Parity::ManagedApp` and creates an `Application` on the thread that will control it.

1. `Start()` builds and starts the session. Check the result before scheduling the first turn. A failed start consumes that session, so a retry uses a new `Application`.
2. Do a unit of host work, then call `Tick()`. Runtime processes a bounded batch of ready work, due timers and, if the session is still running, the module callback. `Tick()` leaves waiting and event pumping to the host.
3. If the result is `WorkRemaining`, arrange another turn at the next suitable host scheduling point. Let the host handle its own events between turns.
4. If the result is `Idle`, read `NextDeadline()` for the next Runtime timer. Set a host timer, or arrange a host-native notification for work that arrives before the deadline. `AppContext::Wake()` wakes Runtime's own wait path. Your external loop needs its own way to schedule the owner thread.
5. On `Stop` or a failure, retire the session from the host scheduler. At host shutdown, call `Stop()` for a session that's still running, before destroying any services or callbacks it uses.

```mermaid
flowchart TD
    A[Host processes its own work] --> B[Run one Runtime turn]
    B --> C{Result}
    C -->|Work remains| A
    C -->|Idle| D[Wait for a host notification or timer]
    D --> A
    C -->|Stop or error| E[Retire Runtime scheduling]
```

The console host can use `sleep_until` because its only scheduled work is the example timer. A toolkit thread that must remain responsive uses its event loop's timer instead. Keep `Start()`, `Tick()`, `NextDeadline()`, and `Stop()` on the owner thread. Queue another callback to the owner rather than calling `Tick()` recursively from a callback.

## Try shutdown and failure

With the installed-SDK build, run these independently from the standalone project directory:

```bat
build\Release\parity_integration_host_loop.exe --close-early
build\Release\parity_integration_host_loop.exe --fail-timer
```

`--close-early` asks the host to close immediately after the first turn. You see `Host: close requested` and `Host: shutdown`. Runtime cancels the pending timer during teardown. With `--fail-timer` the timer returns an error, the host prints `Host: tick failed: Example timer failed` on stderr and exits unsuccessfully. There's no further turn. Use `--` before the same options when running through the launcher.

Start with the [lifecycle reference](Application-lifecycle.md) if you need to reason about cleanup order. The [existing-app guide](Integrate-into-an-existing-application.md) maps these same steps to Qt, frame-driven hosts and existing CLI programs.

[Previous: Use your own main](Use-your-own-main.md) · [Examples](Examples.md) · [Troubleshooting](Troubleshooting.md)
