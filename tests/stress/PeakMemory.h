#ifndef PARITY_TEST_PEAK_MEMORY_H
#define PARITY_TEST_PEAK_MEMORY_H

#include <cstdint>
#include <optional>

namespace Parity::Testing
{
    [[nodiscard]] std::optional<std::uint64_t> PeakResidentBytes() noexcept;
} // namespace Parity::Testing

#endif
