#include "EntryShutdown.h"

#include <Parity/Core/Log.h>

#include <atomic>
#include <cstdlib>
#include <thread>

#if defined(_WIN32)
#include <Windows.h>
#include <memory>
#elif defined(__unix__) || defined(__APPLE__)
#include <pthread.h>
#include <signal.h>
#endif

namespace Parity::Detail
{
#if defined(_WIN32)
    namespace
    {
        constexpr DWORD CloseWaitMilliseconds = 4000;
        SRWLOCK consoleLock = SRWLOCK_INIT;
        HANDLE requestEvent = nullptr;
        HANDLE cleanupEvent = nullptr;

        BOOL WINAPI ConsoleControl(DWORD code) noexcept
        {
            if (code != CTRL_C_EVENT && code != CTRL_BREAK_EVENT && code != CTRL_CLOSE_EVENT)
            {
                return FALSE;
            }

            AcquireSRWLockShared(&consoleLock);
            const BOOL handled = requestEvent && SetEvent(requestEvent);
            if (handled && code == CTRL_CLOSE_EVENT)
            {
                WaitForSingleObject(cleanupEvent, CloseWaitMilliseconds);
            }
            ReleaseSRWLockShared(&consoleLock);
            return handled;
        }

        class ConsoleEvents final
        {
        public:
            ConsoleEvents() = default;
            ConsoleEvents(const ConsoleEvents&) = delete;
            ConsoleEvents& operator=(const ConsoleEvents&) = delete;

            ~ConsoleEvents()
            {
                if (!registered_)
                {
                    return;
                }
                // Release a close handler waiting for the session and relay to finish.
                SetEvent(cleanup_.get());
                SetConsoleCtrlHandler(ConsoleControl, FALSE);
                AcquireSRWLockExclusive(&consoleLock);
                requestEvent = nullptr;
                cleanupEvent = nullptr;
                ReleaseSRWLockExclusive(&consoleLock);
            }

            bool Register() noexcept
            {
                if (!request_ || !cleanup_ || !cancel_)
                {
                    return false;
                }

                AcquireSRWLockExclusive(&consoleLock);
                requestEvent = request_.get();
                cleanupEvent = cleanup_.get();
                ReleaseSRWLockExclusive(&consoleLock);
                registered_ = SetConsoleCtrlHandler(ConsoleControl, TRUE) != FALSE;
                if (!registered_)
                {
                    AcquireSRWLockExclusive(&consoleLock);
                    requestEvent = nullptr;
                    cleanupEvent = nullptr;
                    ReleaseSRWLockExclusive(&consoleLock);
                    return false;
                }
                return SetConsoleCtrlHandler(nullptr, FALSE) != FALSE;
            }

            DWORD Wait(std::stop_token stop) const noexcept
            {
                const std::stop_callback cancelOnStop(stop,
                                                      [this]
                                                      {
                                                          SetEvent(cancel_.get());
                                                      });
                const HANDLE events[]{cancel_.get(), request_.get()};
                return WaitForMultipleObjects(2, events, FALSE, INFINITE);
            }

        private:
            using Event = std::unique_ptr<void, decltype(&CloseHandle)>;
            Event request_{CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle};
            Event cleanup_{CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle};
            Event cancel_{CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle};
            bool registered_ = false;
        };
    } // namespace

    int RunWithHeadlessSignals(const Delegate<int(std::stop_token)>& run, int failureStatus)
    {
        DWORD consoleProcess = 0;
        if (GetConsoleProcessList(&consoleProcess, 1) == 0)
        {
            // A process without a console can still run headless with no console signal source.
            return run({});
        }

        ConsoleEvents events;
        if (!events.Register())
        {
            PR_LOG_ERROR("Could not install headless console shutdown handler");
            return failureStatus;
        }

        std::stop_source shutdown;
        std::atomic_bool failed{false};
        int status = failureStatus;
        {
            std::jthread relay(
                [&](std::stop_token stop)
                {
                    const auto reason = events.Wait(stop);
                    if (reason != WAIT_OBJECT_0)
                    {
                        failed.store(reason != WAIT_OBJECT_0 + 1);
                        shutdown.request_stop();
                    }
                });
            status = run(shutdown.get_token());
        }
        if (failed.load())
        {
            PR_LOG_ERROR("Could not wait for headless console shutdown");
            return failureStatus;
        }
        return status;
    }
#elif defined(__unix__) || defined(__APPLE__)
    namespace
    {
        class SignalRelay final
        {
        public:
            explicit SignalRelay(const sigset_t& signals)
                : worker_(
                      [this, &signals](std::stop_token stop)
                      {
                          int signal = 0;
                          while (sigwait(&signals, &signal) == 0)
                          {
                              if (stop.stop_requested())
                              {
                                  return;
                              }
                              shutdown_.request_stop();
                          }
                          failed_.store(true);
                          shutdown_.request_stop();
                      })
            {
            }

            ~SignalRelay()
            {
                Join();
            }

            std::stop_token Token() const noexcept
            {
                return shutdown_.get_token();
            }

            void Join() noexcept
            {
                if (worker_.joinable())
                {
                    worker_.request_stop();
                    // The sleeping relay inherits the blocked set. Deliver only to that thread.
                    pthread_kill(worker_.native_handle(), SIGTERM);
                    worker_.join();
                }
            }

            bool Failed() const noexcept
            {
                return failed_.load();
            }

        private:
            std::stop_source shutdown_;
            std::atomic_bool failed_{false};
            std::jthread worker_;
        };
    } // namespace

    int RunWithHeadlessSignals(const Delegate<int(std::stop_token)>& run, int failureStatus)
    {
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGINT);
        sigaddset(&signals, SIGTERM);
        // This is the process entry point. Keep them blocked through process exit, including
        // repeated signals arriving during the last teardown steps.
        if (pthread_sigmask(SIG_BLOCK, &signals, nullptr) != 0)
        {
            PR_LOG_ERROR("Could not mask headless termination signals");
            return failureStatus;
        }

        SignalRelay relay(signals);
        const int status = run(relay.Token());
        relay.Join();
        if (relay.Failed())
        {
            PR_LOG_ERROR("Could not wait for headless termination signals");
            return failureStatus;
        }
        return status;
    }
#else
    int RunWithHeadlessSignals(const Delegate<int(std::stop_token)>& run, int)
    {
        return run({});
    }
#endif
} // namespace Parity::Detail
