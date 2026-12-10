# Runtime integration examples

Both programs own `main()`. `CustomMain.cpp` runs one blocking Runtime session and maps startup failure to the host's exit status. `HostLoop.cpp` interleaves host updates, Runtime turns, a timer and shutdown.

From the Runtime checkout, choose the example that matches how your host starts and drives Runtime.

**Windows (Command Prompt)**

```bat
RunExamples.bat --example integration-custom-main
RunExamples.bat --example integration-host-loop
```

**Linux (Bash)**

```bash
./RunExamples.sh --example integration-custom-main
./RunExamples.sh --example integration-host-loop
```

You can also copy this directory and build it with an installed Windows SDK. Independent native Linux verification remains open. [Standalone project](../../docs/wiki/Use-your-own-main.md#build-both-examples-with-an-installed-sdk) · [Host loop walkthrough](../../docs/wiki/Host-owned-event-loop.md)
