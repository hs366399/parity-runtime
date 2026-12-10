# Architecture and scope

Runtime gives a native application a lifecycle, an owner thread and a way to describe business operations. Managed Entry starts and stops the application. A managed module composes its services and may register actions and authoritative State. A host can own the process entry and lifecycle where embedding requires it.

An action declaration defines typed arguments, results and constraints. CLI and MCP project that declaration and invoke the same governed action. The application supplies handlers, registers them explicitly, and chooses approved principals and policies. Counter lets a human change the shared value in the CLI and gives the local agent a grant to read that value.

```mermaid
flowchart LR
    Native[Native caller] --> Actions[Typed actions and authorization]
    CLI[Optional CLI] --> Actions
    MCP[Optional local MCP] --> Actions
    Actions --> Domain[Application services and authoritative State]
    Entry[Managed Entry or host-owned lifecycle] --> Domain
```

Runtime is a headless library. A host can use its own presentation and event loop. This onboarding covers the Windows x64 source and SDK profiles and the authenticated local HTTP tools verified in the candidate. Source configuration also provides a portable headless preset. Independent Linux verification is open for this candidate.

[Build from source](Build-from-source.md) · [Home](Home.md)
