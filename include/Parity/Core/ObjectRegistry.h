#ifndef PARITY_CORE_OBJECT_REGISTRY_H
#define PARITY_CORE_OBJECT_REGISTRY_H

#include <Parity/Core/Assert.h>
#include <Parity/Core/Export.h>
#include <Parity/Core/Object.h>
#include <Parity/Core/ObjectHandle.h>
#include <Parity/Core/ObjectRef.h>
#include <Parity/Core/Result.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <thread>
#include <type_traits>
#include <typeinfo>
#include <vector>

namespace Parity
{
    namespace Testing
    {
        struct ObjectRegistryTestAccess;
        struct ObjectRegistryStressAccess;
    } // namespace Testing

    namespace Detail
    {
        template <typename T>
        concept RegistryObject = std::is_object_v<T> && !std::is_const_v<T> &&
                                 !std::is_volatile_v<T> && requires { sizeof(T); };
    } // namespace Detail

    // This registry borrows objects. Release each borrowed slot before moving or destroying its
    // object. The thread that constructs the registry owns its lifetime and all slot operations.
    class ObjectRegistry
    {
    public:
        static constexpr std::size_t DefaultInitialCapacity = 1024;

        ObjectRegistry() : ObjectRegistry(DefaultInitialCapacity)
        {
        }
        PARITY_CORE_API ~ObjectRegistry() noexcept;
        ObjectRegistry(const ObjectRegistry&) = delete;
        ObjectRegistry& operator=(const ObjectRegistry&) = delete;

        // Use this factory to recover from construction errors. A capacity of zero defers slot
        // allocation.
        [[nodiscard]] static PARITY_CORE_API Result<std::unique_ptr<ObjectRegistry>>
        Create(std::size_t initialCapacity = DefaultInitialCapacity);

        template <Detail::RegistryObject T> [[nodiscard]] Result<ObjectRef<T>> Register(T& object)
        {
            if (!CheckOwnerThread())
            {
                return Result<ObjectRef<T>>::Failure(
                    {ErrorCode::PermissionDenied, "Registry owner thread required", {}});
            }

            auto* address = std::addressof(object);
            const auto handle = [&]
            {
                if constexpr (std::derived_from<T, Object>)
                {
                    return RegisterAddress(static_cast<Object*>(address), typeid(Object));
                }
                else
                {
                    return RegisterAddress(address, typeid(T));
                }
            }();
            if (!handle.IsValid())
            {
                return Result<ObjectRef<T>>::Failure(
                    {ErrorCode::Unavailable, "No registry slot available", {}});
            }

            return Result<ObjectRef<T>>::Success(identity_.MakeRef<T>(handle));
        }

        template <Detail::RegistryObject T>
        [[nodiscard]] T* Resolve(const ObjectRef<T>& ref) const noexcept
        {
            return ResolveAs<T>(ref);
        }

        // The returned pointer is borrowed for use on the owner thread while the slot is live.
        template <Detail::RegistryObject T, typename U>
        [[nodiscard]] T* ResolveAs(const ObjectRef<U>& ref) const noexcept
        {
            if (!CheckOwnerThread() || !identity_.Owns(ref))
            {
                return nullptr;
            }

            if constexpr (std::derived_from<T, Object>)
            {
                auto* object =
                    static_cast<Object*>(ResolveAddress(ref.GetHandle(), typeid(Object)));
                return dynamic_cast<T*>(object);
            }
            else
            {
                return static_cast<T*>(ResolveAddress(ref.GetHandle(), typeid(T)));
            }
        }

        template <typename T> [[nodiscard]] bool Unregister(const ObjectRef<T>& ref) noexcept
        {
            return CheckOwnerThread() && identity_.Owns(ref) && UnregisterAddress(ref.GetHandle());
        }

    private:
        friend class ObjectManager;
        friend struct Testing::ObjectRegistryTestAccess;
        friend struct Testing::ObjectRegistryStressAccess;

        struct Slot
        {
            void* address = nullptr;
            // A manager can hide a pending slot's address while holding its type until release.
            const std::type_info* type = nullptr;
            std::uint32_t generation = 1;
            std::uint32_t nextFree = ObjectHandle::InvalidIndex;
        };

        explicit ObjectRegistry(std::size_t initialCapacity)
        {
            slots_.reserve(initialCapacity);
        }

        [[nodiscard]] bool CheckOwnerThread() const noexcept
        {
            const bool isOwnerThread = std::this_thread::get_id() == ownerThread_;
            PARITY_ASSERT(isOwnerThread && "ObjectRegistry requires its owner thread");
            return isOwnerThread;
        }

        [[nodiscard]] PARITY_CORE_API ObjectHandle
        RegisterAddress(void* address, const std::type_info& type) noexcept;
        [[nodiscard]] PARITY_CORE_API void*
        ResolveAddress(ObjectHandle handle, const std::type_info& type) const noexcept;
        [[nodiscard]] PARITY_CORE_API bool UnregisterAddress(ObjectHandle handle) noexcept;
        [[nodiscard]] bool IsLive(ObjectHandle handle) const noexcept;
        void ReleaseSlot(std::uint32_t index) noexcept;

        const std::thread::id ownerThread_ = std::this_thread::get_id();
        std::vector<Slot> slots_;
        std::uint32_t freeHead_ = ObjectHandle::InvalidIndex;
        Detail::ObjectRegistryIdentity identity_;
    };
} // namespace Parity

#endif
