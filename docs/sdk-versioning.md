# SDK versioning and compatibility

Parity uses a semantic SDK version with a distinct prerelease label. The installed package currently resolves an exact requested CMake version. The Windows native SDK uses a matching MSVC compiler, configuration, architecture and DLL CRT. Rebuild the application and Parity-dependent DLLs whenever the installed SDK changes. [Installed package checks](windows-sdk.md#package-compatibility-and-uninstall)

## Version changes

- Use a patch increment for compatible fixes. Use a minor increment for additive public capabilities. During pre-1.0 development, use a new minor version and release notes for incompatible changes. After 1.0, incompatible changes require a major version increment.
- Treat removal or incompatible changes to public C++ types, signatures, ownership rules, object layout, or exported symbols as breaking changes. Treat removal or incompatible changes to installed target names, component semantics and documented CMake helper contracts the same way.
- Preserve the meaning and accepted inputs of public ActionIDs. Publish an action schema revision for incompatible schema changes and document migration for existing applications and clients. The action manifest schema has independent versioning.

Release notes describe the affected interface and migration steps. Use independent install prefixes to test an upgrade. Once two tagged builds exist, reproduce matched-toolchain builds from both tags, reconfigure and rebuild the same consumer against the newer prefix, run its smoke tests and record any required source migration. The first clean-Windows SDK verification is still tracked at M17.08.
