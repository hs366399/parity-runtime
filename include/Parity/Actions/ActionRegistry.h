#ifndef PARITY_ACTIONS_ACTION_REGISTRY_H
#define PARITY_ACTIONS_ACTION_REGISTRY_H

#include <Parity/Actions/ActionAuthority.h>
#include <Parity/Actions/ActionQuery.h>
#include <Parity/Actions/ActionRef.h>
#include <Parity/Actions/Detail/NamedActionCodec.h>
#include <Parity/Core/Assert.h>
#include <Parity/Core/Result.h>

#include <cstdint>
#include <memory>
#include <new>
#include <optional>
#include <thread>
#include <type_traits>
#include <typeindex>
#include <typeinfo>
#include <utility>

namespace Parity
{
    namespace Detail
    {
        struct ActionRegistryState;
    }

    class ActionScope final
    {
    public:
        ActionScope(ActionScope&&) noexcept = default;
        ActionScope& operator=(ActionScope&&) = delete;
        PARITY_ACTIONS_API ~ActionScope();

        // Move, close and destroy on the registry owner thread. Close before releasing a borrowed
        // service. Keep that service alive until any active validation or handler returns.
        [[nodiscard]] PARITY_ACTIONS_API Result<void> Close();

        // Retire one registration that belongs to this scope.
        [[nodiscard]] PARITY_ACTIONS_API Result<void> Unregister(const ActionId& id);

        template <typename Signature>
        [[nodiscard]] Result<ActionRef<Signature>>
        Register(ActionId id, typename ActionRef<Signature>::Handler handler,
                 typename ActionRef<Signature>::Validator validator = {})
        {
            return RegisterImpl<Signature>(id, handler, validator, {}, {});
        }

        // The descriptor and the typed handler share one registration and one lifetime.
        template <typename Signature>
        [[nodiscard]] Result<ActionRef<Signature>>
        RegisterDescribed(ActionDescriptor descriptor,
                          typename ActionRef<Signature>::Handler handler,
                          typename ActionRef<Signature>::Validator validator = {},
                          ActionAvailability availability = {}, ActionRevision revision = {})
        {
            return RegisterImpl<Signature>(descriptor, handler, validator, std::move(availability),
                                           std::move(revision));
        }

        // Atomically replace a described registration with the same ID and signature in this scope.
        template <typename Signature>
        [[nodiscard]] Result<ActionRef<Signature>>
        UpdateDescribed(ActionDescriptor descriptor, typename ActionRef<Signature>::Handler handler,
                        typename ActionRef<Signature>::Validator validator = {},
                        ActionAvailability availability = {}, ActionRevision revision = {})
        {
            return RegisterImpl<Signature, true>(descriptor, handler, validator,
                                                 std::move(availability), std::move(revision));
        }

    private:
        friend class ActionRegistry;

        template <typename Signature, bool updating = false, typename Definition>
        [[nodiscard]] Result<ActionRef<Signature>>
        RegisterImpl(Definition& definition, typename ActionRef<Signature>::Handler& handler,
                     typename ActionRef<Signature>::Validator& validator,
                     ActionAvailability availability, ActionRevision revision)
        {
            using Registration = Result<ActionRef<Signature>>;
            using Record = Detail::TypedActionRecord<Signature>;
            constexpr bool described = std::is_same_v<Definition, ActionDescriptor>;
            const bool owner = std::this_thread::get_id() == owner_;
            PARITY_ASSERT(owner);
            if (!owner)
            {
                return Registration::Failure({ErrorCode::Conflict, "Wrong thread", {}});
            }
            if (!handler)
            {
                return Registration::Failure(
                    {ErrorCode::InvalidArguments, "Missing action ID or handler", {}});
            }
            if constexpr (!described)
            {
                if (definition.Text().empty())
                {
                    return Registration::Failure(
                        {ErrorCode::InvalidArguments, "Missing action ID or handler", {}});
                }
            }
            const auto state = state_.lock();
            if (!state)
            {
                return Registration::Failure({ErrorCode::Unavailable, "Scope is closed", {}});
            }
            const auto scope = scope_;
            const auto thread = owner_;
            try
            {
                std::shared_ptr<Record> record;
                if constexpr (described)
                {
                    if (!Record::Matches(definition) || !Record::HasValidDescriptor(definition))
                    {
                        return Registration::Failure({ErrorCode::InvalidArguments,
                                                      "Invalid action descriptor or signature",
                                                      {}});
                    }
                    auto description = std::make_unique<Detail::DescribedAction>(
                        std::move(definition), std::move(availability), std::move(revision),
                        Detail::NamedActionCodec<Signature>::Handler());
                    record = std::make_shared<Record>(std::move(description), std::move(handler),
                                                      std::move(validator));
                }
                else
                {
                    record = std::make_shared<Record>(std::move(definition), std::move(handler),
                                                      std::move(validator));
                }
                if constexpr (updating)
                {
                    if (const auto error = Replace(state, scope, record))
                    {
                        return Registration::Failure({*error, {}, {}});
                    }
                }
                else
                {
                    if (const auto error = Add(state, scope, record))
                    {
                        return Registration::Failure({*error,
                                                      *error == ErrorCode::Conflict
                                                          ? "Duplicate action ID"
                                                          : "Scope is closed",
                                                      {}});
                    }
                }
                return Registration::Success(ActionRef<Signature>(record, thread));
            }
            catch (const std::bad_alloc&)
            {
                return Registration::Failure({ErrorCode::Unavailable, {}, {}});
            }
            catch (...)
            {
                return Registration::Failure({ErrorCode::InternalError, {}, {}});
            }
        }

        ActionScope(std::weak_ptr<Detail::ActionRegistryState> state, std::uint64_t scope,
                    std::thread::id owner) noexcept;
        [[nodiscard]] static PARITY_ACTIONS_API std::optional<ErrorCode>
        Add(const std::shared_ptr<Detail::ActionRegistryState>& state, std::uint64_t scope,
            const std::shared_ptr<Detail::ActionRecord>& record);
        [[nodiscard]] static PARITY_ACTIONS_API std::optional<ErrorCode>
        Replace(const std::shared_ptr<Detail::ActionRegistryState>& state, std::uint64_t scope,
                const std::shared_ptr<Detail::ActionRecord>& record);

        std::weak_ptr<Detail::ActionRegistryState> state_;
        std::uint64_t scope_;
        std::thread::id owner_;
    };

    struct ResolvedNamedAction
    {
        NamedActionRef reference;
        ActionDescriptor descriptor;
    };

    class ActionRegistry final
    {
    public:
        // Create, register, find, close scopes and destroy on a single owner thread.
        // Construction allocates the shared registry state.
        PARITY_ACTIONS_API ActionRegistry();
        explicit PARITY_ACTIONS_API ActionRegistry(ActionPolicy policy);
        PARITY_ACTIONS_API ~ActionRegistry();
        ActionRegistry(const ActionRegistry&) = delete;
        ActionRegistry& operator=(const ActionRegistry&) = delete;

        [[nodiscard]] PARITY_ACTIONS_API Result<ActionScope> CreateScope();
        [[nodiscard]] PARITY_ACTIONS_API ActionAuthority* Authority() noexcept;
        [[nodiscard]] PARITY_ACTIONS_API const ActionAudit* Audit() const noexcept;
        [[nodiscard]] PARITY_ACTIONS_API Result<NamedActionRef> FindNamed(const ActionId& id) const;

        // Resolve one registration and copy its descriptor after checking the caller's grants.
        // Per-invocation approval and availability are checked by dispatch.
        [[nodiscard]] PARITY_ACTIONS_API Result<ResolvedNamedAction>
        FindNamedForCaller(const ActionId& id, const ActionPrincipal& principal) const;

        // Discover descriptor copies on the owner thread. Resume with the same filters and any
        // valid limit. A stale revision fails with Conflict, and foreign cursors or changed filters
        // fail with InvalidArguments. Availability and authorization are separate operations.
        [[nodiscard]] PARITY_ACTIONS_API Result<ActionQueryPage>
        Query(const ActionQuery& query = {},
              const std::optional<ActionQueryCursor>& cursor = std::nullopt) const;

        // Passive owner-thread discovery never requests per-invocation approval.
        [[nodiscard]] PARITY_ACTIONS_API bool
        IsDiscoverable(const ActionId& id, const InvocationContext& context,
                       bool evaluateAvailability = true) const;
        [[nodiscard]] PARITY_ACTIONS_API std::uint64_t CatalogRevision() const noexcept;

        template <typename Signature>
        [[nodiscard]] Result<ActionRef<Signature>> Find(const ActionId& id) const
        {
            using Lookup = Result<ActionRef<Signature>>;
            const auto found = FindRecord(id, typeid(Signature));
            if (const auto* error = found.TryError())
            {
                return Lookup::Failure(*error);
            }
            return Lookup::Success(ActionRef<Signature>(
                std::static_pointer_cast<Detail::TypedActionRecord<Signature>>(*found.TryValue()),
                owner_));
        }

    private:
        [[nodiscard]] PARITY_ACTIONS_API Result<std::shared_ptr<Detail::ActionRecord>>
        FindRecord(const ActionId& id, std::type_index signature) const;

        const std::thread::id owner_;
        std::shared_ptr<Detail::ActionRegistryState> state_;
    };
} // namespace Parity

#endif
