/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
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
