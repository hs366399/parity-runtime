#ifndef PARITY_APPLICATION_APPLICATION_H
#define PARITY_APPLICATION_APPLICATION_H

#include <Parity/Application/Export.h>
#include <Parity/Core/Delegate.h>
#include <Parity/Core/Result.h>
#include <Parity/Core/SchedulingClock.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace Parity
{
    namespace Detail
    {
        struct ApplicationSetup;
    }
    struct ApplicationConfig
    {
        std::string name;
    };

    enum class ApplicationLaunchMode
    {
        Default,
        Headless,
    };

    enum class ApplicationState
    {
        Ready,
        Starting,
        Running,
        Stopping,
        Stopped,
        Failed,
    };

    enum class ApplicationWork
    {
        Idle,
        WorkRemaining,
        Stop,
    };

    class AppContext;

    using ApplicationArgs = std::vector<std::string>;
    using SchedulingClockSource = SchedulingTime (*)() noexcept;

    // Optional session-owned integration. Calls use the owner thread except Wake().
    class ApplicationLoop
    {
    public:
        virtual ~ApplicationLoop() = default;

        // Only the framework-driven Run calls Pump and Wait.
        [[nodiscard]] virtual Result<void> Pump() = 0;
        [[nodiscard]] virtual Result<void> Wait(std::optional<SchedulingTime> deadline) = 0;

        // Process bounded ready work without pumping or waiting. Stop delivery if stopRequested
        // becomes true during a callback. Do not retain the reference beyond this call.
        [[nodiscard]] virtual Result<ApplicationWork> DispatchReady(const bool& stopRequested) = 0;

        // Notify the wait after publishing work. An early wake must remain observable by Wait.
        [[nodiscard]] virtual Result<void> Wake() = 0;
    };

    struct ApplicationArgumentLimits
    {
        static constexpr std::size_t Count = 64;
        static constexpr std::size_t BytesPerArgument = 4096;
        static constexpr std::size_t TotalBytes = 32 * 1024;
    };

    struct ApplicationTimerId
    {
        std::uint64_t value = 0;
        [[nodiscard]] bool operator==(const ApplicationTimerId&) const = default;
    };

    class AppService
    {
    public:
        virtual ~AppService() = default;

        // A failed start must leave its partial resources safe to release without Stop().
        [[nodiscard]] virtual Result<void> Start(AppContext& context) = 0;
        virtual void Stop() noexcept = 0;
    };

    class AppContext
    {
    public:
        AppContext(const AppContext&) = delete;
        AppContext& operator=(const AppContext&) = delete;

        [[nodiscard]] const ApplicationConfig& GetConfig() const noexcept
        {
            return config_;
        }

        [[nodiscard]] std::span<const std::string> GetArguments() const noexcept
        {
            return arguments_;
        }

        [[nodiscard]] SchedulingTime Now() const noexcept
        {
            return clock_();
        }

        // One-shot timers are owned by the session. The owner may cancel pending timers or
        // register a new timer from a running callback. Equal deadlines follow registration order.
        using TimerCallback = Delegate<Result<void>()>;
        [[nodiscard]] PARITY_APP_API Result<ApplicationTimerId> ScheduleAt(SchedulingTime deadline,
                                                                           TimerCallback callback);
        [[nodiscard]] PARITY_APP_API Result<bool> CancelTimer(ApplicationTimerId timer);

        // Register services during application composition, with dependencies first.
        [[nodiscard]] PARITY_APP_API Result<void> AddService(std::unique_ptr<AppService> service);

        // Borrow the optional loop on the session thread. It outlives services and the module.
        [[nodiscard]] ApplicationLoop* GetLoop() noexcept
        {
            return loop_.get();
        }

        // Workers may wake the session after publishing work. Quiesce them before context teardown,
        // including in failed service startup. Headless wakes coalesce until the loop waits.
        // Hosts driving their own headless ticks schedule those ticks independently.
        [[nodiscard]] PARITY_APP_API Result<void> Wake();

    private:
        friend class Application;
        friend class ManagedApplicationModule;

        AppContext() = default;
        ~AppContext() = default;
        void WaitForWake(std::stop_token stop, std::optional<SchedulingTime> deadline);

        struct Timer
        {
            SchedulingTime deadline;
            ApplicationTimerId id;
            TimerCallback callback;
        };

        [[nodiscard]] static bool LaterTimer(const Timer& left, const Timer& right) noexcept;

        struct TickStop
        {
            const bool& requested;
            const std::stop_token& token;
        };

        [[nodiscard]] bool TickStopRequested() const noexcept
        {
            return tickStop_ && (tickStop_->requested || tickStop_->token.stop_requested());
        }

        const TickStop* tickStop_ = nullptr;
        std::vector<Timer> timers_;
        SchedulingClockSource clock_ = &SchedulingClock::now;
        std::thread::id owner_{};
        std::uint64_t nextTimer_ = 1;
        bool acceptingTimers_ = false;

        ApplicationConfig config_;
        ApplicationArgs arguments_;
        std::unique_ptr<ApplicationLoop> loop_;
        std::vector<std::unique_ptr<AppService>> services_;
        std::mutex wakeMutex_;
        std::condition_variable wakeCondition_;
        bool wakePending_ = false;
        bool composing_ = false;
    };

    // Consumer-defined composition object for one session. Its use requires no plugin loading.
    class ApplicationModule
    {
    public:
        virtual ~ApplicationModule() = default;

        [[nodiscard]] virtual Result<void> Compose(AppContext& context) = 0;

        // Report Idle only when another tick can wait for activity or a wake.
        [[nodiscard]] virtual Result<ApplicationWork> OnTick(AppContext&)
        {
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }
    };

    using ApplicationLoopFactory = Result<std::unique_ptr<ApplicationLoop>> (*)(ApplicationModule&);

    struct ApplicationDefinition
    {
        ApplicationConfig config;
        std::unique_ptr<ApplicationModule> module;
        // A preconstructed adapter is for default launches.
        std::unique_ptr<ApplicationLoop> loop{};
        // Use deferred creation for a consumer that supports both default and headless launch.
        // Supply at most one loop source.
        ApplicationLoopFactory createLoop = nullptr;
    };

    using ApplicationFactory = Result<ApplicationDefinition> (*)();
    using ApplicationOnce = Delegate<Result<void>(ApplicationModule&, std::stop_token)>;

    // A single session. Callbacks run synchronously on the thread controlling the session.
    // Keep the application alive until all callbacks return.
    class Application final
    {
    public:
        Application() = default;
        // An injected clock uses the steady-clock epoch. Fake clocks primarily drive Tick().
        explicit Application(SchedulingClockSource clock) noexcept
        {
            if (clock)
            {
                context_.clock_ = clock;
            }
        }
        PARITY_APP_API ~Application() noexcept;
        Application(const Application&) = delete;
        Application& operator=(const Application&) = delete;

        [[nodiscard]] ApplicationState GetState() const noexcept
        {
            return state_;
        }

        // The first attempt consumes the session, including a failed startup.
        [[nodiscard]] PARITY_APP_API Result<void> Start(ApplicationFactory factory);
        [[nodiscard]] PARITY_APP_API Result<void> Start(ApplicationFactory factory,
                                                        ApplicationLaunchMode mode);
        [[nodiscard]] PARITY_APP_API Result<void>
        Start(ApplicationFactory factory, ApplicationLaunchMode mode, ApplicationArgs arguments);

        // Pump and tick until stop or failure, blocking on idle. Requires a running session.
        [[nodiscard]] PARITY_APP_API Result<void> Run();

        // A stop-possible token requires a headless session. A request wakes its idle wait.
        [[nodiscard]] PARITY_APP_API Result<void> Run(std::stop_token stop);

        // Run one owner callback after startup without a loop adapter and close the session.
        // A stop requested in the callback is deferred until its result has been captured.
        [[nodiscard]] PARITY_APP_API Result<void> RunOnce(const ApplicationOnce& run,
                                                          std::stop_token stop = {});

        // Dispatch bounded ready work, run due timers and call the module once unless stopped
        // or failed first. Never pump or wait.
        [[nodiscard]] PARITY_APP_API Result<ApplicationWork> Tick();

        // Read on the session thread. A host may use this to schedule another nonblocking Tick.
        [[nodiscard]] PARITY_APP_API std::optional<SchedulingTime> NextDeadline() const noexcept;

        // Stops a running session. Calls during startup, teardown, or a terminal state do nothing.
        // Inside loop callbacks, teardown is deferred until the active call returns.
        PARITY_APP_API void Stop() noexcept;

    private:
        friend struct Detail::ApplicationSetup;
        [[nodiscard]] Result<void> StartServices(ApplicationFactory factory,
                                                 ApplicationLaunchMode mode);
        [[nodiscard]] Result<ApplicationWork> Drive(bool blocking, std::stop_token stop);
        [[nodiscard]] Result<ApplicationWork> DriveLoop(bool blocking, std::stop_token stop);
        [[nodiscard]] Result<ApplicationWork> TickOnce(std::stop_token stop);
        void Close(ApplicationState terminalState) noexcept;

        AppContext context_;
        std::unique_ptr<ApplicationModule> module_;
        std::thread::id owner_;
        std::size_t startedServices_ = 0;
        ApplicationState state_ = ApplicationState::Ready;
        bool driving_ = false;
        bool stopRequested_ = false;
    };

    // Run a native session from a custom main. The caller supplies owned UTF-8 arguments and
    // process policy. A stop-possible token requires a session without a loop adapter.
    [[nodiscard]] PARITY_APP_API Result<void> RunApplication(ApplicationFactory factory,
                                                             ApplicationLaunchMode mode,
                                                             ApplicationArgs arguments,
                                                             std::stop_token stop = {});
} // namespace Parity

#endif
