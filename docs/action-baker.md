# ActionBaker

ActionBaker exports an application's typed action declarations to a build-tree JSON manifest. The exporter runs on the build host and does not start application services. Counter uses the same action definitions for extraction and runtime binding.

From the Runtime root in Windows Command Prompt, initialize the logging dependency and build the Counter manifest with the Visual Studio preset.

```bat
git submodule update --init third_party/spdlog
cmake --preset win-headless-debug -DPARITY_BUILD_ACTION_BAKER=ON
cmake --build --preset win-headless-debug --target parity_counter_manifest
```

The Debug output is `build/win-headless-debug/examples/counter/manifests/Debug/parity_counter_manifest.json`, with a generated `.md` action reference beside it.

On Linux, use Bash at the Runtime root. The exporter runs on the build host. The portable recipe uses Python 3.10 or later and has independent native Linux verification pending.

```bash
git submodule update --init third_party/spdlog
cmake --preset portable-core-debug -DPARITY_BUILD_ACTION_BAKER=ON
cmake --build --preset portable-core-debug --target parity_counter_manifest
```

The Ninja output is `build/portable-core-debug/examples/counter/manifests/Debug/parity_counter_manifest.json`. A native test build also provides the manifest target. Python runs versioning, SHA-256 and reference generation.

To write the raw descriptor payload directly to an existing directory, run the exporter with an explicit destination:

**Windows (Command Prompt)**

```bat
build\win-headless-debug\Debug\parity_action_baker.exe --output build\counter.payload.json
```

**Linux (Bash)**

```bash
./build/portable-core-debug/parity_action_baker --output build/counter.payload.json
```

## Application provider

Enable `PARITY_BUILD_ACTION_BAKER` in the producer or use the Windows SDK's optional `ActionBaker` component. In a standalone project, call `find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ActionBaker)` and include `ParityRuntime_ACTION_MANIFEST_CMAKE`. Define `Parity::Tools::ActionBaker::DescribeApplicationActions()` from `Provider.h` in an application-specific host source. Return the owning descriptors from `ExtractActionDescriptors` over the same definitions used for the application. Ordinary runtime-only registrations can still use the registry and have no static descriptor unless included in this provider. [Windows SDK](windows-sdk.md)

```cmake
add_executable(my_action_baker DescribeMyActions.cpp)
target_link_libraries(my_action_baker PRIVATE Parity::ActionBakerEntry)
target_compile_features(my_action_baker PRIVATE cxx_std_20)
parity_add_action_manifest(my_manifest EXPORTER my_action_baker)
```

An application using a shared Windows build should place its exporter alongside the Parity DLLs or make them available on its host runtime search path. Keep its provider and exporter in a native build when cross-compiling the target application. The helper exposes its generated file through the `PARITY_MANIFEST_OUTPUT` target property. Extra metadata files can be listed with `DEPENDS`; the executable and its linked provider already participate in the dependency graph.

The output describes the app's action IDs, types, numeric ranges, risk, and semantic metadata. Exact integers are written as JSON numbers. Consumers that need all 64 bits must read them with a lossless integer parser. The versioned format and its hash apply to this intermediate application artifact. The MCP adapter has a separate wire contract.

## Compatibility check

From the Runtime root, compare the versioned build output with the checked-in Counter baseline. A breaking change returns exit code 1. Malformed or unsupported artifacts return 2. Additive actions, metadata, description changes and an unchanged contract return 0.

**Windows (Command Prompt)**

```bat
python -B tools/action_baker/action_manifest.py diff tests/action_baker/baseline/counter-v1.json build/win-headless-debug/examples/counter/manifests/Debug/parity_counter_manifest.json
```

**Linux (Bash)**

```bash
python3 -B tools/action_baker/action_manifest.py diff tests/action_baker/baseline/counter-v1.json build/portable-core-debug/examples/counter/manifests/Debug/parity_counter_manifest.json
```

## View binding cross-checks

An opt-in compiled view can take an ActionBaker target through `ACTION_MANIFEST`. The view build validates its source-located business references against the canonical artifact. Its native adapter still checks exact definitions and live registrations. The exporter builds and runs without constructing views, so changes to widget placement and IDs do not alter the application manifest.

## Tool definition lint

Keep the application-owned tool documentation sidecar next to the descriptor provider. Lint version 1 requires every action and parameter from the verified manifest, the matching schema revision and parameter kind, a parameter description and unit, and stated preconditions and effects. The sidecar repeats declared ranges and enum choices so the linter can detect stale prose metadata. Ranged and enum parameters include an example.

The linter checks a fixed vocabulary of GUI-only terms. Technical review covers whether the descriptions are useful, tools duplicate one another, and user-facing diagnostics explain how to recover. The sidecar and lint policy are independent of the v1 manifest digest and runtime schema. [Counter sidecar](../examples/counter/ToolDocumentation.json)

From the Runtime root, check the sidecar against the generated manifest.

**Windows (Command Prompt)**

```bat
python -B tools/action_baker/tool_definition_lint.py build/win-headless-debug/examples/counter/manifests/Debug/parity_counter_manifest.json examples/counter/ToolDocumentation.json
```

**Linux (Bash)**

```bash
python3 -B tools/action_baker/tool_definition_lint.py build/portable-core-debug/examples/counter/manifests/Debug/parity_counter_manifest.json examples/counter/ToolDocumentation.json
```

The Counter sidecar should pass for four tools.
