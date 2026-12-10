# Troubleshooting

## Build and link

| Symptom | What to check |
| --- | --- |
| CMake cannot find the generator or preset | Use Windows Command Prompt or Linux Bash with the [required tools](System-requirements.md). Run presets from the directory containing `CMakePresets.json`. |
| `find_package(ParityRuntime)` fails in your own project | Set `ParityRuntime_DIR` to the directory holding `ParityRuntimeConfig.cmake`. Check that the install is complete and that architecture, compiler, linkage, Release configuration and CRT match. [Use the Windows SDK](Use-the-Windows-SDK.md) |
| The linker reports duplicate `main()` | If you own `main()`, omit `Parity::Entry` and `Parity::CliEntry` from that executable. [Choose your integration model](Choose-your-integration-model.md) |
| An installed component or a DLL is missing | Confirm the SDK includes the requested component and stage the matching DLLs for shared linkage. Start a new build directory after changing SDKs. [Standalone CMake example](../../examples/integration/CMakeLists.txt) |

## Start and drive the application

| Symptom | What to check |
| --- | --- |
| Startup returns an error before the first turn | Inspect the returned `Result`. Check the factory, owned arguments, module composition and service startup. A retry uses a new `Application`. |
| Your event loop stops responding | Use the [host-owned lifecycle](Host-owned-event-loop.md) to schedule short turns. Keep blocking work out of owner callbacks and leave waiting to the host. |
| A timer or worker result never arrives | Schedule another owner turn. Use `NextDeadline()` for timers and a host-native notification for other ready work. |
| A tick reports a conflict after shutdown | Cancel pending host callbacks when the session stops or fails. Schedule ticks only while the session is running and do so from its owner thread. |
| CLI or client discovery cannot see an action | Check the [CLI](Counter-CLI.md) or [local MCP](Connect-a-local-MCP-client.md) build profile and verify that the chosen caller has a grant for the action. |

For a reproducible starting point, run the smallest matching [example](Examples.md), then compare how your application links and schedules Runtime. [Application lifecycle](Application-lifecycle.md) · [Home](Home.md)
