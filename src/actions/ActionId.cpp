#include <Parity/Actions/ActionId.h>

#include <new>

namespace Parity
{
    Result<ActionId> ActionId::Parse(std::string_view text)
    {
        if (!IsQualified(text))
        {
            return Result<ActionId>::Failure(
                Error::Builtin(ErrorCode::InvalidArguments, ErrorReason::InvalidActionId));
        }
        try
        {
            return Result<ActionId>::Success(ActionId(text));
        }
        catch (const std::bad_alloc&)
        {
            return Result<ActionId>::Failure({ErrorCode::Unavailable, {}, {}});
        }
    }
} // namespace Parity
