#ifndef PARITY_CORE_TYPE_INFO_H
#define PARITY_CORE_TYPE_INFO_H

#include <string>
#include <string_view>

namespace Parity
{
    class TypeInfo final
    {
    public:
        TypeInfo(const TypeInfo&) = delete;
        TypeInfo& operator=(const TypeInfo&) = delete;

        [[nodiscard]] std::string_view GetId() const noexcept
        {
            return id_;
        }
        [[nodiscard]] const TypeInfo* GetBase() const noexcept
        {
            return base_;
        }

        [[nodiscard]] bool IsA(const TypeInfo& other) const noexcept
        {
            for (auto* type = this; type != nullptr; type = type->GetBase())
            {
                if (type == &other)
                {
                    return true;
                }
            }
            return false;
        }

    private:
        friend class TypeRegistry;

        TypeInfo(std::string_view id, const TypeInfo* base) : id_(id), base_(base)
        {
        }

        const std::string id_;
        const TypeInfo* const base_;
    };
} // namespace Parity

#endif
