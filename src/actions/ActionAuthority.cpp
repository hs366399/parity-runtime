#include <Parity/Actions/ActionAuthority.h>
#include <Parity/Core/Detail/OwnerThread.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>

namespace Parity
{
    struct ActionPrincipal::Proof
    {
        Proof(const std::shared_ptr<const int>& owner, std::string_view name, ActionGrants initial)
            : authority(owner), id(name), grants(initial)
        {
        }

        const std::weak_ptr<const int> authority;
        const std::string id;
        ActionGrants grants;
        std::atomic_bool active = true;
    };

    bool ActionPrincipal::IsActive() const noexcept
    {
        return proof_ && proof_->active.load() && !proof_->authority.expired();
    }

    ActionAuthority::ActionAuthority(ActionPolicy policy)
        : identity_(std::make_shared<const int>(0)), approve_(std::move(policy.approve))
    {
    }

    bool ActionAuthority::OnOwner() const noexcept
    {
        return Detail::CheckOwnerThread(owner_);
    }

    Result<ActionPrincipal> ActionAuthority::Issue(std::string_view id, ActionGrants grants)
    {
        using Issued = Result<ActionPrincipal>;
        if (!OnOwner())
        {
            return Issued::Failure(Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        if (!Detail::IsSafeActionIdentity(id))
        {
            return Issued::Failure(
                Error::Builtin(ErrorCode::InvalidArguments, ErrorReason::InvalidInvocationKey));
        }
        if (std::ranges::any_of(principals_,
                                [id](const auto& proof)
                                {
                                    return proof->id == id;
                                }))
        {
            return Issued::Failure({ErrorCode::Conflict, "Principal already issued", {}});
        }
        return Detail::GuardResult(
            [&]
            {
                ActionPrincipal principal;
                principal.proof_ = std::make_shared<ActionPrincipal::Proof>(identity_, id, grants);
                principals_.push_back(principal.proof_);
                return Issued::Success(std::move(principal));
            });
    }

    bool ActionAuthority::IsBound(const ActionPrincipal& principal) const noexcept
    {
        return principal.proof_ && !principal.proof_->authority.owner_before(identity_) &&
               !identity_.owner_before(principal.proof_->authority);
    }

    bool ActionAuthority::SetGrants(const ActionPrincipal& principal, ActionGrants grants) noexcept
    {
        if (!OnOwner() || !IsBound(principal) || !principal.proof_->active)
        {
            return false;
        }
        principal.proof_->grants = grants;
        return true;
    }

    bool ActionAuthority::Revoke(const ActionPrincipal& principal) noexcept
    {
        if (!OnOwner() || !IsBound(principal) || !principal.proof_->active)
        {
            return false;
        }
        principal.proof_->active = false;
        std::erase(principals_, principal.proof_);
        return true;
    }

    bool ActionAuthority::Allows(const ActionPrincipal& principal, ActionRisk risk) const noexcept
    {
        if (!IsBound(principal) || !principal.proof_->active)
        {
            return false;
        }
        const auto grants = principal.proof_->grants;
        switch (risk)
        {
        case ActionRisk::Read:
            return grants.read;
        case ActionRisk::MutateReversible:
            return grants.mutateReversible;
        case ActionRisk::MutateDestructive:
            return grants.mutateDestructive;
        case ActionRisk::ExternalEffect:
            return grants.externalEffect;
        case ActionRisk::Unspecified:
            break;
        }
        return false;
    }

    std::string_view ActionAuthority::VerifiedId(const ActionPrincipal& principal) const noexcept
    {
        return IsBound(principal) ? std::string_view(principal.proof_->id) : std::string_view{};
    }

    bool ActionAuthority::OwnsActivePrincipal(const ActionPrincipal& principal) const noexcept
    {
        return owner_ == std::this_thread::get_id() && IsBound(principal) && principal.IsActive();
    }

    Result<void> ActionAuthority::Approve(const ActionDescriptor& descriptor,
                                          const InvocationContext& context) const
    {
        if (descriptor.risk != ActionRisk::MutateDestructive &&
            descriptor.risk != ActionRisk::ExternalEffect)
        {
            return Result<void>::Success();
        }
        if (!approve_ || !Detail::IsSafeActionIdentity(context.invocationId))
        {
            return Result<void>::Failure({ErrorCode::PermissionDenied,
                                          "Invocation requires approval",
                                          {},
                                          "approval_required"});
        }
        return approve_(context.principal.proof_->id, descriptor.id, context);
    }
} // namespace Parity
