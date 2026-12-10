#ifndef PARITY_CORE_OBJECT_REF_H
#define PARITY_CORE_OBJECT_REF_H

#include <Parity/Core/ObjectHandle.h>

#include <memory>
#include <utility>

namespace Parity
{
    namespace Detail
    {
        struct ObjectRegistryLifetime;
        class ObjectRegistryIdentity;
    } // namespace Detail

    template <typename T> class ObjectRef
    {
    public:
        ObjectRef() noexcept = default;
        ObjectRef(const ObjectRef&) noexcept = default;
        ObjectRef& operator=(const ObjectRef&) noexcept = default;

        [[nodiscard]] ObjectHandle GetHandle() const noexcept
        {
            return handle_;
        }
        [[nodiscard]] bool IsNull() const noexcept
        {
            return !handle_.IsValid();
        }

        // Registry lifetime is independent of slot liveness and the type stored in the slot.
        [[nodiscard]] bool HasLiveRegistry() const noexcept
        {
            return !registry_.expired();
        }

        [[nodiscard]] bool operator==(const ObjectRef& other) const noexcept
        {
            return handle_ == other.handle_ && !registry_.owner_before(other.registry_) &&
                   !other.registry_.owner_before(registry_);
        }

    private:
        friend class Detail::ObjectRegistryIdentity;

        ObjectRef(ObjectHandle handle,
                  std::weak_ptr<const Detail::ObjectRegistryLifetime> registry) noexcept
            : handle_(handle), registry_(std::move(registry))
        {
        }

        ObjectHandle handle_;
        std::weak_ptr<const Detail::ObjectRegistryLifetime> registry_;
    };

    namespace Detail
    {
        struct ObjectRegistryLifetime
        {
        };

        // Owned by the issuing registry. Its control block provides identity even after registry
        // shutdown.
        class ObjectRegistryIdentity
        {
        public:
            ObjectRegistryIdentity() = default;
            ObjectRegistryIdentity(const ObjectRegistryIdentity&) = delete;
            ObjectRegistryIdentity& operator=(const ObjectRegistryIdentity&) = delete;

            void Expire() noexcept
            {
                lifetime_.reset();
            }

            template <typename T>
            [[nodiscard]] ObjectRef<T> MakeRef(ObjectHandle handle) const noexcept
            {
                if (!handle.IsValid())
                {
                    return {};
                }
                return ObjectRef<T>(handle, lifetime_);
            }

            template <typename T> [[nodiscard]] bool Owns(const ObjectRef<T>& ref) const noexcept
            {
                return !lifetime_.owner_before(ref.registry_) &&
                       !ref.registry_.owner_before(lifetime_);
            }

        private:
            std::shared_ptr<const ObjectRegistryLifetime> lifetime_ =
                std::make_shared<const ObjectRegistryLifetime>();
        };
    } // namespace Detail
} // namespace Parity

#endif
