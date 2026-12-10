#ifndef PARITY_TEST_REQUIRE_H
#define PARITY_TEST_REQUIRE_H

#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>

namespace Parity::Testing
{
    class CheckFailure final : public std::runtime_error
    {
    public:
        CheckFailure(std::string_view message, std::source_location location)
            : std::runtime_error(std::string(message)), location_(location)
        {
        }

        std::source_location Location() const noexcept
        {
            return location_;
        }

    private:
        std::source_location location_;
    };

    inline void Require(bool condition, std::string_view message,
                        std::source_location location = std::source_location::current())
    {
        if (!condition)
        {
            throw CheckFailure(message, location);
        }
    }
} // namespace Parity::Testing

#endif
