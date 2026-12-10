# Application lifecycle

A Runtime *session* is one instance of an application from startup through shutdown. A factory supplies the definition and module. The *owner thread* controls that session and runs its callbacks. Pick the [entry model](Choose-your-integration-model.md) based on who will schedule that thread's work.

## Start a session

The framework Entry and a custom host use the same factory contract. The factory returns a name and an owned module in `ApplicationDefinition`. Use `ComposeManaged()` to connect services and optional actions or State. Add services in dependency order so they start after their dependencies. A failed start rolls back the services that started successfully. Each `Application` is single-use, including a failed start. [Managed app header](../../include/Parity/Application/ManagedApplication.h)

## Drive a session

| Call | What it does |
| --- | --- |
| `RunApplication()` | Creates, starts and drives a session until stop or failure. Your caller resumes after the session finishes. |
| `Application::Start()` | Composes and starts a session for a host that will drive it. |
| `Application::Tick()` | Runs one owner turn, including due timers and bounded ready work. The host controls event pumping and waiting. |
| `Application::NextDeadline()` | Reads the earliest pending Runtime timer deadline, if there is one. Future work can also arrive through a host notification. |
| `Application::Stop()` | Closes a running session. Inside an active callback, teardown waits until that callback returns. |

Blocking Runtime-owned execution can wait on idle. A host-owned session returns after each turn so the host can schedule its own events and rendering. A successful turn may report `WorkRemaining`, `Idle`, or `Stop`. Handle failure before reading the successful value. [Public lifecycle header](../../include/Parity/Application/Application.h)

## Close a session

When a turn requests stop or fails, Runtime closes the session. During close it clears pending timers, stops started services in reverse order and destroys the module. On host shutdown, cancel any pending host callbacks that would call Runtime and stop a still-running session on its owner thread. Quiesce producers before destroying the borrowed objects used by actions and callbacks.

If you also run workers, give them an explicit shutdown path and publish their results back to the owner. Avoid waiting on the owner for work that requires another owner turn. [Threading and shutdown](../architecture/threading.md) · [Background Jobs example](../../examples/background_jobs/README.md)

[Use your own main](Use-your-own-main.md) · [Run a host-owned loop](Host-owned-event-loop.md) · [Troubleshooting](Troubleshooting.md)
