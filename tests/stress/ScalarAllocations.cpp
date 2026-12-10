#include "ScalarAllocations.h"

#include <cstdlib>
#include <new>

namespace
{
    thread_local std::size_t successfulScalarAllocations = 0;
}

std::size_t Parity::Testing::ScalarAllocations() noexcept
{
    return successfulScalarAllocations;
}

void* operator new(std::size_t size)
{
    for (;;)
    {
        if (auto* storage = std::malloc(size == 0 ? 1 : size))
        {
            ++successfulScalarAllocations;
            return storage;
        }
        const auto handler = std::get_new_handler();
        if (!handler)
        {
            throw std::bad_alloc();
        }
        handler();
    }
}

void operator delete(void* storage) noexcept
{
    std::free(storage);
}

void operator delete(void* storage, std::size_t) noexcept
{
    std::free(storage);
}
