# Third-party dependencies

| Dependency | Pin | License | Use |
| --- | --- | --- | --- |
| spdlog | v1.17.0 · `79524ddd08a4ec981b7fea76afd08ee05f83755d` | MIT | Console logging, built as a private static dependency of Core from the `third_party/spdlog` Git submodule. |
| {fmt} | 12.1.0, bundled by the pinned spdlog revision | MIT with an optional exception for embedded portions in object form | spdlog's formatter. Its revision follows the spdlog submodule pin. |
| cpp-httplib | v0.69.0 · `22a57ffeba9f319d529ae8a1380773eaee591678` | MIT | Private header-only transport for the opt-in IPv4 loopback MCP target. TLS, compression and optional resolver features are disabled. [Release](https://github.com/yhirose/cpp-httplib/releases/tag/v0.69.0) · [License at the pin](https://github.com/yhirose/cpp-httplib/blob/22a57ffeba9f319d529ae8a1380773eaee591678/LICENSE) |
| nlohmann/json | v3.12.0 · `55f93686c01528224f448c19128836e7df245f72` | MIT | Private JSON dependency for the opt-in MCP target and bounded structured CLI input. [Release](https://github.com/nlohmann/json/releases/tag/v3.12.0) · [License at the pin](https://github.com/nlohmann/json/blob/55f93686c01528224f448c19128836e7df245f72/LICENSE.MIT) |

Initialize the submodule with `git submodule update --init --recursive`. CMake builds from the initialized checkout without downloading dependencies. Keep the upstream copyright and license notices with source distributions. [spdlog release](https://github.com/gabime/spdlog/releases/tag/v1.17.0) · [spdlog license at the pin](https://github.com/gabime/spdlog/blob/79524ddd08a4ec981b7fea76afd08ee05f83755d/LICENSE) · [{fmt} license](https://github.com/fmtlib/fmt/blob/12.1.0/LICENSE)

The `third_party/spdlog` gitlink is the dependency lock for spdlog and its bundled {fmt}. CI verifies the checkout against that gitlink. Parity's approved project license is Apache-2.0. [Redistribution notices](NOTICE.md) · [Parity license](../LICENSE)

The `third_party/cpp-httplib` and `third_party/nlohmann-json` gitlinks lock the MCP dependencies. Initialize both for `PARITY_ENABLE_MCP=ON`. Initialize nlohmann/json for `PARITY_ENABLE_CLI=ON` or `PARITY_BUILD_VAULT=ON`. Vault uses the existing pin privately for bounded metadata records and links the Windows system CNG provider for SHA-256 and random IDs. The optional Windows `VaultExample` SDK component copies the pinned single header and its MIT license for the independent sample build. The sample gives the header a private build target. [Redistribution notices](NOTICE.md) · [Vault contract](../docs/architecture/vault-format-1.md)

CI pins its checkout action to the v7.0.1 commit and its clang-format 22.1.3 wheel to a SHA-256 digest. The formatter is a build-time check on the hosted runner. [Core CI workflow](../.github/workflows/core-ci.yml) · [Formatter requirements](../.github/format-requirements.txt)
