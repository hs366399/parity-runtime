#include <Parity/Core/ObjectRegistry.h>

#if !defined(NDEBUG)
#include <Parity/Core/Log.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <string_view>
#endif

#include <new>
#include <stdexcept>

namespace Parity
{
    ObjectRegistry::~ObjectRegistry() noexcept
    {
#if !defined(NDEBUG)
        identity_.Expire();
        const auto occupied = std::count_if(slots_.begin(), slots_.end(),
                                            [](const Slot& slot)
                                            {
                                                return slot.type != nullptr;
                                            });
        if (occupied == 0)
        {
            return;
        }

        constexpr std::string_view prefix = "ObjectRegistry teardown with occupied slots: ";
        std::array<char, prefix.size() + std::numeric_limits<std::size_t>::digits10 + 1> message{};
        std::copy(prefix.begin(), prefix.end(), message.begin());
        const auto end =
            std::to_chars(message.data() + prefix.size(), message.data() + message.size(),
                          static_cast<std::size_t>(occupied))
                .ptr;
        PR_LOG_WARN(std::string_view(message.data(), end));
#endif
    }

    Result<std::unique_ptr<ObjectRegistry>> ObjectRegistry::Create(std::size_t initialCapacity)
    {
        if (initialCapacity > ObjectHandle::InvalidIndex)
        {
            return Result<std::unique_ptr<ObjectRegistry>>::Failure(
                {ErrorCode::InvalidArguments,
                 "Initial capacity exceeds the handle index limit",
                 {}});
        }

        try
        {
            return Result<std::unique_ptr<ObjectRegistry>>::Success(
                std::unique_ptr<ObjectRegistry>(new ObjectRegistry(initialCapacity)));
        }
        catch (const std::length_error&)
        {
            return Result<std::unique_ptr<ObjectRegistry>>::Failure(
                Error::Builtin(ErrorCode::InvalidArguments, ErrorReason::InitialCapacityExceeded));
        }
        catch (const std::bad_alloc&)
        {
            return Result<std::unique_ptr<ObjectRegistry>>::Failure(
                Error::Builtin(ErrorCode::Unavailable, ErrorReason::OutOfMemory));
        }
    }

    ObjectHandle ObjectRegistry::RegisterAddress(void* address, const std::type_info& type) noexcept
    {
        if (freeHead_ != ObjectHandle::InvalidIndex)
        {
            const auto index = freeHead_;
            auto& slot = slots_[index];
            freeHead_ = slot.nextFree;
            slot.address = address;
            slot.type = &type;
            slot.nextFree = ObjectHandle::InvalidIndex;
            return {index, slot.generation};
        }

        if (slots_.size() >= ObjectHandle::InvalidIndex || slots_.size() == slots_.max_size())
        {
            return {};
        }

        const auto index = static_cast<std::uint32_t>(slots_.size());
        try
        {
            slots_.emplace_back(address, &type);
        }
        catch (const std::bad_alloc&)
        {
            return {};
        }

        return {index, slots_.back().generation};
    }

    void* ObjectRegistry::ResolveAddress(ObjectHandle handle,
                                         const std::type_info& type) const noexcept
    {
        if (!IsLive(handle))
        {
            return nullptr;
        }

        const auto& slot = slots_[handle.index];
        return *slot.type == type ? slot.address : nullptr;
    }

    bool ObjectRegistry::UnregisterAddress(ObjectHandle handle) noexcept
    {
        if (!IsLive(handle))
        {
            return false;
        }

        ReleaseSlot(handle.index);
        return true;
    }

    void ObjectRegistry::ReleaseSlot(std::uint32_t index) noexcept
    {
        auto& slot = slots_[index];
        PARITY_ASSERT(slot.type && "ReleaseSlot requires an occupied slot");
        slot.address = nullptr;
        slot.type = nullptr;
        if (slot.generation != UINT32_MAX)
        {
            ++slot.generation;
            slot.nextFree = freeHead_;
            freeHead_ = index;
        }
    }

    bool ObjectRegistry::IsLive(ObjectHandle handle) const noexcept
    {
        return handle.IsValid() && handle.index < slots_.size() && slots_[handle.index].address &&
               slots_[handle.index].generation == handle.generation;
    }
} // namespace Parity
