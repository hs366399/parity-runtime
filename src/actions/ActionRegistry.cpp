#include <Parity/Actions/ActionRegistry.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Parity
{
    namespace Detail
    {
        struct ActionRegistryState
        {
            using Group = std::vector<std::shared_ptr<ActionRecord>>;
            using Groups = std::unordered_map<std::uint64_t, Group>;

            Groups groups;
            std::unordered_map<std::string_view, std::weak_ptr<ActionRecord>> index;
            std::shared_ptr<ActionAuthority> authority;
            std::shared_ptr<ActionAudit> audit;
            std::uint64_t nextScope = 1;
            std::uint64_t nextIncarnation = 1;
            std::uint64_t catalogRevision = 1;
            bool closed = false;

            void Bind(ActionRecord& record) const
            {
                if (authority)
                {
                    record.audit =
                        std::make_shared<const ActionAuditTag>(audit, authority, record.Id());
                    record.authority = authority;
                }
            }

            void AdvanceCatalog() noexcept
            {
                if (catalogRevision != 0)
                {
                    // Zero disables discovery after exhaustion so an old cursor cannot become valid
                    // again.
                    ++catalogRevision;
                }
            }
        };
    } // namespace Detail

    ActionScope::ActionScope(std::weak_ptr<Detail::ActionRegistryState> state, std::uint64_t scope,
                             std::thread::id owner) noexcept
        : state_(std::move(state)), scope_(scope), owner_(owner)
    {
    }

    ActionScope::~ActionScope()
    {
        (void)Close();
    }

    Result<void> ActionScope::Close()
    {
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        if (!owner)
        {
            return Result<void>::Failure({ErrorCode::Conflict, "Wrong thread", {}});
        }
        const auto state = state_.lock();
        state_.reset();
        if (!state || state->closed)
        {
            return Result<void>::Success();
        }
        // Detach the vector. All records stay alive until the ID index is stable again.
        const auto group = state->groups.extract(scope_);
        if (group)
        {
            bool catalogChanged = false;
            for (const auto& record : group.mapped())
            {
                catalogChanged |= record->Metadata() != nullptr;
                record->active = false;
                state->index.erase(record->Id().Text());
            }
            if (catalogChanged)
            {
                state->AdvanceCatalog();
            }
        }
        return Result<void>::Success();
    }

    Result<void> ActionScope::Unregister(const ActionId& id)
    {
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        if (!owner)
        {
            return Result<void>::Failure({ErrorCode::Conflict, {}, {}});
        }
        if (id.Text().empty())
        {
            return Result<void>::Failure({ErrorCode::InvalidArguments, {}, {}});
        }
        const auto state = state_.lock();
        if (!state || state->closed)
        {
            return Result<void>::Failure({ErrorCode::Unavailable, {}, {}});
        }
        const auto group = state->groups.find(scope_);
        PARITY_ASSERT(group != state->groups.end());
        auto& records = group->second;
        const auto target = std::find_if(records.begin(), records.end(),
                                         [&](const auto& record)
                                         {
                                             return record->Id() == id;
                                         });
        if (target == records.end())
        {
            return Result<void>::Failure({ErrorCode::NotFound, {}, {}});
        }
        const auto retired = std::move(*target);
        retired->active = false;
        state->index.erase(retired->Id().Text());
        records.erase(target);
        if (retired->Metadata())
        {
            state->AdvanceCatalog();
        }
        // The retired record releases its captures after the scope list and index agree.
        return Result<void>::Success();
    }

    std::optional<ErrorCode>
    ActionScope::Add(const std::shared_ptr<Detail::ActionRegistryState>& state, std::uint64_t scope,
                     const std::shared_ptr<Detail::ActionRecord>& record)
    {
        if (state->closed || state->nextIncarnation == 0)
        {
            return ErrorCode::Unavailable;
        }
        const auto group = state->groups.find(scope);
        if (group == state->groups.end())
        {
            return ErrorCode::Unavailable;
        }
        state->Bind(*record);
        const auto [position, inserted] = state->index.try_emplace(record->Id().Text(), record);
        if (!inserted)
        {
            return ErrorCode::Conflict;
        }
        try
        {
            group->second.push_back(record);
        }
        catch (...)
        {
            state->index.erase(position);
            throw;
        }
        record->incarnation = state->nextIncarnation++;
        if (record->Metadata())
        {
            state->AdvanceCatalog();
        }
        return std::nullopt;
    }

    std::optional<ErrorCode>
    ActionScope::Replace(const std::shared_ptr<Detail::ActionRegistryState>& state,
                         std::uint64_t scope, const std::shared_ptr<Detail::ActionRecord>& record)
    {
        const auto group = state->groups.find(scope);
        if (state->closed || group == state->groups.end() || state->nextIncarnation == 0)
        {
            return ErrorCode::Unavailable;
        }
        auto& records = group->second;
        const auto target = std::find_if(records.begin(), records.end(),
                                         [&](const auto& item)
                                         {
                                             return item->Id() == record->Id();
                                         });
        if (target == records.end() || !(*target)->Metadata())
        {
            return ErrorCode::NotFound;
        }
        if ((*target)->signature != record->signature)
        {
            return ErrorCode::InvalidArguments;
        }
        const auto& previous = *(*target)->Metadata();
        const auto& next = *record->Metadata();
        if (next.schemaRevision < previous.schemaRevision ||
            (next.schemaRevision == previous.schemaRevision &&
             !Detail::SameActionSchema(previous, next)))
        {
            return ErrorCode::Conflict;
        }

        state->Bind(*record);
        // Reinsert the existing hash node at its original load. Its key must borrow from the new
        // record before the retired record can release the old ID string and user captures.
        auto node = state->index.extract((*target)->Id().Text());
        PARITY_ASSERT(!node.empty());
        node.key() = record->Id().Text();
        node.mapped() = record;
        [[maybe_unused]] const auto inserted = state->index.insert(std::move(node));
        PARITY_ASSERT(inserted.inserted);
        const auto retired = std::move(*target);
        record->incarnation = state->nextIncarnation++;
        *target = record;
        retired->active = false;
        state->AdvanceCatalog();
        return std::nullopt;
    }

    ActionRegistry::ActionRegistry()
        : owner_(std::this_thread::get_id()),
          state_(std::make_shared<Detail::ActionRegistryState>())
    {
    }

    ActionRegistry::ActionRegistry(ActionPolicy policy) : ActionRegistry()
    {
        state_->authority =
            std::shared_ptr<ActionAuthority>(new ActionAuthority(std::move(policy)));
        state_->audit = std::shared_ptr<ActionAudit>(new ActionAudit);
    }

    ActionAuthority* ActionRegistry::Authority() noexcept
    {
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        return owner && state_ ? state_->authority.get() : nullptr;
    }

    const ActionAudit* ActionRegistry::Audit() const noexcept
    {
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        return owner && state_ ? state_->audit.get() : nullptr;
    }

    Result<NamedActionRef> ActionRegistry::FindNamed(const ActionId& id) const
    {
        using Lookup = Result<NamedActionRef>;
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        if (!owner)
        {
            return Lookup::Failure(Error::Builtin(ErrorCode::Conflict, ErrorReason::WrongThread));
        }
        if (!state_ || !state_->authority)
        {
            return Lookup::Failure({ErrorCode::PermissionDenied,
                                    "Named dispatch requires policy",
                                    {},
                                    "action_denied"});
        }
        const auto found = state_->index.find(id.Text());
        const auto record = found != state_->index.end() ? found->second.lock() : nullptr;
        if (!record || !record->active || !record->Metadata())
        {
            return Lookup::Failure(Error::Builtin(ErrorCode::NotFound));
        }
        return Lookup::Success(NamedActionRef(record, owner_));
    }

    Result<ResolvedNamedAction>
    ActionRegistry::FindNamedForCaller(const ActionId& id, const ActionPrincipal& principal) const
    {
        using Lookup = Result<ResolvedNamedAction>;
        auto named = FindNamed(id);
        if (!named)
        {
            return Lookup::Failure(named.GetError());
        }
        const auto record = named->record_.lock();
        const auto& descriptor = *record->Metadata();
        if (!record->authority->Allows(principal, descriptor.risk))
        {
            return Lookup::Failure(Error::Builtin(ErrorCode::PermissionDenied));
        }
        return Detail::GuardResult(
            [&]
            {
                return Lookup::Success(
                    ResolvedNamedAction{std::move(named).TakeValue(), descriptor});
            });
    }

    ActionRegistry::~ActionRegistry()
    {
        PARITY_ASSERT(std::this_thread::get_id() == owner_);
        const auto state = std::move(state_);
        state->closed = true;
        for (const auto& group : state->groups)
        {
            for (const auto& record : group.second)
            {
                record->active = false;
            }
        }
        state->index.clear();
        // Destroy each detached group after extraction completes. Closed scopes cannot access
        // the group table during reentrant capture destruction.
        while (!state->groups.empty())
        {
            (void)state->groups.extract(state->groups.begin());
        }
    }

    Result<ActionScope> ActionRegistry::CreateScope()
    {
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        if (!owner)
        {
            return Result<ActionScope>::Failure({ErrorCode::Conflict, "Wrong thread", {}});
        }
        if (!state_)
        {
            return Result<ActionScope>::Failure({ErrorCode::Unavailable, "Registry closed", {}});
        }
        if (state_->nextScope == 0)
        {
            return Result<ActionScope>::Failure({ErrorCode::Unavailable, "Scope limit", {}});
        }
        try
        {
            const auto id = state_->nextScope;
            state_->groups.try_emplace(id);
            ++state_->nextScope;
            return Result<ActionScope>::Success(ActionScope(state_, id, owner_));
        }
        catch (const std::bad_alloc&)
        {
            return Result<ActionScope>::Failure({ErrorCode::Unavailable, {}, {}});
        }
    }

    std::uint64_t ActionRegistry::CatalogRevision() const noexcept
    {
        const auto owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        return owner && state_ ? state_->catalogRevision : 0;
    }

    bool ActionRegistry::IsDiscoverable(const ActionId& id, const InvocationContext& context,
                                        bool evaluateAvailability) const
    {
        const auto found = FindNamed(id);
        if (!found)
        {
            return false;
        }
        const auto record = found->record_.lock();
        const auto& authority = record->authority;
        const auto risk = record->Metadata()->risk;
        if (!authority || !authority->Allows(context.principal, risk))
        {
            return false;
        }
        if (!evaluateAvailability)
        {
            return true;
        }
        return Detail::ActionRecord::CheckAvailability(record, context) && record->active &&
               authority->Allows(context.principal, risk);
    }

    Result<ActionQueryPage>
    ActionRegistry::Query(const ActionQuery& query,
                          const std::optional<ActionQueryCursor>& cursor) const
    {
        using Page = Result<ActionQueryPage>;
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        if (!owner)
        {
            return Page::Failure({ErrorCode::Conflict, {}, {}});
        }
        if (!state_ || state_->catalogRevision == 0)
        {
            return Page::Failure({ErrorCode::Unavailable, {}, {}});
        }
        if (query.limit == 0 || query.limit > ActionQuery::MaximumLimit ||
            query.idPrefix.size() > ActionId::MaxLength ||
            (query.risk && !Detail::ActionRecord::IsDeclaredRisk(*query.risk)))
        {
            return Page::Failure({ErrorCode::InvalidArguments, {}, {}});
        }
        if (cursor)
        {
            if (cursor->state_.lock() != state_ || cursor->last_.Text().empty() ||
                cursor->idPrefix_ != query.idPrefix || cursor->risk_ != query.risk)
            {
                return Page::Failure({ErrorCode::InvalidArguments, {}, {}});
            }
            if (cursor->revision_ != state_->catalogRevision)
            {
                return Page::Failure({ErrorCode::Conflict, {}, {}});
            }
        }

        const auto byId = [](const ActionDescriptor* left, const ActionDescriptor* right)
        {
            return left->id.Text() < right->id.Text();
        };
        // There is no user code during the scan. The owner-thread scope groups keep all indexed
        // records alive, so the heap can borrow descriptors until the page copies are complete.
        std::array<const ActionDescriptor*, ActionQuery::MaximumLimit> selected;
        auto end = selected.begin();
        const auto limit = selected.begin() + static_cast<std::ptrdiff_t>(query.limit);
        std::size_t remainingMatches = 0;
        ActionQueryPage page;
        page.catalogRevision = state_->catalogRevision;
        for (const auto& [id, reference] : state_->index)
        {
            if (!id.starts_with(query.idPrefix))
            {
                continue;
            }
            const auto record = reference.lock();
            PARITY_ASSERT(record && record->active);
            const auto* descriptor = record->Metadata();
            if (!descriptor || (query.risk && descriptor->risk != *query.risk))
            {
                continue;
            }
            ++page.totalMatches;
            if (cursor && id <= cursor->last_.Text())
            {
                continue;
            }
            ++remainingMatches;
            if (end != limit)
            {
                *end++ = descriptor;
                std::push_heap(selected.begin(), end, byId);
            }
            else if (byId(descriptor, selected.front()))
            {
                std::pop_heap(selected.begin(), end, byId);
                *(end - 1) = descriptor;
                std::push_heap(selected.begin(), end, byId);
            }
        }
        std::sort_heap(selected.begin(), end, byId);
        try
        {
            page.actions.reserve(static_cast<std::size_t>(end - selected.begin()));
            for (auto row = selected.begin(); row != end; ++row)
            {
                page.actions.push_back(**row);
            }
            if (remainingMatches > page.actions.size())
            {
                page.next =
                    ActionQueryCursor(state_, page.catalogRevision, query, page.actions.back().id);
            }
            return Page::Success(std::move(page));
        }
        catch (const std::bad_alloc&)
        {
            return Page::Failure({ErrorCode::Unavailable, {}, {}});
        }
    }

    Result<std::shared_ptr<Detail::ActionRecord>>
    ActionRegistry::FindRecord(const ActionId& id, std::type_index signature) const
    {
        using Lookup = Result<std::shared_ptr<Detail::ActionRecord>>;
        const bool owner = std::this_thread::get_id() == owner_;
        PARITY_ASSERT(owner);
        if (!owner)
        {
            return Lookup::Failure({ErrorCode::Conflict, "Wrong thread", {}});
        }
        if (!state_)
        {
            return Lookup::Failure({ErrorCode::Unavailable, "Registry closed", {}});
        }
        const auto found = state_->index.find(id.Text());
        if (found == state_->index.end())
        {
            return Lookup::Failure({ErrorCode::NotFound, "Unknown action", {}});
        }
        auto record = found->second.lock();
        // The owning group is still live on this thread while its ID is indexed.
        PARITY_ASSERT(record && record->active);
        if (record->signature != signature)
        {
            return Lookup::Failure({ErrorCode::InvalidArguments, "Wrong signature", {}});
        }
        return Lookup::Success(std::move(record));
    }
} // namespace Parity
