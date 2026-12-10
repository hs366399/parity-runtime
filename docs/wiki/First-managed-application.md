# First managed application

Build a console program that prints `Hello, Parity!` and exits. This lesson uses Runtime's optional entry point. If you already have a `main()` or an event loop, start with [Choose your integration model](Choose-your-integration-model.md).

## Create the project

[Install the static Release SDK](Use-the-Windows-SDK.md#install-the-sdk-for-hello-world) first. In Command Prompt, set `%RuntimeSdk%` to the absolute installation directory as shown in the SDK guide. Set it again if you opened a new prompt. Move to a parent folder outside the Runtime checkout and create an empty project directory.

```bat
mkdir MyFirstParityApp
cd MyFirstParityApp
```

Save the following as `CMakeLists.txt`. A CMake target represents something you build or link. Here `find_package` loads the installed Runtime targets and `add_executable` defines your program. Linking `Parity::ManagedApp` gives you the managed application lifecycle. Linking `Parity::Entry` supplies the process entry point.

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyFirstParityApp LANGUAGES CXX)

find_package(ParityRuntime CONFIG REQUIRED COMPONENTS ManagedApp Entry)

add_executable(MyFirstParityApp Main.cpp)
target_link_libraries(MyFirstParityApp PRIVATE Parity::ManagedApp Parity::Entry)
```

Save the following alongside it as `Main.cpp`.

```cpp
#include <Parity/Application/EntryPoint.h>
#include <Parity/Application/ManagedApplication.h>

#include <iostream>
#include <memory>

namespace Parity
{
    class MyApplication final : public ManagedApplicationModule
    {
    public:
        Result<void> ComposeManaged(ManagedAppContext&) override
        {
            return Result<void>::Success();
        }

        Result<ApplicationWork> TickManaged(ManagedAppContext&) override
        {
            std::cout << "Hello, Parity!\n";
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }
    };

    Result<ApplicationDefinition> CreateApplication()
    {
        return Result<ApplicationDefinition>::Success(ApplicationDefinition{
            {"My First Parity Application"}, std::make_unique<MyApplication>()});
    }
} // namespace Parity
```

## Where is main()?

The `main()` supplied by `Parity::Entry` handles the entry options and calls Runtime's session runner with `Parity::CreateApplication`. Your factory constructs the application module. `std::make_unique` creates an object with one owner, and returning it in the definition transfers ownership to Runtime.

Run the executable with `--help` by itself to see the entry options. `--headless` selects headless startup. Words after `--` are application arguments, which a module can read through `AppContext::GetArguments()`. The greeting app ignores them. Generated commands such as `counter increment` come from the optional CLI layer.

Runtime calls `ComposeManaged` during startup. Your app returns `Result<void>::Success()` because it has finished composing and needs no services. The C++ `override` keyword asks the compiler to check that your hook matches the base class signature.

Runtime calls `TickManaged` on the controlling thread, called the *owner thread*. One call prints the greeting and returns `ApplicationWork::Stop` so the session shuts down. A `Result<T>` reports success with a value of type `T` or a failure. In this example its successful value tells Runtime what to do next.

When your application supplies its own `main()`, link the libraries you need and omit `Parity::Entry`. Your startup code can [call `RunApplication()` for a blocking session](Use-your-own-main.md), or [schedule Runtime turns from your own loop](Host-owned-event-loop.md).

## Build and run

From the folder containing your two files, configure CMake using the absolute SDK path. Use Release to match the installed libraries.

```bat
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 "-DParityRuntime_DIR=%RuntimeSdk%/lib/cmake/ParityRuntime" -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build --config Release
build\Release\MyFirstParityApp.exe --headless
```

```text
Hello, Parity!
```

Try editing the greeting, rebuilding, and running again. The output changes with your application code. If CMake cannot find `ParityRuntime`, recheck `%RuntimeSdk%`. If you see a compiler, configuration, or linkage mismatch, return to the [SDK setup](Use-the-Windows-SDK.md) and use a fresh build directory with a matching SDK.

For a complete template that also stages DLLs when using a shared SDK, see the [installed Entry example](../../examples/installed_sdk/entry/).

[Run the included Hello World](Build-from-source.md) · [Try Counter CLI](Counter-CLI.md) · [Home](Home.md)
