#ifndef PARITY_ACTIONS_ACTION_AUTHORITY_H
#define PARITY_ACTIONS_ACTION_AUTHORITY_H

#include <Parity/Actions/ActionDescriptor.h>
#include <Parity/Actions/InvocationContext.h>

#include <cstddef>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

namespace Parity
{
    class ActionRegistry;
    namespace Detail
    {
        struct ActionRecord;
        constexpr std::size_t MaxActionIdentityBytes = 128;

        constexpr bool IsSafeActionIdentity(std::string_view id) noexcept
        {
            if (id.empty() || id.size() > MaxActionIdentityBytes)
            {
                return false;
            }
            for (const char c : id)
            {
                const bool accepted = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                                      (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' ||
                                      c == '@';
                if (!accepted)
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace Detail

    struct ActionGrants
    {
        bool read = false;
        bool mutateReversible = false;
        bool mutateDestructive = false;
        bool externalEffect = false;
    };

    // The application issues handles only after identifying a local caller or authenticating
    // an external caller. A broker is consulted once per approval-required invocation.
    using ActionApproval =
        Delegate<Result<void>(std::string_view, const ActionId&, const InvocationContext&)>;

    struct ActionPolicy
    {
        ActionApproval approve;
    };

    class ActionAuthority final
    {
    public:
        static constexpr std::size_t MaxIdentityBytes = Detail::MaxActionIdentityBytes;

        ActionAuthority(const ActionAuthority&) = delete;
        ActionAuthority& operator=(const ActionAuthority&) = delete;

        [[nodiscard]] PARITY_ACTIONS_API Result<ActionPrincipal> Issue(std::string_view id,
                                                                       ActionGrants grants);
        [[nodiscard]] PARITY_ACTIONS_API bool SetGrants(const ActionPrincipal& principal,
                                                        ActionGrants grants) noexcept;
        [[nodiscard]] PARITY_ACTIONS_API bool Revoke(const ActionPrincipal& principal) noexcept;
        [[nodiscard]] PARITY_ACTIONS_API std::string_view
        VerifiedId(const ActionPrincipal& principal) const noexcept;
        // Checks current authority and ownership for native policy composition.
        [[nodiscard]] PARITY_ACTIONS_API bool
        OwnsActivePrincipal(const ActionPrincipal& principal) const noexcept;

    private:
        friend class ActionRegistry;
        friend struct Detail::ActionRecord;
        explicit ActionAuthority(ActionPolicy policy);
        [[nodiscard]] bool OnOwner() const noexcept;
        [[nodiscard]] bool IsBound(const ActionPrincipal& principal) const noexcept;
        [[nodiscard]] bool Allows(const ActionPrincipal& principal, ActionRisk risk) const noexcept;
        [[nodiscard]] Result<void> Approve(const ActionDescriptor& descriptor,
                                           const InvocationContext& context) const;

        const std::thread::id owner_ = std::this_thread::get_id();
        const std::shared_ptr<const int> identity_;
        const ActionApproval approve_;
        std::vector<std::shared_ptr<ActionPrincipal::Proof>> principals_;
    };
} // namespace Parity

#endif
