# Choose your integration model

An existing application can keep its startup, event loop, renderer, user interface, and domain services. Start with one operation you already have. Choose where Runtime fits based on who needs to drive execution.

| Model | Who owns `main()`? | Who schedules work? | Start here |
| --- | --- | --- | --- |
| Framework-owned entry | `Parity::Entry` supplies it. You supply `Parity::CreateApplication()`. | Runtime drives the session. | A new console program or the [Hello World lesson](First-managed-application.md). |
| Developer-owned entry | Your executable supplies it. Link `Parity::ManagedApp` for a managed module. | A call to `RunApplication()` drives a session until it finishes. | A tool with custom initialization, argument handling, or exit codes. [Use your own main](Use-your-own-main.md) |
| Host-owned lifecycle | Your host supplies it and creates a Runtime `Application`. | Your host decides when to start, tick, and stop a session. | A Qt event loop, engine update loop, or other scheduled host. [Run the host loop example](Host-owned-event-loop.md) |
| Selective components | Your host supplies it. Link the libraries that provide the features you need. | Your host follows each selected component's ownership contract. | Start with one feature such as native typed actions. [Integration checklist](Integrate-into-an-existing-application.md) |

In the developer-owned entry model, your startup and teardown code surround a blocking `RunApplication()` call. This suits a command-line tool that can give Runtime control for the duration of a session. A Qt or engine thread that must keep processing its own events uses the host-owned model. Executables with their own `main()` omit `Parity::Entry` and the framework-owned CLI entry target.

For a host-owned session, call `Application::Start()` when the host is ready, then schedule `Tick()` on the thread that owns the session. A tick runs a turn of ready Runtime work. It leaves event pumping and waiting to the host. Schedule another turn when work remains. During idle periods, use `NextDeadline()` for the next Runtime timer and arrange host-native notifications for other work. A failed or stopped session needs no further ticks. At host shutdown, call `Stop()` for a session that is still running and retire callbacks before destroying services they borrow. [Threading and shutdown](../architecture/threading.md) · [Public lifecycle header](../../include/Parity/Application/Application.h)

Run the [generic integration examples](Examples.md#integrate-runtime-into-an-existing-program) before adapting them to your own loop. The [existing-app guide](Integrate-into-an-existing-application.md) explains where to put the Runtime turn in a Qt app, engine, or existing CLI.

[Home](Home.md) · [Build a standalone application](First-managed-application.md)
