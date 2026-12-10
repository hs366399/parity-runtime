# Headless background jobs

From the Runtime checkout, run `RunExamples.bat --example background-jobs` on Windows or `./RunExamples.sh --example background-jobs` on Linux. The launcher defaults to Release. The example needs a native C++20 build and the pinned spdlog submodule. It runs headless with the managed Runtime and has no graphics or MCP dependency.

In Windows Command Prompt at the Runtime root, build and launch it manually with these commands.

```bat
git submodule update --init third_party/spdlog
cmake --preset win-headless-debug -B build/background-jobs -DPARITY_BUILD_EXAMPLES=ON
cmake --build build/background-jobs --config Debug --target parity_background_jobs
build\background-jobs\Debug\parity_background_jobs.exe --headless
```

On Linux with a C++20 compiler and Ninja, use Bash at the Runtime root. Independent native Linux verification remains open.

```bash
git submodule update --init third_party/spdlog
cmake --preset portable-core-debug -B build/background-jobs-portable -DPARITY_BUILD_EXAMPLES=ON
cmake --build build/background-jobs-portable --target parity_background_jobs
./build/background-jobs-portable/parity_background_jobs --headless
```

The console starts one job over synthetic in-memory batches, prints coalesced progress, reports `Checksum 6734858680159`, and stops after State observers have seen the terminal result. Intermediate output depends on how often the owner wakes while the worker runs.

| Typed action | Result |
| --- | --- |
| `background.start(batches)` | Returns a session-local job ID after accepting 1–16 batches. A second active job returns a conflict. |
| `background.status(id)` | Reads the active job or most recent terminal job, including its phase, progress, and successful checksum. |
| `background.cancel(id)` | Requests cooperative cancellation of the active job. A committed job keeps its terminal result. |

The service owns one waiting worker. The worker checks cancellation between batches and wakes the owner after publishing immutable progress and one terminal output. The separate terminal slot works even while the action dispatcher is full. Only the owner commits the result in State. A cancellation accepted before commit wins even if the worker has already posted a checksum. Status retains the prior terminal result while the next job runs and replaces it when the next result commits.

Admission, the transition to cancelling, and terminal publication advance the revision observed by governed invocations. The worker's batch progress remains telemetry. [Managed MCP job contract](../../docs/managed-mcp.md#observe-and-cancel-background-work)

Managed retirement closes action admission before the service joins its worker. Use the built-in headless wait or a host adapter that reliably schedules an owner turn on wake. [Binding inventory](JobActions.h)

## Interactive CLI

On Windows, run `RunExamples.bat --example cli-background-jobs`. For a direct build, initialize `third_party/spdlog` and `third_party/nlohmann-json`, configure with `cmake --preset win-headless-debug -DPARITY_BUILD_EXAMPLES=ON -DPARITY_ENABLE_CLI=ON`, and run `cmake --build --preset win-headless-debug --target parity_cli_background_jobs`. Start `build\win-headless-debug\Debug\parity_cli_background_jobs.exe --interactive`. Native Linux verification remains open. [CLI syntax](../../docs/native-cli.md#run-an-interactive-session)

```text
background start --batches 16
background status --id 1
background cancel --id 1
background status --id 1
:quit
```

Use the returned job ID in later commands. Status reports completed and total batches, phase, and the checksum when available. The synthetic job can finish before a human submits cancellation. A committed job keeps its outcome and a late cancellation reports conflict. Keep the same CLI session open while observing a job. The example uses the original worker and action declarations. [CLI module](CliMain.cpp) · [Binding inventory](JobActions.h)
