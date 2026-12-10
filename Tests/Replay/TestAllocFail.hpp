/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef TEST_REPLAY_ALLOCFAIL_HPP
#define TEST_REPLAY_ALLOCFAIL_HPP

#include <cstddef>

namespace rmgk::replay::test
{
// Arms global operator new to throw std::bad_alloc after `allowCount` allocations
// of at least `minBytes` bytes. Pass allowCount < 0 to disable.
void SetAllocFailureCountdown(int allowCount, std::size_t minBytes = 0) noexcept;
} // namespace rmgk::replay::test

#endif // TEST_REPLAY_ALLOCFAIL_HPP
