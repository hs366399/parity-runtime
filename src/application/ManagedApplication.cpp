#include <Parity/Application/ManagedApplication.h>

#include "ManagedActions.h"
#include <functional>
#include <utility>
#include <vector>

namespace Parity
{
    namespace Detail
    {
        struct ManagedApplicationSession
        {
            void Retire() noexcept
            {
                if (std::exchange(retired, true))
                {
                    return;
                }
                if (serviceStarted)
                {
                    service->Stop();
                    serviceStarted = false;
                }
                service.reset();
                if (auto* live = std::exchange(frontend, nullptr))
                {
                    live->Stop();
                }
                if (dispatcher)
                {
                    (void)dispatcher->Shutdown();
                }
                while (!scopes.empty())
                {
                    scopes.pop_back();
                }
            }

            std::unique_ptr<CommandDispatcher> dispatcher;
            std::optional<ActionRuntime> actions;
            std::optional<StateDomain> state;
            std::vector<ActionScope> scopes;
            std::unique_ptr<AppService> service;
            ManagedFrontend* frontend = nullptr;
            bool serviceStarted = false;
            bool retired = false;
        };
    } // namespace Detail

    Result<void> Detail::ManagedActions::Visit(
        ApplicationModule& module,
        const Delegate<Result<void>(ActionRuntime&, CommandDispatcher&)>& callback)
    {
        auto* managed = dynamic_cast<ManagedApplicationModule*>(&module);
        auto* session = managed ? managed->session_.get() : nullptr;
        if (!session || session->retired || !session->actions || !session->dispatcher)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
        }
        return callback(*session->actions, *session->dispatcher);
    }

    Result<void> Detail::ManagedActions::Attach(ApplicationModule& module,
                                                ManagedFrontend& frontend)
    {
        auto* managed = dynamic_cast<ManagedApplicationModule*>(&module);
        auto* session = managed ? managed->session_.get() : nullptr;
        if (!session || session->retired || !session->actions || session->frontend)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
        }
        session->frontend = &frontend;
        return Result<void>::Success();
    }

    Result<void> Detail::ManagedActions::AttachService(ManagedAppContext& context,
                                                       std::unique_ptr<AppService> service)
    {
        auto* session = context.session_;
        if (!context.composing_ || !session || !session->actions || session->retired)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Unavailable));
        }
        if (!service || session->service)
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::Conflict));
        }
        session->service = std::move(service);
        return Result<void>::Success();
    }

    namespace
    {
        // Close the managed runtime before App stops domain services. The module keeps the
        // underlying objects alive until those services have quiesced their producers.
        class ManagedRetirement final : public AppService
        {
        public:
            explicit ManagedRetirement(Detail::ManagedApplicationSession& session) noexcept
                : session_(session)
            {
            }

            ~ManagedRetirement() override
            {
                session_.Retire();
            }

            Result<void> Start(AppContext& context) override
            {
                if (session_.service)
                {
                    auto started = session_.service->Start(context);
                    session_.serviceStarted = started.HasValue();
                    return started;
                }
                return Result<void>::Success();
            }

            void Stop() noexcept override
            {
                session_.Retire();
            }

        private:
            Detail::ManagedApplicationSession& session_;
        };
    } // namespace

    ActionRuntime* ManagedAppContext::Actions() const noexcept
    {
        return session_ && session_->actions ? &*session_->actions : nullptr;
    }

    CommandDispatcher* ManagedAppContext::Commands() const noexcept
    {
        return session_ ? session_->dispatcher.get() : nullptr;
    }

    StateDomain* ManagedAppContext::State() const noexcept
    {
        return session_ && session_->state ? &*session_->state : nullptr;
    }

    Result<void> ManagedAppContext::RetainBinding(Result<ActionScope> scope)
    {
        const auto retained = Detail::GuardResult(
            [&]
            {
                if (const auto* error = scope.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                session_->scopes.push_back(std::move(scope).TakeValue());
                return Result<void>::Success();
            });
        if (const auto* error = retained.TryError(); error && !bindingError_)
        {
            bindingError_.emplace(*error);
        }
        return retained;
    }

    ManagedApplicationModule::ManagedApplicationModule(ManagedApplicationOptions options)
        : options_(std::move(options))
    {
    }

    ManagedApplicationModule::~ManagedApplicationModule() = default;

    Result<void> ManagedApplicationModule::Compose(AppContext& app)
    {
        std::unique_ptr<ManagedRetirement> retirement;
        if (options_.actions || options_.state)
        {
            session_ = std::make_unique<Detail::ManagedApplicationSession>();
            if (options_.actions)
            {
                auto dispatcher = CommandDispatcher::Create(
                    [&app]
                    {
                        return app.Wake();
                    });
                if (const auto* error = dispatcher.TryError())
                {
                    return Result<void>::Failure(*error);
                }
                session_->dispatcher = std::move(dispatcher).TakeValue();
                session_->actions.emplace(*session_->dispatcher, std::move(*options_.actions));
            }
            if (options_.state)
            {
                session_->state.emplace(*options_.state);
            }
            retirement = std::make_unique<ManagedRetirement>(*session_);
        }

        ManagedAppContext context{app, session_.get(), true};
        auto composed = ComposeManaged(context);
        if (!composed)
        {
            return composed;
        }
        if (context.bindingError_)
        {
            return Result<void>::Failure(*context.bindingError_);
        }
        if (!retirement)
        {
            return composed;
        }
        return app.AddService(std::move(retirement));
    }

    Result<ApplicationWork> ManagedApplicationModule::OnTick(AppContext& app)
    {
        ManagedAppContext context{app, session_.get()};
        auto* dispatcher = context.Commands();
        const auto stopRequested = [&app]() noexcept
        {
            return app.TickStopRequested();
        };
        if (dispatcher)
        {
            const auto drained =
                dispatcher->Drain(CommandDispatcher::DefaultDrainBudget, std::cref(stopRequested));
            if (const auto* error = drained.TryError())
            {
                return Result<ApplicationWork>::Failure(*error);
            }
            if (app.TickStopRequested())
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
        }

        auto frontendWork = ApplicationWork::Idle;
        if (session_ && session_->frontend)
        {
            auto frontend = session_->frontend->Tick(context);
            if (!frontend || *frontend == ApplicationWork::Stop)
            {
                return frontend;
            }
            frontendWork = *frontend;
            if (stopRequested())
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
        }

        auto outcome = TickManaged(context);
        const auto* work = outcome.TryValue();
        if (!work || *work == ApplicationWork::Stop)
        {
            return outcome;
        }
        if (stopRequested())
        {
            return Result<ApplicationWork>::Success(ApplicationWork::Stop);
        }
        if (auto* state = context.State())
        {
            const auto flushed = state->FlushUntil(std::cref(stopRequested));
            if (const auto* error = flushed.TryError())
            {
                return Result<ApplicationWork>::Failure(*error);
            }
            if (stopRequested())
            {
                return Result<ApplicationWork>::Success(ApplicationWork::Stop);
            }
        }
        if (*work == ApplicationWork::Idle && (frontendWork == ApplicationWork::WorkRemaining ||
                                               (dispatcher && dispatcher->PendingCount() != 0)))
        {
            return Result<ApplicationWork>::Success(ApplicationWork::WorkRemaining);
        }
        return outcome;
    }

    Result<ApplicationWork> ManagedApplicationModule::TickManaged(ManagedAppContext& context)
    {
        const auto* session = context.session_;
        return Result<ApplicationWork>::Success(
            session && (session->frontend || session->serviceStarted) ? ApplicationWork::Idle
                                                                      : ApplicationWork::Stop);
    }
} // namespace Parity
