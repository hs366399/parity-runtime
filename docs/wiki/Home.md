# Welcome to Parity Runtime

**One core. Equal capabilities.**

We use software by clicking buttons, choosing menus, and typing commands. As AI agents become part of our workflows, what if applications welcomed both people and agents from the start?

That’s the idea behind Parity Runtime. It’s an open-source C++20 framework for building **human-and-agent-native applications**. People can use the app directly, and authorized AI agents can work with the same features and data.

[What can you build?](#what-can-you-build-with-parity) · [Getting started](#getting-started) · [Integrate Parity](#already-have-an-application-integrate-parity) · [Explore examples](#explore-examples)

## What does human-and-agent-native mean?

Imagine a backup app. You start a backup, then ask an AI agent to find the previous one and verify its contents. You and the agent use the same app and backup data. The app decides which operations each of you can perform.

```mermaid
flowchart LR
    H["Person"] -->|Starts a backup| P["Your backup app, built with Parity Runtime"]
    A["AI agent"] -->|Requests an allowed check| P
    P --> D["Shared backup capabilities and data"]
```

An **AI-powered** app uses AI as part of its own work, for example to classify images. An **agent-native** app gives an agent a way to use its capabilities. An app can be both.

## Why Parity exists

When you improve how an app verifies a backup, you want everyone who uses that feature to benefit. Parity lets you build the functionality once and share it across interfaces. You get one place to fix a bug or update a rule, and you decide who can use each capability.

## What can you build with Parity?

- **Command-line utilities** for jobs such as organizing files or processing data.
- **Developer tools** that people and agents can query during their work.
- **Background services** that run jobs and report progress.
- **Desktop applications** that share features across their own interface and an agent connection.

## Getting started

1. [Check your tools](System-requirements.md) and [run Hello World](Build-from-source.md).
2. [Install the Windows SDK](Use-the-Windows-SDK.md) and [build your first app](First-managed-application.md).
3. [Try Counter from a terminal](Counter-CLI.md), then [connect a local agent client](Connect-a-local-MCP-client.md) to see both callers use the same app.

## Already have an application? Integrate Parity

You can keep your existing `main()`, event loop, services, and user interface. [Choose an integration model](Choose-your-integration-model.md) or [start with one operation your app already provides](Integrate-into-an-existing-application.md).

Follow the tutorials to [use your own `main()`](Use-your-own-main.md) or [run Runtime alongside your event loop](Host-owned-event-loop.md).

## Explore examples

- [Counter](Counter-CLI.md) is a small example you can try in a terminal.
- [Parity Vault](Vault-walkthrough.md) walks through a complete backup and restore with disposable files.
- [Examples index](Examples.md) lists the runnable programs and what each demonstrates.

## Documentation and developer resources

- [Architecture and scope](Architecture-and-scope.md) · [Application lifecycle](Application-lifecycle.md) · [Developer reference](Developer-reference.md)
- [Troubleshooting](Troubleshooting.md) · [Contributing](../../CONTRIBUTING.md) · [Change log](../../CHANGELOG.md)

These pages describe the private `0.1.0-alpha` candidate. [Toolchain and verification notes](System-requirements.md)
