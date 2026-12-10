#ifndef PARITY_TEST_SCALAR_ALLOCATIONS_H
#define PARITY_TEST_SCALAR_ALLOCATIONS_H

#include <cstddef>

namespace Parity::Testing
{
    [[nodiscard]] std::size_t ScalarAllocations() noexcept;
} // namespace Parity::Testing

#endif
