#include "Test.h"
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using Parity::Testing::Require;
    using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

    struct Pipe
    {
        explicit Pipe(SECURITY_ATTRIBUTES* attributes = nullptr)
        {
            HANDLE input = nullptr;
            HANDLE output = nullptr;
            Require(CreatePipe(&input, &output, attributes, 0), "Could not create a fixture pipe");
            read.reset(input);
            write.reset(output);
        }

        Handle read{nullptr, CloseHandle};
        Handle write{nullptr, CloseHandle};
    };

    class Attributes final
    {
    public:
        Attributes(HPCON console, std::span<HANDLE> inherited)
        {
            SIZE_T size = 0;
            const DWORD count = inherited.empty() ? 1 : 2;
            InitializeProcThreadAttributeList(nullptr, count, 0, &size);
            Require(size > 0, "Could not size child process attributes");
            storage_.resize(size);
            auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
            Require(InitializeProcThreadAttributeList(list, count, 0, &size),
                    "Could not allocate child process attributes");
            list_.reset(list);
            Require(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console,
                                              sizeof console, nullptr, nullptr),
                    "Could not attach the fixture to the isolated pseudoconsole");
            if (!inherited.empty())
            {
                Require(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                  inherited.data(), inherited.size_bytes(), nullptr,
                                                  nullptr),
                        "Could not configure the fixture's redirected streams");
            }
        }

        LPPROC_THREAD_ATTRIBUTE_LIST Get() const noexcept
        {
            return list_.get();
        }

    private:
        std::vector<std::byte> storage_;
        std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)>
            list_{nullptr, DeleteProcThreadAttributeList};
    };

    void ReadUntil(HANDLE diagnostic, HANDLE process, std::string& text, std::string_view marker)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(7);
        while (std::chrono::steady_clock::now() < deadline)
        {
            DWORD available = 0;
            Require(PeekNamedPipe(diagnostic, nullptr, 0, nullptr, &available, nullptr),
                    "Fixture output closed before the expected marker");
            if (!available)
            {
                WaitForSingleObject(process, 20);
                continue;
            }
            char buffer[128];
            DWORD count = 0;
            Require(ReadFile(diagnostic, buffer, std::min<DWORD>(available, sizeof buffer), &count,
                             nullptr),
                    "Could not read the fixture output");
            text.append(buffer, count);
            Require(text.size() <= 4096, "Unexpected repeated fixture output");
            if (text.find(marker) != std::string::npos)
            {
                return;
            }
        }
        std::string bytes;
        constexpr std::string_view hex = "0123456789abcdef";
        for (const char raw : text)
        {
            const auto byte = static_cast<unsigned char>(raw);
            bytes += hex[byte >> 4];
            bytes += hex[byte & 0xf];
        }
        Require(false, "Timed out waiting for the fixture marker " + std::string(marker) +
                           ". Captured bytes in hex " + bytes);
    }

    void VerifyClose(const wchar_t* executable)
    {
        Pipe consoleIn;
        Pipe consoleOut;
        HPCON rawConsole = nullptr;
        Require(SUCCEEDED(CreatePseudoConsole({80, 25}, consoleIn.read.get(),
                                              consoleOut.write.get(), 0, &rawConsole)),
                "Could not create a pseudoconsole");
        const auto closeConsole = [&consoleOut](HPCON handle)
        {
            consoleOut.read.reset();
            ClosePseudoConsole(handle);
        };
        std::unique_ptr<void, decltype(closeConsole)> console(rawConsole, closeConsole);
        consoleIn.read.reset();
        consoleOut.write.reset();

        SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        Pipe diagnostic(&inheritable);
        Require(SetHandleInformation(diagnostic.read.get(), HANDLE_FLAG_INHERIT, 0),
                "Could not isolate the fixture diagnostic reader");
        const auto nullHandle =
            CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Require(nullHandle != INVALID_HANDLE_VALUE, "Could not open the fixture stdin");
        Handle nullInput(nullHandle, CloseHandle);
        HANDLE inherited[]{nullInput.get(), diagnostic.write.get()};
        Attributes attributes(console.get(), inherited);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = inherited[0];
        startup.StartupInfo.hStdOutput = inherited[1];
        startup.StartupInfo.hStdError = inherited[1];
        startup.lpAttributeList = attributes.Get();
        std::wstring command = L"\"";
        command += executable;
        command += L"\" --headless";
        PROCESS_INFORMATION started{};
        Require(CreateProcessW(executable, command.data(), nullptr, nullptr, TRUE,
                               EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo,
                               &started),
                "Could not start the fixture");
        const auto closeProcess = [](HANDLE handle)
        {
            if (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT)
            {
                TerminateProcess(handle, EXIT_FAILURE);
            }
            CloseHandle(handle);
        };
        const std::unique_ptr<void, decltype(closeProcess)> process(started.hProcess, closeProcess);
        CloseHandle(started.hThread);
        diagnostic.write.reset();

        std::string text;
        ReadUntil(diagnostic.read.get(), process.get(), text, "Parity signal fixture idle");
        // ClosePseudoConsole delivers CTRL_CLOSE_EVENT. Keep the independent diagnostic pipe open.
        console.reset();
        ReadUntil(diagnostic.read.get(), process.get(), text, "Parity signal worker joined");
        Require(WaitForSingleObject(process.get(), 7000) == WAIT_OBJECT_0,
                "The fixture survived console shutdown");
        DWORD exitCode = 0;
        Require(GetExitCodeProcess(process.get(), &exitCode), "Could not read fixture exit status");
        std::cout << "CTRL_CLOSE_EVENT: idle observed, worker joined, process exit " << exitCode
                  << '\n';
    }

    void VerifyInteractive(const wchar_t* executable, bool pressure)
    {
        Pipe consoleIn;
        Pipe consoleOut;
        HPCON rawConsole = nullptr;
        Require(SUCCEEDED(CreatePseudoConsole({80, 25}, consoleIn.read.get(),
                                              consoleOut.write.get(), 0, &rawConsole)),
                "Could not create a pseudoconsole");
        const auto closeConsole = [&consoleOut](HPCON handle)
        {
            consoleOut.read.reset();
            ClosePseudoConsole(handle);
        };
        std::unique_ptr<void, decltype(closeConsole)> console(rawConsole, closeConsole);
        consoleIn.read.reset();
        consoleOut.write.reset();
        Attributes attributes(console.get(), {});
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.lpAttributeList = attributes.Get();
        std::wstring command = L"\"";
        command += executable;
        command += L"\" --interactive -- interactive-fixture native-console-fixture";
        PROCESS_INFORMATION started{};
        Require(CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE,
                               EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &startup.StartupInfo,
                               &started),
                "Could not attach interactive fixture");
        const auto closeProcess = [](HANDLE handle)
        {
            if (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT)
            {
                TerminateProcess(handle, EXIT_FAILURE);
            }
            CloseHandle(handle);
        };
        const std::unique_ptr<void, decltype(closeProcess)> process(started.hProcess, closeProcess);
        CloseHandle(started.hThread);

        std::string output;
        ReadUntil(consoleOut.read.get(), process.get(), output, "fixture service started");
        Require(output.find('>') != std::string::npos,
                "Interactive console did not present a prompt");
        std::string input = "fixture echo -- caf\xc3\xa9\r";
        if (pressure)
        {
            input.clear();
            for (int i = 0; i < 16; ++i)
            {
                input.append("fixture spill\r");
            }
            input.append(":quit\r");
        }
        DWORD written = 0;
        Require(WriteFile(consoleIn.write.get(), input.data(), static_cast<DWORD>(input.size()),
                          &written, nullptr) &&
                    written == input.size(),
                "Could not type an interactive line");
        if (!pressure)
        {
            output.clear();
            ReadUntil(consoleOut.read.get(), process.get(), output, "\"caf\xc3\xa9\"");
            // An input ETX generates Ctrl+C while the console handle is still open. Closing
            // the PTY can deliver ordinary EOF to its client before the control event arrives.
            Require(WriteFile(consoleIn.write.get(), "\x03", 1, &written, nullptr) && written == 1,
                    "Could not interrupt the attached console");
        }
        Require(WaitForSingleObject(process.get(), 8500) == WAIT_OBJECT_0,
                "Interactive fixture survived console shutdown");
        DWORD exitCode = 0;
        Require(GetExitCodeProcess(process.get(), &exitCode) && exitCode == (pressure ? 5U : 130U),
                "Native console cancellation returned " + std::to_string(exitCode));
        console.reset();
    }
} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Require(argc == 2 || argc == 3, "Expected the fixture executable path");
        if (argc == 3)
        {
            VerifyInteractive(argv[1], std::wstring_view(argv[2]) == L"interactive_pressure");
        }
        else
        {
            VerifyClose(argv[1]);
        }
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
