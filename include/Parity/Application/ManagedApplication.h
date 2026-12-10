#ifndef PARITY_APPLICATION_MANAGED_APPLICATION_H
#define PARITY_APPLICATION_MANAGED_APPLICATION_H

#include <Parity/Actions/ActionBindings.h>
#include <Parity/Actions/ActionRuntime.h>
#include <Parity/Application/Application.h>
#include <Parity/Application/ManagedExport.h>
#include <Parity/State/StateDomain.h>

#include <memory>
#include <optional>

namespace Parity
{
    namespace Detail
    {
        struct ManagedApplicationSession;
        struct ManagedActions;
    } // namespace Detail

    struct ManagedApplicationOptions
    {
        std::optional<ActionPolicy> actions;
        std::optional<StateDomainLimits> state;
    };

    // Borrowed during the synchronous owner-thread composition and tick callbacks.
    class ManagedAppContext final
    {
    public:
        ManagedAppContext(const ManagedAppContext&) = delete;
        ManagedAppContext& operator=(const ManagedAppContext&) = delete;

        [[nodiscard]] AppContext& App() const noexcept
        {
            return app_;
        }

        // Disabled facilities return nullptr. Invoke actions directly during owner callbacks.
        // Producers may retain Commands for submission only and must quiesce in AppService::Stop.
        [[nodiscard]] PARITY_MANAGED_APP_API ActionRuntime* Actions() const noexcept;
        [[nodiscard]] PARITY_MANAGED_APP_API CommandDispatcher* Commands() const noexcept;
        [[nodiscard]] PARITY_MANAGED_APP_API StateDomain* State() const noexcept;

        // Declare bindings during composition. Keep the receiver alive through retirement.
        template <typename Service, typename... Entries>
        [[nodiscard]] Result<void> BindActions(Service& service,
                                               const ActionBindings<Entries...>& bindings)
        {
            if (!composing_)
            {
                return Result<void>::Failure(
                    {ErrorCode::Conflict, "Managed actions can only bind during composition", {}});
            }
            if (auto* runtime = Actions())
            {
                return RetainBinding(
                    RegisterActionBindings(runtime->Registry(), service, bindings));
            }
            return RetainBinding(Result<ActionScope>::Failure(
                {ErrorCode::Unavailable, "Managed actions are disabled", {}}));
        }

    private:
        friend class ManagedApplicationModule;
        friend struct Detail::ManagedActions;
        ManagedAppContext(AppContext& app, Detail::ManagedApplicationSession* session,
                          bool composing = false) noexcept
            : app_(app), session_(session), composing_(composing)
        {
        }

        [[nodiscard]] PARITY_MANAGED_APP_API Result<void> RetainBinding(Result<ActionScope> scope);

        AppContext& app_;
        Detail::ManagedApplicationSession* session_;
        bool composing_;
        std::optional<Error> bindingError_;
    };

    class PARITY_MANAGED_APP_TYPE_API ManagedApplicationModule : public ApplicationModule
    {
    public:
        PARITY_MANAGED_APP_API ~ManagedApplicationModule() override;

    protected:
        explicit PARITY_MANAGED_APP_API
        ManagedApplicationModule(ManagedApplicationOptions options = {});
        [[nodiscard]] virtual Result<void> ComposeManaged(ManagedAppContext& context) = 0;
        [[nodiscard]] PARITY_MANAGED_APP_API virtual Result<ApplicationWork>
        TickManaged(ManagedAppContext& context);

    private:
        friend struct Detail::ManagedActions;
        [[nodiscard]] PARITY_MANAGED_APP_API Result<void> Compose(AppContext& context) final;
        [[nodiscard]] PARITY_MANAGED_APP_API Result<ApplicationWork>
        OnTick(AppContext& context) final;

        ManagedApplicationOptions options_;
        std::unique_ptr<Detail::ManagedApplicationSession> session_;
    };
} // namespace Parity

#endif
