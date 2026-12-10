#ifndef PARITY_CORE_OBJECT_MANAGER_H
#define PARITY_CORE_OBJECT_MANAGER_H

#include <Parity/Core/Export.h>
#include <Parity/Core/Object.h>
#include <Parity/Core/ObjectHandle.h>
#include <Parity/Core/ObjectRef.h>
#include <Parity/Core/ObjectRegistry.h>
#include <Parity/Core/Result.h>
#include <Parity/Core/TypeRegistry.h>

#include <concepts>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace Parity
{
    namespace Detail
    {
        template <typename T>
        concept ManagedObject = RegistryObject<T> && std::derived_from<T, Object>;
    } // namespace Detail

    // Owns registered objects on the constructing thread. The application must keep its
    // TypeRegistry alive on that same thread for the manager's lifetime.
    class ObjectManager final
    {
    public:
        explicit PARITY_CORE_API ObjectManager(TypeRegistry& types);
        PARITY_CORE_API ~ObjectManager() noexcept;

        ObjectManager(const ObjectManager&) = delete;
        ObjectManager& operator=(const ObjectManager&) = delete;

        [[nodiscard]] bool IsOwnerThread() const noexcept
        {
            return std::this_thread::get_id() == registry_.ownerThread_;
        }

        template <Detail::ManagedObject T, typename... Args>
            requires std::constructible_from<T, Args...>
        [[nodiscard]] Result<ObjectRef<T>> CreateRoot(Args&&... args)
        {
            return CreateAt<T>(std::nullopt, std::forward<Args>(args)...);
        }

        template <Detail::ManagedObject T, Detail::ManagedObject Owner, typename... Args>
            requires std::constructible_from<T, Args...>
        [[nodiscard]] Result<ObjectRef<T>> CreateChild(const ObjectRef<Owner>& owner,
                                                       Args&&... args)
        {
            return CreateAt<T>(FindActiveIndex(owner), std::forward<Args>(args)...);
        }

        // Resolved pointers are borrowed and usable on the owner thread while the object is active.
        template <Detail::ManagedObject T>
        [[nodiscard]] T* Resolve(const ObjectRef<T>& ref) const noexcept
        {
            return ResolveAs<T>(ref);
        }

        template <Detail::ManagedObject T, Detail::ManagedObject U>
        [[nodiscard]] T* ResolveAs(const ObjectRef<U>& ref) const noexcept
        {
            auto* object = registry_.ResolveAs<T>(ref);
            // A provisional slot stays private until ownership is linked. Pending destruction
            // hides the slot before its ownership entry changes.
            PARITY_ASSERT(!object || (ref.GetHandle().index < entries_.size() &&
                                      entries_[ref.GetHandle().index].object));
            return object;
        }

        // Returns registry-local type metadata to an owner-thread caller.
        template <Detail::ManagedObject T> [[nodiscard]] const TypeInfo* FindType() const noexcept
        {
            return IsOwnerThread() ? types_.Find<T>() : nullptr;
        }

        // Forms a typed observer only if the active object resolves as T in this manager.
        template <Detail::ManagedObject T, Detail::ManagedObject U>
        [[nodiscard]] ObjectRef<T> RefAs(const ObjectRef<U>& ref) const noexcept
        {
            return IsOwnerThread() && ResolveAs<T>(ref)
                       ? registry_.identity_.MakeRef<T>(ref.GetHandle())
                       : ObjectRef<T>{};
        }

        // Advances when a newly requested subtree becomes pending. UINT64_MAX is a saturation
        // sentinel and cannot establish that liveness remained unchanged.
        [[nodiscard]] PARITY_CORE_API std::uint64_t DestructionRevision() const noexcept;

        // Roots and invalid references have no owner.
        template <Detail::ManagedObject T>
        [[nodiscard]] ObjectRef<Object> GetOwner(const ObjectRef<T>& ref) const noexcept
        {
            return OwnerAt(FindActiveIndex(ref));
        }

        // Changes the unique ownership edge without moving objects or changing their references.
        template <Detail::ManagedObject T, Detail::ManagedObject Owner>
        [[nodiscard]] Result<void> Reparent(const ObjectRef<T>& object,
                                            const ObjectRef<Owner>& owner)
        {
            return ChangeOwner(FindActiveIndex(object), FindActiveIndex(owner));
        }

        template <Detail::ManagedObject T>
        [[nodiscard]] Result<void> DetachToRoot(const ObjectRef<T>& object)
        {
            return ChangeOwner(FindActiveIndex(object), std::nullopt);
        }

        // Immediately hides the subtree. Pending slots are held until the next safe flush.
        template <Detail::ManagedObject T>
        [[nodiscard]] Result<void> RequestDestroy(const ObjectRef<T>& ref)
        {
            return RequestDestroyHandle(registry_.identity_.Owns(ref) ? ref.GetHandle()
                                                                      : ObjectHandle{});
        }

        // An explicit flush is allowed outside dispatch and lifecycle calls.
        [[nodiscard]] PARITY_CORE_API Result<void> FlushPendingDestruction();

        // Invokes the callback synchronously. The manager must outlive the entire call.
        // Only the outermost call flushes on exit, including when a callback fails.
        template <typename Callback>
            requires std::invocable<Callback> &&
                     (std::same_as<std::invoke_result_t<Callback>, void> ||
                      std::same_as<std::invoke_result_t<Callback>, Result<void>>)
        [[nodiscard]] Result<void> RunInDispatch(Callback&& callback)
        {
            if (auto error = MutationError())
            {
                return Result<void>::Failure(std::move(*error));
            }

            const DispatchGuard guard(*this);
            try
            {
                if constexpr (std::same_as<std::invoke_result_t<Callback>, void>)
                {
                    std::invoke(std::forward<Callback>(callback));
                    return Result<void>::Success();
                }
                else
                {
                    return std::invoke(std::forward<Callback>(callback));
                }
            }
            catch (const std::bad_alloc&)
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutOfMemory));
            }
            catch (...)
            {
                return Result<void>::Failure(
                    Error::Builtin(ErrorCode::InternalError, ErrorReason::ObjectDispatchThrew));
            }
        }

    private:
        friend struct Testing::ObjectRegistryTestAccess;

        using Index = std::uint32_t;
        static constexpr Index NoIndex = ObjectHandle::InvalidIndex;

        struct Entry
        {
            std::unique_ptr<Object> object;
            Index parent = NoIndex;
            Index firstChild = NoIndex;
            Index previousSibling = NoIndex;
            Index nextSibling = NoIndex;
        };

        class MutationGuard
        {
        public:
            explicit MutationGuard(bool& busy) noexcept : busy_(busy)
            {
                busy_ = true;
            }
            ~MutationGuard()
            {
                busy_ = false;
            }
            MutationGuard(const MutationGuard&) = delete;
            MutationGuard& operator=(const MutationGuard&) = delete;

        private:
            bool& busy_;
        };

        class DispatchGuard
        {
        public:
            explicit DispatchGuard(ObjectManager& manager) noexcept
                : manager_(manager), outermost_(!std::exchange(manager.dispatching_, true))
            {
            }

            ~DispatchGuard()
            {
                if (outermost_)
                {
                    manager_.FinishDispatch();
                }
            }

            DispatchGuard(const DispatchGuard&) = delete;
            DispatchGuard& operator=(const DispatchGuard&) = delete;

        private:
            ObjectManager& manager_;
            bool outermost_;
        };

        template <typename T, typename... Args>
        [[nodiscard]] Result<ObjectRef<T>> CreateAt(std::optional<Index> owner, Args&&... args)
        {
            if (auto error = MutationError())
            {
                return Result<ObjectRef<T>>::Failure(std::move(*error));
            }
            if (owner == NoIndex)
            {
                return Result<ObjectRef<T>>::Failure(
                    {ErrorCode::NotFound, "Owner is not active", {}});
            }
            if (!types_.Find<T>())
            {
                return Result<ObjectRef<T>>::Failure(
                    {ErrorCode::NotFound, "Type is not registered", {}});
            }

            const MutationGuard guard(mutating_);
            try
            {
                const auto created = Adopt(std::make_unique<T>(std::forward<Args>(args)...),
                                           owner.value_or(NoIndex));
                if (const auto* handle = created.TryValue())
                {
                    return Result<ObjectRef<T>>::Success(registry_.identity_.MakeRef<T>(*handle));
                }
                return Result<ObjectRef<T>>::Failure(*created.TryError());
            }
            catch (const std::bad_alloc&)
            {
                return Result<ObjectRef<T>>::Failure(
                    Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutOfMemory));
            }
            catch (...)
            {
                return Result<ObjectRef<T>>::Failure(
                    Error::Builtin(ErrorCode::InternalError, ErrorReason::ObjectCreationThrew));
            }
        }

        template <Detail::ManagedObject T>
        [[nodiscard]] Index FindActiveIndex(const ObjectRef<T>& ref) const noexcept
        {
            return Resolve(ref) ? ref.GetHandle().index : NoIndex;
        }

        [[nodiscard]] PARITY_CORE_API std::optional<Error> MutationError() const;
        [[nodiscard]] PARITY_CORE_API Result<ObjectHandle> Adopt(std::unique_ptr<Object> object,
                                                                 Index owner);
        [[nodiscard]] PARITY_CORE_API ObjectRef<Object> OwnerAt(Index index) const noexcept;
        [[nodiscard]] PARITY_CORE_API Result<void> ChangeOwner(Index index,
                                                               std::optional<Index> owner);
        [[nodiscard]] PARITY_CORE_API Result<void> RequestDestroyHandle(ObjectHandle handle);
        PARITY_CORE_API void FinishDispatch() noexcept;

        void Link(Index index, Index owner) noexcept;
        void Unlink(Index index) noexcept;
        void QueueSubtree(Index root) noexcept;
        void DrainPending() noexcept;
        void DestroySubtree(Index index) noexcept;

        TypeRegistry& types_;
        ObjectRegistry registry_;
        std::vector<Entry> entries_;
        std::uint64_t destructionRevision_ = 0;
        Index firstRoot_ = NoIndex;
        Index firstPending_ = NoIndex;
        Index lastPending_ = NoIndex;
        bool mutating_ = false;
        bool dispatching_ = false;
    };
} // namespace Parity

#endif
