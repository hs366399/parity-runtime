# Contributing to Parity Runtime

Keep contributions focused on one independently reviewable change. Discuss changes to public APIs, dependency pins or supported platforms before implementation. Follow the C++20 conventions and preserve ownership and lifetime guarantees. [Coding standards](docs/coding-standards.md)

Run the build, tests and formatting check for the affected configuration. Include actual commands and results in the pull request, along with any checks that need another environment. When a native test is added, keep it in the target’s CMake source list. Changes to a runnable example should update its documentation and the example registry. [Pull request template](.github/pull_request_template.md) · [Example registry](tools/examples/registry.json)

For terminal commands in developer docs, use `bat` blocks for Windows Command Prompt and `bash` blocks for Linux Bash. Say where to run commands, quote paths that may contain spaces, and show expected results. Identify advanced verification tools that require a different shell.

Use the reporting guidance for a possible security vulnerability. [Security policy](SECURITY.md)
