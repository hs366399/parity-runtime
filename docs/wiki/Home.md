# Welcome to Parity Runtime

**One core. Equal capabilities.**

We use software by clicking buttons, choosing menus, and typing commands. As AI agents become part of our workflows, what if applications welcomed both people and agents from the start?

That’s the idea behind Parity Runtime. It’s a general-purpose, open-source C++20 framework for building **human-and-agent-native applications**.

[What can you build?](#what-can-you-build-with-parity) · [Getting started](#getting-started) · [Integrate Parity](#already-have-an-application-integrate-parity) · [Explore examples](#explore-examples)

## What does human-and-agent-native mean?

Imagine a reporting tool. You generate a report from its usual interface, and an authorized agent checks whether it’s ready. The app decides which operations each caller can perform. People can use it directly with or without an agent connection.

```mermaid
flowchart LR
    H["Person"] -->|Generates a report| P["Reporting tool"]
    A["Authorized AI agent"] -->|Checks the report status| P
```

An **AI-powered** app uses AI as part of its own work, for example to classify images. An **agent-native** app gives an agent a way to use its capabilities. An app can be both.

## Why Parity exists

As AI agents become more capable, the way we interact with software is beginning to change. Applications are no longer used exclusively by humans.

However, making an existing application accessible to AI agents often means building additional infrastructure: MCP servers, tool definitions, discovery mechanisms, argument validation, request handling and authorization.

Why should every application developer have to implement this infrastructure independently?

Parity exists to make human-and-agent-native application development a first-class concept, rather than an integration added afterwards.

It provides a common foundation where developers define their application's capabilities once, and Parity handles much of the complexity of making those capabilities accessible to humans and authorized AI agents.

The goal is to let developers focus on **what their application does, rather than how humans and agents communicate with it.**

## What can you build with Parity?

- **Command-line utilities** for jobs such as organizing files or processing data.
- **Developer tools** that people and agents can query during their work.
- **Background services** that run jobs and report progress.
- **Desktop applications** with their own interface and optional agent access.

## Getting started

1. [Check your tools](System-requirements.md) and [run Hello World](Build-from-source.md).
2. [Install the Windows SDK](Use-the-Windows-SDK.md) and [build your first app](First-managed-application.md).
3. [Try Counter from a terminal](Counter-CLI.md). To try agent access, [connect a local MCP client](Connect-a-local-MCP-client.md).

## Already have an application? Integrate Parity

Adopt Parity one operation at a time while keeping your existing `main()`, event loop, services, and user interface. [Choose an integration model](Choose-your-integration-model.md) or [start with one operation your app already provides](Integrate-into-an-existing-application.md).

Follow the tutorials to [use your own `main()`](Use-your-own-main.md) or [run Runtime alongside your event loop](Host-owned-event-loop.md).

## Explore examples

- [Counter](Counter-CLI.md) is a small example you can try in a terminal.
- [Parity Vault](Vault-walkthrough.md) walks through a complete backup and restore with disposable files.
- [Examples index](Examples.md) lists the runnable programs and what each demonstrates.

## Documentation and developer resources

- [Architecture and scope](Architecture-and-scope.md) · [Application lifecycle](Application-lifecycle.md) · [Developer reference](Developer-reference.md)
- [Troubleshooting](Troubleshooting.md) · [Contributing](../../CONTRIBUTING.md) · [Change log](../../CHANGELOG.md)

These pages describe the private `0.1.0-alpha` candidate. [Toolchain and verification notes](System-requirements.md)
