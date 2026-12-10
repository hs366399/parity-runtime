#include <Parity/Core/Object.h>

namespace Parity
{
    Object::~Object() = default;

    Result<void> Object::OnInitialize()
    {
        return Result<void>::Success();
    }

    void Object::OnCreated() noexcept
    {
    }

    void Object::OnDestroy() noexcept
    {
    }
} // namespace Parity
