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
