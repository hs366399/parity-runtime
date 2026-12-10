#include "Rpc.h"
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
    using namespace Parity::Mcp::Wire;
    const std::string_view bytes(reinterpret_cast<const char*>(data), size);
    const auto parsed = Parse(bytes);
    if (const auto* request = std::get_if<Request>(&parsed);
        request && !request->id.is_null() && !ValidId(request->id))
    {
        std::abort();
    }
    return 0;
}
