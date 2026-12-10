#include <Parity/Mcp/Server.h>

#include "Counter.h"
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace
{
    using namespace Parity;

    template <typename T> T Take(Result<T> result)
    {
        if (!result)
        {
            throw std::runtime_error("Counter host operation failed");
        }
        return std::move(result).TakeValue();
    }

    std::string Bearer()
    {
        constexpr auto variable = "PARITY_MCP_COUNTER_BEARER";
#ifdef _WIN32
        char* buffer = nullptr;
        std::size_t size = 0;
        if (_dupenv_s(&buffer, &size, variable) != 0)
        {
            return {};
        }
        const std::unique_ptr<char, decltype(&std::free)> token(buffer, &std::free);
        return token ? std::string(token.get()) : std::string{};
#else
        const char* token = std::getenv(variable);
        return token ? std::string(token) : std::string{};
#endif
    }

    constexpr std::string_view Principal = "counter.fixture";

    void Run(bool mutableCounter)
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool work = false;
        bool stopping = false;
        const auto dispatcher = Take(CommandDispatcher::Create(
            [&]
            {
                std::lock_guard lock(mutex);
                work = true;
                changed.notify_one();
                return Result<void>::Success();
            }));
        ActionRuntime runtime(*dispatcher,
                              {[mutableCounter](std::string_view principal, const ActionId& action,
                                                const InvocationContext& context)
                               {
                                   if (mutableCounter && principal == Principal &&
                                       action.Text() == Examples::CounterReset &&
                                       context.origin == InvocationOrigin::Agent)
                                   {
                                       return Result<void>::Success();
                                   }
                                   return Result<void>::Failure(
                                       Error::Builtin(ErrorCode::PermissionDenied));
                               }});
        Examples::CounterService counter;
        const auto bound = Take(Examples::BindCounter(runtime.Registry(), counter));
        const auto principal = Take(runtime.Registry().Authority()->Issue(
            Principal, {true, mutableCounter, mutableCounter, false}));
        auto listener = Take(Mcp::Server::Start(0, Bearer(), *dispatcher, runtime, principal));

        std::cout << "READY " << listener->Port() << std::endl;
        const std::jthread control(
            [&]
            {
                std::string request;
                (void)std::getline(std::cin, request);
                std::lock_guard lock(mutex);
                stopping = true;
                changed.notify_one();
            });
        for (;;)
        {
            std::unique_lock lock(mutex);
            changed.wait(lock,
                         [&]
                         {
                             return work || stopping;
                         });
            if (stopping)
            {
                break;
            }
            work = false;
            lock.unlock();
            if (Take(dispatcher->Drain()).workRemaining)
            {
                lock.lock();
                work = true;
            }
        }
        listener->Stop();
        const auto shutdown = dispatcher->Shutdown();
        if (!shutdown)
        {
            throw std::runtime_error("Counter dispatcher did not shut down");
        }
        std::cout << "FINAL " << counter.Value() << ' ' << counter.Revision() << '\n';
        const auto audit = Take(runtime.Registry().Audit()->Read());
        std::cout << "AUDIT_OVERWRITTEN " << audit.overwritten << '\n';
        for (const auto& record : audit.records)
        {
            if (record.origin == InvocationOrigin::Agent && record.principalId.data() == Principal)
            {
                std::cout << "AUDIT " << record.actionId.data() << ' '
                          << (record.error ? static_cast<int>(*record.error) : 0) << '\n';
            }
        }
    }
} // namespace

int main(int argc, char** argv)
{
    try
    {
        const std::string_view profile = argc == 2 ? argv[1] : "";
        if (profile != "read-only" && profile != "counter")
        {
            throw std::runtime_error("Expected a Counter fixture profile");
        }
        Run(profile == "counter");
        return EXIT_SUCCESS;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
