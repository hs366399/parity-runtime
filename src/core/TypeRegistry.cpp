#include <Parity/Core/Detail/TypeKey.h>
#include <Parity/Core/TypeRegistry.h>

#include <new>
#include <stdexcept>
#include <utility>

namespace Parity
{
    Result<const TypeInfo*> TypeRegistry::RegisterType(std::string_view id, std::type_index type,
                                                       std::type_index base)
    {
        if (!CheckOwnerThread())
        {
            return Result<const TypeInfo*>::Failure(
                {ErrorCode::PermissionDenied, "Type registry owner thread required", {}});
        }
        if (!Detail::IsQualifiedTypeId(id))
        {
            return Result<const TypeInfo*>::Failure(
                {ErrorCode::InvalidArguments, "A qualified type ID is required", {}});
        }
        if (FindId(id) || FindNative(type))
        {
            return Result<const TypeInfo*>::Failure(
                {ErrorCode::Conflict, "Type ID or native type is already registered", {}});
        }
        const auto* baseInfo = FindNative(base);
        if (!baseInfo)
        {
            return Result<const TypeInfo*>::Failure(
                {ErrorCode::NotFound, "The managed base type must be registered first", {}});
        }

        try
        {
            auto descriptor = std::unique_ptr<const TypeInfo>(new TypeInfo(id, baseInfo));
            const auto position = byType_.emplace(type, std::move(descriptor)).first;
            const auto* info = position->second.get();
            try
            {
                byId_.emplace(info->GetId(), info);
            }
            catch (...)
            {
                byType_.erase(position);
                throw;
            }
            return Result<const TypeInfo*>::Success(info);
        }
        catch (const std::bad_alloc&)
        {
            return Result<const TypeInfo*>::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::TypeAllocationFailed));
        }
        catch (const std::length_error&)
        {
            return Result<const TypeInfo*>::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::TypeCapacityExceeded));
        }
    }

    const TypeInfo* TypeRegistry::Find(std::string_view id) const noexcept
    {
        return CheckOwnerThread() ? FindId(id) : nullptr;
    }

    const TypeInfo* TypeRegistry::Find(const Object& object) const noexcept
    {
        return CheckOwnerThread() ? FindNative(typeid(object)) : nullptr;
    }

    const TypeInfo* TypeRegistry::FindNative(std::type_index type) const noexcept
    {
        if (type == typeid(Object))
        {
            return &root_;
        }
        const auto position = byType_.find(type);
        return position == byType_.end() ? nullptr : position->second.get();
    }

    const TypeInfo* TypeRegistry::FindId(std::string_view id) const noexcept
    {
        if (id == root_.GetId())
        {
            return &root_;
        }
        const auto position = byId_.find(id);
        return position == byId_.end() ? nullptr : position->second;
    }
} // namespace Parity
