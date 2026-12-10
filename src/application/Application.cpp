#include <Parity/Application/Application.h>
#include <Parity/Core/Assert.h>
#include <Parity/Core/Detail/OwnerThread.h>
#include <Parity/Core/Detail/Utf8.h>

#include "ApplicationSetup.h"
#include <algorithm>
#include <new>
#include <utility>

namespace Parity
{
    namespace
    {
        constexpr std::size_t TimerBudget = 64;
        constexpr std::size_t TimerCapacity = 256;

        bool ValidArguments(const ApplicationArgs& arguments)
        {
            std::size_t remaining = ApplicationArgumentLimits::TotalBytes;
            if (arguments.size() > ApplicationArgumentLimits::Count)
            {
                return false;
            }
            for (const auto& argument : arguments)
            {
                if (argument.size() > ApplicationArgumentLimits::BytesPerArgument ||
                    argument.size() > remaining || argument.find('\0') != std::string::npos ||
                    !Detail::IsValidUtf8(argument))
                {
                    return false;
                }
                remaining -= argument.size();
            }
            return true;
        }
    } // namespace

    bool AppContext::LaterTimer(const Timer& left, const Timer& right) noexcept
    {
        return left.deadline > right.deadline ||
               (left.deadline == right.deadline && left.id.value > right.id.value);
    }

    Result<ApplicationTimerId> AppContext::ScheduleAt(SchedulingTime deadline,
                                                      TimerCallback callback)
    {
        using Scheduled = Result<ApplicationTimerId>;
        if (!Detail::CheckOwnerThread(owner_))
        {
            return Scheduled::Failure(
                Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        if (!acceptingTimers_ || timers_.size() >= TimerCapacity || nextTimer_ == 0)
        {
            return Scheduled::Failure(
                {ErrorCode::Unavailable, "Application timer unavailable", {}});
        }
        if (!callback)
        {
            return Scheduled::Failure({ErrorCode::InvalidArguments, "Missing timer callback", {}});
        }
        return Detail::GuardResult(
            [&]() -> Scheduled
            {
                const ApplicationTimerId id{nextTimer_};
                timers_.push_back({deadline, id, std::move(callback)});
                std::push_heap(timers_.begin(), timers_.end(), LaterTimer);
                ++nextTimer_;
                return Scheduled::Success(id);
            });
    }

    Result<bool> AppContext::CancelTimer(ApplicationTimerId id)
    {
        if (!Detail::CheckOwnerThread(owner_))
        {
            return Result<bool>::Failure(
                Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        if (!acceptingTimers_)
        {
            return Result<bool>::Success(false);
        }
        const auto found = std::ranges::find(timers_, id, &Timer::id);
        if (found == timers_.end())
        {
            return Result<bool>::Success(false);
        }
        // The capture may schedule or cancel another timer when released.
        auto retired = std::move(found->callback);
        timers_.erase(found);
        std::make_heap(timers_.begin(), timers_.end(), LaterTimer);
        return Result<bool>::Success(true);
    }

    Result<void> AppContext::AddService(std::unique_ptr<AppService> service)
    {
        if (!composing_)
        {
            return Result<void>::Failure(
                {ErrorCode::Conflict,
                 "Services can only be added during application composition",
                 {}});
        }
        if (!service)
        {
            return Result<void>::Failure(
                {ErrorCode::InvalidArguments, "Missing application service", {}});
        }
        services_.push_back(std::move(service));
        return Result<void>::Success();
    }

    Result<void> AppContext::Wake()
    {
        if (loop_)
        {
            return loop_->Wake();
        }
        const std::lock_guard lock(wakeMutex_);
        wakePending_ = true;
        wakeCondition_.notify_one();
        return Result<void>::Success();
    }

    void AppContext::WaitForWake(std::stop_token stop, std::optional<SchedulingTime> deadline)
    {
        // Register before locking. Callback destruction must also follow unlock.
        const std::stop_callback wakeOnStop(stop,
                                            [this]
                                            {
                                                const std::lock_guard lock(wakeMutex_);
                                                wakeCondition_.notify_one();
                                            });
        std::unique_lock lock(wakeMutex_);
        const auto ready = [this, &stop]
        {
            return wakePending_ || stop.stop_requested();
        };
        if (deadline)
        {
            wakeCondition_.wait_until(lock, *deadline, ready);
        }
        else
        {
            wakeCondition_.wait(lock, ready);
        }
        wakePending_ = false;
    }

    Application::~Application() noexcept
    {
        Stop();
    }

    Result<void> Application::Start(ApplicationFactory factory)
    {
        return Start(factory, ApplicationLaunchMode::Default);
    }

    Result<void> Application::Start(ApplicationFactory factory, ApplicationLaunchMode mode)
    {
        return Start(factory, mode, {});
    }

    Result<void> Application::Start(ApplicationFactory factory, ApplicationLaunchMode mode,
                                    ApplicationArgs arguments)
    {
        PARITY_ASSERT(owner_ == std::thread::id{} || owner_ == std::this_thread::get_id());
        if (state_ != ApplicationState::Ready)
        {
            return Result<void>::Failure(
                {ErrorCode::Conflict, "Application session already started", {}});
        }

        owner_ = std::this_thread::get_id();
        context_.owner_ = owner_;
        state_ = ApplicationState::Starting;
        try
        {
            if (!ValidArguments(arguments))
            {
                Close(ApplicationState::Failed);
                return Result<void>::Failure(
                    {ErrorCode::InvalidArguments, "Invalid application arguments", {}});
            }
            context_.arguments_ = std::move(arguments);
            auto started = StartServices(factory, mode);
            if (started.HasValue())
            {
                state_ = ApplicationState::Running;
            }
            else
            {
                Close(ApplicationState::Failed);
            }
            return started;
        }
        catch (const std::bad_alloc&)
        {
            Close(ApplicationState::Failed);
            return Result<void>::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::StartupAllocationFailed));
        }
        catch (...)
        {
            Close(ApplicationState::Failed);
            return Result<void>::Failure(
                Error::Builtin(ErrorCode::InternalError, ErrorReason::StartupThrew));
        }
    }

    Result<void> Application::StartServices(ApplicationFactory factory, ApplicationLaunchMode mode)
    {
        if (mode != ApplicationLaunchMode::Default && mode != ApplicationLaunchMode::Headless)
        {
            return Result<void>::Failure(
                {ErrorCode::InvalidArguments, "Unknown application launch mode", {}});
        }
        if (!factory)
        {
            return Result<void>::Failure(
                {ErrorCode::InvalidArguments, "Missing application factory", {}});
        }

        auto created = factory();
        auto* definition = created.TryValue();
        if (!definition)
        {
            return Result<void>::Failure(*created.TryError());
        }
        context_.config_ = std::move(definition->config);
        context_.loop_ = std::move(definition->loop);
        module_ = std::move(definition->module);
        if (!module_)
        {
            return Result<void>::Failure(
                {ErrorCode::InvalidArguments, "Missing application module", {}});
        }

        if (context_.loop_ && (mode == ApplicationLaunchMode::Headless || definition->createLoop))
        {
            return Result<void>::Failure({ErrorCode::InvalidArguments,
                                          "Preconstructed loop conflicts with launch configuration",
                                          {}});
        }
        if (mode == ApplicationLaunchMode::Default && definition->createLoop)
        {
            auto createdLoop = definition->createLoop(*module_);
            auto* loop = createdLoop.TryValue();
            if (!loop)
            {
                return Result<void>::Failure(*createdLoop.TryError());
            }
            if (!*loop)
            {
                return Result<void>::Failure(
                    {ErrorCode::InvalidArguments, "Loop factory returned an empty adapter", {}});
            }
            context_.loop_ = std::move(*loop);
        }
        context_.composing_ = true;
        context_.acceptingTimers_ = true;
        auto composed = module_->Compose(context_);
        context_.composing_ = false;
        if (!composed.HasValue())
        {
            return composed;
        }

        while (startedServices_ < context_.services_.size())
        {
            auto started = context_.services_[startedServices_]->Start(context_);
            if (!started.HasValue())
            {
                return started;
            }
            ++startedServices_;
        }
        return Result<void>::Success();
    }

    Result<void> Application::Run()
    {
        return Run({});
    }

    Result<void> Application::Run(std::stop_token stop)
    {
        const auto outcome = Drive(true, std::move(stop));
        if (const auto* error = outcome.TryError())
        {
            return Result<void>::Failure(*error);
        }
        return Result<void>::Success();
    }

    Result<void> Application::RunOnce(const ApplicationOnce& run, std::stop_token stop)
    {
        if (owner_ != std::this_thread::get_id() || state_ != ApplicationState::Running ||
            driving_ || context_.GetLoop())
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Conflict));
        }
        driving_ = true;
        const AppContext::TickStop tickStop{stopRequested_, stop};
        context_.tickStop_ = &tickStop;
        auto outcome = Detail::GuardResult(
            [&]() -> Result<void>
            {
                if (stopRequested_ || stop.stop_requested())
                {
                    return Result<void>::Failure(Error::Builtin(ErrorCode::Cancelled));
                }
                return run ? run(*module_, stop)
                           : Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
            });
        context_.tickStop_ = nullptr;
        driving_ = false;
        Close(outcome ? ApplicationState::Stopped : ApplicationState::Failed);
        return outcome;
    }

    Result<ApplicationWork> Application::Tick()
    {
        return Drive(false, {});
    }

    Result<void> Detail::ApplicationSetup::Run(
        Application& app, const Delegate<Result<void>(AppContext&, ApplicationModule&)>& setup,
        std::stop_token stop)
    {
        if (app.owner_ != std::this_thread::get_id() || app.state_ != ApplicationState::Running ||
            app.driving_ || app.context_.GetLoop() || !setup)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Conflict));
        }
        app.driving_ = true;
        auto configured = GuardResult(
            [&]() -> Result<void>
            {
                if (stop.stop_requested())
                {
                    return Result<void>::Failure(Error::Builtin(ErrorCode::Cancelled));
                }
                return setup(app.context_, *app.module_);
            });
        app.driving_ = false;
        if (!configured)
        {
            app.Close(ApplicationState::Failed);
            return configured;
        }
        return app.Run(std::move(stop));
    }

    std::optional<SchedulingTime> Application::NextDeadline() const noexcept
    {
        const bool owner = owner_ == std::thread::id{} || owner_ == std::this_thread::get_id();
        PARITY_ASSERT(owner);
        if (!owner || !context_.acceptingTimers_ || context_.timers_.empty())
        {
            return std::nullopt;
        }
        return context_.timers_.front().deadline;
    }

    Result<ApplicationWork> Application::Drive(bool blocking, std::stop_token stop)
    {
        PARITY_ASSERT(owner_ == std::thread::id{} || owner_ == std::this_thread::get_id());
        if (state_ != ApplicationState::Running || driving_)
        {
            return Result<ApplicationWork>::Failure(
                {ErrorCode::Conflict, "Application loop requires a running, inactive session", {}});
        }
        if (stop.stop_possible() && context_.GetLoop())
        {
            return Result<ApplicationWork>::Failure(
                {ErrorCode::InvalidArguments, "A stop token requires a headless session", {}});
        }

        driving_ = true;
        try
        {
            auto outcome = DriveLoop(blocking, std::move(stop));
            driving_ = false;
            if (const auto* work = outcome.TryValue())
            {
                if (*work == ApplicationWork::Stop)
                {
                    Close(ApplicationState::Stopped);
                }
            }
            else
            {
                Close(ApplicationState::Failed);
            }
            return outcome;
        }
        catch (const std::bad_alloc&)
        {
            driving_ = false;
            Close(ApplicationState::Failed);
            return Result<ApplicationWork>::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::LoopAllocationFailed));
        }
        catch (...)
        {
            driving_ = false;
            Close(ApplicationState::Failed);
            return Result<ApplicationWork>::Failure(
                Error::Builtin(ErrorCode::InternalError, ErrorReason::LoopThrew));
        }
    }

    Result<ApplicationWork> Application::DriveLoop(bool blocking, std::stop_token stop)
    {
        auto* loop = context_.GetLoop();
        while (!stopRequested_ && !stop.stop_requested())
        {
            if (blocking && loop)
            {
                const auto pumped = loop->Pump();
                if (const auto* error = pumped.TryError())
                {
                    return Result<ApplicationWork>::Failure(*error);
                }
                if (stopRequested_)
                {
                    break;
                }
            }

            auto outcome = TickOnce(stop);
            const auto* work = outcome.TryValue();
            if (!work || *work == ApplicationWork::Stop || !blocking)
            {
                return outcome;
            }
            if (*work == ApplicationWork::Idle)
            {
                const auto deadline = NextDeadline();
                if (loop)
                {
                    const auto ready = loop->Wait(deadline);
                    if (const auto* error = ready.TryError())
                    {
                        return Result<ApplicationWork>::Failure(*error);
                    }
                }
                else
                {
                    context_.WaitForWake(stop, deadline);
                }
            }
        }
        return Result<ApplicationWork>::Success(ApplicationWork::Stop);
    }

    Result<ApplicationWork> Application::TickOnce(std::stop_token stop)
    {
        ApplicationWork readyWork = ApplicationWork::Idle;
        if (auto* loop = context_.GetLoop())
        {
            auto outcome = loop->DispatchReady(stopRequested_);
            const auto* work = outcome.TryValue();
            if (!work || *work == ApplicationWork::Stop)
            {
                return outcome;
            }
            if (stopRequested_)
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
            readyWork = *work;
        }

        auto& timers = context_.timers_;
        const auto timerReady = [&]
        {
            return !timers.empty() && timers.front().deadline <= context_.Now();
        };
        for (std::size_t count = 0; count < TimerBudget && timerReady(); ++count)
        {
            if (stopRequested_ || stop.stop_requested())
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
            std::pop_heap(timers.begin(), timers.end(), AppContext::LaterTimer);
            auto timer = std::move(timers.back());
            timers.pop_back();
            const auto result = timer.callback();
            if (const auto* error = result.TryError())
            {
                return Result<ApplicationWork>::Failure(*error);
            }
            if (stopRequested_ || stop.stop_requested())
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
        }
        if (stopRequested_ || stop.stop_requested())
        {
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }
        const AppContext::TickStop tickStop{stopRequested_, stop};
        context_.tickStop_ = &tickStop;
        auto outcome = module_->OnTick(context_);
        context_.tickStop_ = nullptr;
        const auto* work = outcome.TryValue();
        if (!work || *work == ApplicationWork::Stop)
        {
            return outcome;
        }
        if (stopRequested_ || stop.stop_requested())
        {
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }
        if (readyWork == ApplicationWork::WorkRemaining || timerReady())
        {
            return Result<ApplicationWork>::Success(ApplicationWork::WorkRemaining);
        }
        return outcome;
    }

    void Application::Stop() noexcept
    {
        PARITY_ASSERT(owner_ == std::thread::id{} || owner_ == std::this_thread::get_id());
        if (state_ == ApplicationState::Running)
        {
            if (driving_)
            {
                stopRequested_ = true;
            }
            else
            {
                Close(ApplicationState::Stopped);
            }
        }
    }

    void Application::Close(ApplicationState terminalState) noexcept
    {
        context_.tickStop_ = nullptr;
        context_.composing_ = false;
        state_ = ApplicationState::Stopping;
        context_.acceptingTimers_ = false;
        context_.timers_.clear();
        while (!context_.services_.empty())
        {
            if (context_.services_.size() == startedServices_)
            {
                context_.services_.back()->Stop();
                --startedServices_;
            }
            context_.services_.pop_back();
        }
        module_.reset();
        context_.loop_.reset();
        state_ = terminalState;
    }

    Result<void> RunApplication(ApplicationFactory factory, ApplicationLaunchMode mode,
                                ApplicationArgs arguments, std::stop_token stop)
    {
        Application application;
        const auto started = application.Start(factory, mode, std::move(arguments));
        if (!started)
        {
            return started;
        }
        return application.Run(std::move(stop));
    }
} // namespace Parity
