# Parity HelloWorld console

HelloWorld uses the managed entry point, prints a greeting, and exits. From the Runtime checkout, choose the framework-owned entry or the custom-main version. The custom version owns the process entry and calls `RunApplication` with the same module.

**Windows (Command Prompt)**

```bat
RunExamples.bat --example hello-world-console
RunExamples.bat --example hello-world-custom-main
```

**Linux (Bash)**

```bash
./RunExamples.sh --example hello-world-console
./RunExamples.sh --example hello-world-custom-main
```

Both print `Hello from Parity HelloWorld (headless)`. Use `--help` on the framework-owned executable to see its entry options. The custom-main executable takes no Runtime arguments. Independent native Linux verification remains open.

## Build and run the smoke tests

From the Runtime root, initialize spdlog, configure with examples and tests enabled, and build both executables. The smoke tests run the greeting and entry modes.

**Windows (Command Prompt)**

```bat
git submodule update --init third_party/spdlog
cmake --preset win-headless-debug -DPARITY_BUILD_EXAMPLES=ON -DPARITY_BUILD_TESTS=ON
cmake --build --preset win-headless-debug --target parity_hello_world parity_hello_world_custom_main
build\win-headless-debug\Debug\parity_hello_world.exe --headless
build\win-headless-debug\Debug\parity_hello_world_custom_main.exe
ctest --preset win-headless-debug -R "^parity[.]smoke[.]hello_world_"
```

**Linux (Bash)**

```bash
git submodule update --init third_party/spdlog
cmake --preset portable-core-debug -DPARITY_BUILD_EXAMPLES=ON -DPARITY_BUILD_TESTS=ON
cmake --build --preset portable-core-debug --target parity_hello_world parity_hello_world_custom_main
./build/portable-core-debug/parity_hello_world --headless
./build/portable-core-debug/parity_hello_world_custom_main
ctest --preset portable-core-debug -R '^parity[.]smoke[.]hello_world_'
```

See [Build from source](../../docs/wiki/Build-from-source.md) for a build without the test suite, or try the [installed Windows consumer](../installed_sdk/quickstart/README.md).
