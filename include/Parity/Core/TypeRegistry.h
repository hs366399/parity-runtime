#ifndef PARITY_CORE_TYPE_REGISTRY_H
#define PARITY_CORE_TYPE_REGISTRY_H

#include <Parity/Core/Assert.h>
#include <Parity/Core/Export.h>
#include <Parity/Core/Object.h>
#include <Parity/Core/Result.h>
#include <Parity/Core/TypeInfo.h>

#include <concepts>
#include <memory>
#include <string_view>
#include <thread>
#include <typeindex>
#include <typeinfo>
#include <unordered_map>

namespace Parity
{
    // Descriptor pointers and their ID views are borrowed for the lifetime of this registry.
    class TypeRegistry final
    {
    public:
        TypeRegistry() = default;
        TypeRegistry(const TypeRegistry&) = delete;
        TypeRegistry& operator=(const TypeRegistry&) = delete;

        template <typename T, typename Base = Object>
            requires std::derived_from<T, Object> && std::derived_from<T, Base> &&
                     std::derived_from<Base, Object> && (!std::same_as<T, Base>)
        [[nodiscard]] Result<const TypeInfo*> Register(std::string_view id)
        {
            return RegisterType(id, typeid(T), typeid(Base));
        }

        template <std::derived_from<Object> T> [[nodiscard]] const TypeInfo* Find() const noexcept
        {
            return CheckOwnerThread() ? FindNative(typeid(T)) : nullptr;
        }

        [[nodiscard]] PARITY_CORE_API const TypeInfo* Find(std::string_view id) const noexcept;
        [[nodiscard]] PARITY_CORE_API const TypeInfo* Find(const Object& object) const noexcept;

    private:
        [[nodiscard]] bool CheckOwnerThread() const noexcept
        {
            const bool isOwnerThread = std::this_thread::get_id() == ownerThread_;
            PARITY_ASSERT(isOwnerThread && "TypeRegistry requires its owner thread");
            return isOwnerThread;
        }

        [[nodiscard]] PARITY_CORE_API Result<const TypeInfo*>
        RegisterType(std::string_view id, std::type_index type, std::type_index base);
        [[nodiscard]] PARITY_CORE_API const TypeInfo*
        FindNative(std::type_index type) const noexcept;
        [[nodiscard]] const TypeInfo* FindId(std::string_view id) const noexcept;

        const std::thread::id ownerThread_ = std::this_thread::get_id();
        const TypeInfo root_{"parity.object", nullptr};
        std::unordered_map<std::type_index, std::unique_ptr<const TypeInfo>> byType_;
        // ID keys borrow from the owned descriptors, so this index is destroyed first.
        std::unordered_map<std::string_view, const TypeInfo*> byId_;
    };
} // namespace Parity

#endif
