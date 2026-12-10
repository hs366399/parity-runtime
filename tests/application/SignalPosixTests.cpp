#include "Test.h"
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
    using Parity::Testing::Require;

    class Child final
    {
    public:
        explicit Child(const char* path)
        {
            int output[2];
            Require(pipe(output) == 0, "Could not create an output pipe");
            pid_ = fork();
            if (pid_ == 0)
            {
                close(output[0]);
                if (dup2(output[1], STDOUT_FILENO) == STDOUT_FILENO)
                {
                    close(output[1]);
                    execl(path, path, "--headless", static_cast<char*>(nullptr));
                }
                _exit(127);
            }
            close(output[1]);
            if (pid_ < 0)
            {
                close(output[0]);
                Require(false, "Could not start the signal fixture");
            }
            output_ = output[0];
        }

        Child(const Child&) = delete;
        Child& operator=(const Child&) = delete;

        ~Child()
        {
            if (pid_ > 0)
            {
                kill(pid_, SIGKILL);
                int status = 0;
                while (waitpid(pid_, &status, 0) < 0 && errno == EINTR)
                {
                }
            }
            close(output_);
        }

        void Send(int signal) const
        {
            Require(kill(pid_, signal) == 0, "Could not signal the fixture process");
        }

        bool Read(std::string& text)
        {
            pollfd ready{output_, POLLIN, 0};
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            for (auto now = std::chrono::steady_clock::now(); now < deadline;
                 now = std::chrono::steady_clock::now())
            {
                const auto remaining =
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
                const auto result = poll(&ready, 1, static_cast<int>(remaining.count()) + 1);
                if (result < 0 && errno == EINTR)
                {
                    continue;
                }
                Require(result > 0, "Timed out reading fixture output");
                char buffer[128];
                const auto count = read(output_, buffer, sizeof buffer);
                if (count < 0 && errno == EINTR)
                {
                    continue;
                }
                Require(count >= 0, "Could not read fixture output");
                text.append(buffer, static_cast<std::size_t>(count));
                Require(text.size() <= 4096, "Unexpected repeated fixture output");
                return count != 0;
            }
            Require(false, "Timed out polling fixture output");
            return false;
        }

        void VerifyExit()
        {
            int status = 0;
            pid_t finished = -1;
            do
            {
                finished = waitpid(pid_, &status, 0);
            } while (finished < 0 && errno == EINTR);
            Require(finished == pid_, "Could not reap the fixture process");
            pid_ = -1;
            Require(WIFEXITED(status) && WEXITSTATUS(status) == 0,
                    "The fixture must exit normally with status zero");
        }

    private:
        pid_t pid_ = -1;
        int output_ = -1;
    };

    void VerifySignal(const char* fixture, int signal)
    {
        Child child(fixture);
        std::string text;
        while (text.find("Parity signal fixture idle\n") == std::string::npos)
        {
            Require(child.Read(text), "The fixture exited before reaching idle");
        }
        child.Send(signal);
        while (child.Read(text))
        {
        }
        child.VerifyExit();
        Require(text == "Parity signal fixture idle\nParity signal worker joined\n",
                "Expected owner-thread shutdown and a joined worker after the signal");
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        Require(argc == 3, "Expected fixture path and signal name");
        const std::string_view name = argv[2];
        Require(name == "SIGINT" || name == "SIGTERM", "Unexpected test signal");
        VerifySignal(argv[1], name == "SIGINT" ? SIGINT : SIGTERM);
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
