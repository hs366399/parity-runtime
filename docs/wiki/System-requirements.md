# System requirements

The beginner walkthrough uses Windows x64, a Windows SDK, and the MSVC toolchain in Visual Studio 2026. Install the **Desktop development with C++** workload, which provides the compiler and standard library. CMake configures the project and generates Visual Studio build files. Git retrieves Runtime and the exact versions of its dependencies. Python runs the example launcher and verification tools.

| Tool | What to install |
| --- | --- |
| Visual Studio 2026 | Desktop development with C++ with x64 MSVC and a Windows SDK. [Visual Studio downloads](https://visualstudio.microsoft.com/downloads/) |
| CMake | 4.2 or later for `Visual Studio 18 2026`. The Runtime CMake project itself declares 3.25. [CMake downloads](https://cmake.org/download/) · [Generator documentation](https://cmake.org/cmake/help/latest/generator/Visual%20Studio%2018%202026.html) |
| Git | Git for Windows. [Git installation](https://git-scm.com/install/windows) |
| Python | 3.10 or later for the launcher or Python verification tools. [Python downloads](https://www.python.org/downloads/windows/) |

Open a new Command Prompt (`cmd.exe`) after installation so it sees the updated `PATH`. Check the tools from any directory.

```bat
git --version
cmake --version
python --version
cmake --help | findstr /C:"Visual Studio 18 2026"
```

The last command should print the name of the Visual Studio generator. If a command cannot be found, check the installation and `PATH` in the new shell. If the generator is listed and configuration still fails, check that the C++ workload and x64 tools are installed in Visual Studio Installer.

The first source example uses a Windows Debug build. The installed-SDK lesson uses Windows x64 MSVC static Release and its matching DLL C runtime. Keep the SDK and consuming project on the same compiler, architecture, build configuration, and C runtime. Clean-machine Windows SDK verification remains open for this candidate.

## Linux

Use Bash with Git, CMake 3.25 or later, Ninja, and a C++20 compiler. Python 3.10 or later runs the launcher and verification tools. Check that they are on `PATH` from any directory.

```bash
git --version
cmake --version
ninja --version
c++ --version
python3 --version
```

The source tree provides a portable headless Ninja preset. Independent native Linux verification remains open.

[Build from source](Build-from-source.md) · [Use the Windows SDK](Use-the-Windows-SDK.md) · [Home](Home.md)
