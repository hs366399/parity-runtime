# Parity Runtime

**One core. Equal capabilities.**

What if software were designed for people and AI agents from the start? Parity Runtime is an open-source C++20 framework for building **human-and-agent-native applications**, from command-line tools and background services to desktop applications.

A person can start a backup, and an authorized agent can find or verify a previous one. Both use the same application and data. Developers build the functionality once and decide what each caller can do. [Explore the idea behind Parity](docs/wiki/Home.md)

## Quick start

Use a C++20 compiler, Git, Python 3.10 or later and CMake 3.25 or later. The Windows walkthrough uses Visual Studio 2026 with the Desktop development with C++ workload and CMake 4.2 or later. From the source checkout, run the examples below.

**Windows (Command Prompt)**

```bat
RunExamples.bat --example hello-world-console
RunExamples.bat --example counter
RunExamples.bat --example background-jobs
```

**Linux (Bash)**

```bash
./RunExamples.sh --example hello-world-console
./RunExamples.sh --example counter
./RunExamples.sh --example background-jobs
```

The launcher initializes the pinned dependencies required by the chosen example. Hello World prints `Hello from Parity HelloWorld (headless)`. The source tree also provides a portable headless preset for a C++20 toolchain with Ninja. Independent Linux verification for this alpha candidate is open. [Build from source](docs/wiki/Build-from-source.md)

## Learn Runtime

- [Getting started](docs/wiki/Home.md#getting-started) · [Build your first standalone app](docs/wiki/First-managed-application.md) · [Counter CLI](docs/wiki/Counter-CLI.md)
- [Keep your own `main()` and event loop](docs/wiki/Choose-your-integration-model.md) · [Runnable integration examples](docs/wiki/Examples.md#integrate-runtime-into-an-existing-program)
- [Authenticated local MCP](docs/wiki/Connect-a-local-MCP-client.md) · [ActionBaker](docs/action-baker.md)
- [Windows SDK](docs/wiki/Use-the-Windows-SDK.md) · [Vault backup and restore](docs/wiki/Vault-walkthrough.md)
- [Developer reference](docs/wiki/Developer-reference.md)

This source snapshot is an alpha candidate. [Change log](CHANGELOG.md) · [Source provenance](PROVENANCE.md) · [Contribution guide](CONTRIBUTING.md) · [Apache-2.0 license](LICENSE)
