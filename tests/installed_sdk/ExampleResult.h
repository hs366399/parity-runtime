#ifndef PARITY_EXAMPLES_EXTERNAL_RENDERER_RESULT_H
#define PARITY_EXAMPLES_EXTERNAL_RENDERER_RESULT_H

#include <Parity/Core/Result.h>

#include <utility>

namespace Parity::Examples
{
    template <typename T> T Take(Result<T> result)
    {
        if (const auto* error = result.TryError())
        {
            throw *error;
        }
        return std::move(result).TakeValue();
    }

    inline void Check(Result<void> result)
    {
        if (const auto* error = result.TryError())
        {
            throw *error;
        }
    }
} // namespace Parity::Examples

#endif
