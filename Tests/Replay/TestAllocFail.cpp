#include "Replay/TestAllocFail.hpp"

#include <cstdlib>
#include <new>

namespace
{
int g_AllowCount = -1;
std::size_t g_MinBytes = 0;
} // namespace

namespace rmgk::replay::test
{
void SetAllocFailureCountdown(int allowCount, std::size_t minBytes) noexcept
{
    g_AllowCount = allowCount;
    g_MinBytes = minBytes;
}
} // namespace rmgk::replay::test

void* operator new(std::size_t size)
{
    if (g_AllowCount >= 0 && size >= g_MinBytes)
    {
        if (g_AllowCount == 0)
        {
            throw std::bad_alloc();
        }
        --g_AllowCount;
    }
    void* ptr = std::malloc(size == 0 ? 1u : size);
    if (ptr == nullptr)
    {
        throw std::bad_alloc();
    }
    return ptr;
}

void operator delete(void* ptr) noexcept
{
    std::free(ptr);
}

void operator delete(void* ptr, std::size_t) noexcept
{
    std::free(ptr);
}
