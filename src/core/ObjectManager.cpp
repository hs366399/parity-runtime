#include <Parity/Core/Assert.h>
#include <Parity/Core/ObjectManager.h>

#include <cstddef>

namespace Parity
{
    ObjectManager::ObjectManager(TypeRegistry& types) : types_(types)
    {
    }

    ObjectManager::~ObjectManager() noexcept
    {
        (void)registry_.CheckOwnerThread();
        PARITY_ASSERT(!dispatching_ && !mutating_ && "ObjectManager must outlive its callbacks");
        while (firstRoot_ != NoIndex)
        {
            QueueSubtree(firstRoot_);
        }
        DrainPending();
    }

    std::optional<Error> ObjectManager::MutationError() const
    {
        if (!registry_.CheckOwnerThread())
        {
            return Error{ErrorCode::PermissionDenied, "Object manager owner thread required", {}};
        }
        if (mutating_)
        {
            return Error{ErrorCode::Conflict, "Object manager mutation is already in progress", {}};
        }
        return std::nullopt;
    }

    Result<ObjectHandle> ObjectManager::Adopt(std::unique_ptr<Object> object, Index owner)
    {
        const auto registered = registry_.Register(*object);
        const auto* ref = registered.TryValue();
        if (!ref)
        {
            return Result<ObjectHandle>::Failure(*registered.TryError());
        }

        struct PendingSlot
        {
            ObjectRegistry& registry;
            const ObjectRef<Object>& ref;
            bool committed = false;

            ~PendingSlot()
            {
                if (!committed)
                {
                    (void)registry.Unregister(ref);
                }
            }
        } pending{registry_, *ref};

        const auto handle = ref->GetHandle();
        if (handle.index >= entries_.size())
        {
            if (handle.index >= entries_.max_size())
            {
                return Result<ObjectHandle>::Failure(
                    {ErrorCode::Unavailable, "Ownership capacity exceeded", {}});
            }
            // An exhausted provisional slot can be retired before its ownership record was
            // allocated.
            entries_.resize(static_cast<std::size_t>(handle.index) + 1);
        }
        const auto initialized = object->OnInitialize();
        if (!initialized.HasValue())
        {
            return Result<ObjectHandle>::Failure(*initialized.TryError());
        }

        entries_[handle.index].object = std::move(object);
        Link(handle.index, owner);
        pending.committed = true;
        entries_[handle.index].object->OnCreated();
        return Result<ObjectHandle>::Success(handle);
    }

    ObjectRef<Object> ObjectManager::OwnerAt(Index index) const noexcept
    {
        if (index == NoIndex)
        {
            return {};
        }
        const auto owner = entries_[index].parent;
        if (owner == NoIndex)
        {
            return {};
        }
        return registry_.identity_.MakeRef<Object>({owner, registry_.slots_[owner].generation});
    }

    Result<void> ObjectManager::ChangeOwner(Index index, std::optional<Index> owner)
    {
        if (auto error = MutationError())
        {
            return Result<void>::Failure(std::move(*error));
        }
        if (index == NoIndex || owner == NoIndex)
        {
            return Result<void>::Failure(
                {ErrorCode::NotFound, "Object or owner is not active", {}});
        }
        const auto newOwner = owner.value_or(NoIndex);
        if (entries_[index].parent == newOwner)
        {
            return Result<void>::Success();
        }
        for (auto ancestor = newOwner; ancestor != NoIndex; ancestor = entries_[ancestor].parent)
        {
            if (ancestor == index)
            {
                return Result<void>::Failure({ErrorCode::Conflict, "Ownership cycle", {}});
            }
        }

        Unlink(index);
        Link(index, newOwner);
        return Result<void>::Success();
    }

    void ObjectManager::Link(Index index, Index owner) noexcept
    {
        auto& first = owner == NoIndex ? firstRoot_ : entries_[owner].firstChild;
        auto& entry = entries_[index];
        entry.parent = owner;
        entry.previousSibling = NoIndex;
        entry.nextSibling = first;
        if (first != NoIndex)
        {
            entries_[first].previousSibling = index;
        }
        first = index;
    }

    void ObjectManager::Unlink(Index index) noexcept
    {
        const auto& entry = entries_[index];
        auto& first = entry.parent == NoIndex ? firstRoot_ : entries_[entry.parent].firstChild;
        if (entry.previousSibling == NoIndex)
        {
            first = entry.nextSibling;
        }
        else
        {
            entries_[entry.previousSibling].nextSibling = entry.nextSibling;
        }
        if (entry.nextSibling != NoIndex)
        {
            entries_[entry.nextSibling].previousSibling = entry.previousSibling;
        }
    }

    std::uint64_t ObjectManager::DestructionRevision() const noexcept
    {
        return IsOwnerThread() ? destructionRevision_ : UINT64_MAX;
    }

    Result<void> ObjectManager::RequestDestroyHandle(ObjectHandle handle)
    {
        if (auto error = MutationError())
        {
            return Result<void>::Failure(std::move(*error));
        }
        if (!handle.IsValid() || handle.index >= registry_.slots_.size())
        {
            return Result<void>::Failure({ErrorCode::NotFound, "Object is not managed", {}});
        }
        const auto& slot = registry_.slots_[handle.index];
        if (slot.generation != handle.generation || !slot.type)
        {
            return Result<void>::Failure({ErrorCode::NotFound, "Object is not managed", {}});
        }
        if (slot.address)
        {
            if (destructionRevision_ != UINT64_MAX)
            {
                ++destructionRevision_;
            }
            QueueSubtree(handle.index);
        }
        return Result<void>::Success();
    }

    Result<void> ObjectManager::FlushPendingDestruction()
    {
        if (auto error = MutationError())
        {
            return Result<void>::Failure(std::move(*error));
        }
        if (dispatching_)
        {
            return Result<void>::Failure({ErrorCode::Conflict, "Cannot flush during dispatch", {}});
        }
        DrainPending();
        return Result<void>::Success();
    }

    void ObjectManager::FinishDispatch() noexcept
    {
        dispatching_ = false;
        DrainPending();
    }

    void ObjectManager::QueueSubtree(Index root) noexcept
    {
        Unlink(root);
        auto& entry = entries_[root];
        entry.parent = NoIndex;
        entry.previousSibling = NoIndex;
        entry.nextSibling = NoIndex;

        // Keep each slot occupied until release. A null address makes lookup fail immediately.
        auto index = root;
        while (true)
        {
            registry_.slots_[index].address = nullptr;
            if (const auto child = entries_[index].firstChild; child != NoIndex)
            {
                index = child;
                continue;
            }
            while (index != root && entries_[index].nextSibling == NoIndex)
            {
                index = entries_[index].parent;
            }
            if (index == root)
            {
                break;
            }
            index = entries_[index].nextSibling;
        }

        if (lastPending_ == NoIndex)
        {
            firstPending_ = root;
        }
        else
        {
            entries_[lastPending_].nextSibling = root;
        }
        lastPending_ = root;
    }

    void ObjectManager::DrainPending() noexcept
    {
        const MutationGuard guard(mutating_);
        while (firstPending_ != NoIndex)
        {
            const auto root = firstPending_;
            firstPending_ = entries_[root].nextSibling;
            if (firstPending_ == NoIndex)
            {
                lastPending_ = NoIndex;
            }
            DestroySubtree(root);
        }
    }

    void ObjectManager::DestroySubtree(Index index) noexcept
    {
        while (index != NoIndex)
        {
            auto& entry = entries_[index];
            if (entry.firstChild != NoIndex)
            {
                index = entry.firstChild;
                continue;
            }

            const auto parent = entry.parent;
            if (parent != NoIndex)
            {
                Unlink(index);
            }
            auto object = std::move(entry.object);
            entry = {};
            registry_.ReleaseSlot(index);
            object->OnDestroy();
            object.reset();
            index = parent;
        }
    }
} // namespace Parity
