#include "SceneState.h"

namespace Parity::Examples
{
    Result<void> SceneState::SetMix(float value) noexcept
    {
        if (!(value >= 0.0f && value <= 1.0f))
        {
            return Result<void>::Failure(Error::Builtin(ErrorCode::InvalidArguments));
        }
        mix_ = value;
        return Result<void>::Success();
    }
} // namespace Parity::Examples
