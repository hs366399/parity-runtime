# Add Runtime to an existing application

Start with one operation that already works, such as reading a document count or a project statistic. Keep its existing service and tests. Decide how much Runtime should own before choosing a library target.

1. [Choose your integration model](Choose-your-integration-model.md) based on whether Runtime can run a blocking session or the host must schedule its own work.
2. Run the [custom-main](Use-your-own-main.md) or [host-owned loop](Host-owned-event-loop.md) example outside the application first. It gives you a known working build and shutdown sequence.
3. Link the component you need from the [SDK or source build](Use-the-Windows-SDK.md). Bind a read-only operation to the original service before exposing mutations. Keep its caller grants explicit and retain the service until its use through Runtime has ended. [Actions and bindings](Developer-reference.md#actions-and-manifests)
4. Run the original user workflow and compare its result with the new Runtime call. Both should read the same service. Check permission denials and verify that shutdown stops work before service destruction.

The two console integrations are runnable examples. The Qt and engine sections below describe how to adapt their host-loop pattern using a framework you already own.

## Qt applications

Keep `QApplication` or `QGuiApplication` and its event loop. If the selected operation touches Qt objects owned by the UI thread, drive the Runtime session on that thread. Start it once your services are ready. Use a `QTimer` or a queued call to a receiving object on the owner thread to schedule a single `Tick()`. Use `NextDeadline()` to update the timer whenever you finish a turn. A worker or other source of work can post a notification rather than call `Tick()` itself.

For a first integration, bind a query to an existing service used by one UI control. Compare the UI value with the Runtime query. A handler that needs a Qt object must obey its thread affinity. If Runtime owns a different thread, use an explicit handoff and publish the result back on the appropriate owner. On close, cancel scheduled turns, disable work notifications, and stop Runtime before the model or controller it uses is destroyed. [Qt timers](https://doc.qt.io/qt-6/qtimer.html#details) · [Qt object thread affinity](https://doc.qt.io/qt-6/threads-qobject.html#qobject-reentrancy)

## Game engines and frame-driven applications

Keep the engine bootstrap, frame scheduler, input and rendering. Start the session after the chosen domain service is initialized. Register one owner-turn callback in the engine's existing update phase. Keep that phase on the thread that called `Start()`. If `Tick()` reports work remaining, arrange another turn at a suitable engine scheduling point so other phases continue to run. An editor query, such as a project statistic, is a practical first capability because you can compare it with the editor's existing readout.

An engine that idles between frames should schedule Runtime deadlines and other notifications through its own scheduler. Keep frame rate under engine control. Remove the update hook, quiesce producers and stop the session before unloading the service or scene the handler uses. [Host-owned timer example](Host-owned-event-loop.md)

## Existing command-line tools

Keep `main()`, the command parser and your published command names, output, and exit codes. Start by binding one existing service operation and calling it through the typed native path. Pass the result back to the existing CLI formatter. Keep diagnostics on stderr when stdout carries data consumed by scripts.

If you want Runtime to handle tokens for a subset of your commands, use `Parity::Cli`. This target lets your own host provide an authorized caller and invoke from its owner thread, or submit a command for a later owner turn. `Parity::CliEntry` instead supplies a process entry point for a standalone command interface. [Embedded CLI API](../native-cli.md#call-from-a-managed-or-embedded-session) · [Custom-main example](Use-your-own-main.md)

## Use only the components you need

An existing application's first Runtime dependency might be `Parity::Core` for foundational types, `Parity::App` for lifecycle, or `Parity::Actions` for typed operations and governed invocation. Add managed composition when you want its service and action binding surface. Add CLI or local MCP when the application needs those interfaces. Use the [target map](Developer-reference.md) to check dependencies before introducing a new one.

[Integration models](Choose-your-integration-model.md) · [Application lifecycle](Application-lifecycle.md) · [Examples](Examples.md)
