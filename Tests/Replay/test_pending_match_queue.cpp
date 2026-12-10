/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/PendingMatchQueue.hpp"
#include "Replay/TestAllocFail.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
int g_Failures = 0;

void Check(bool cond, const char* expr, int line)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(x) Check((x), #x, __LINE__)

rmgk::replay::smash64::Smash64Recorder::PendingFinalizedMatch MakeMatch(std::uint64_t epochMs)
{
    rmgk::replay::RmgrWriter writer;
    CHECK(writer.ReserveSlabs(1u));
    CHECK(writer.WriteMatchEnd(rmgk::replay::MatchEndData{10, rmgk::replay::MatchEndReason::Aborted}));
    rmgk::replay::smash64::Smash64Recorder::PendingFinalizedMatch m{};
    m.recordedAtEpochMillis = epochMs;
    m.events = writer.Detach();
    m.countdownCount = 0;
    return m;
}

void TestLazyConstructionAndRelease()
{
    using namespace rmgk::replay::smash64;
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);
    PendingMatchQueue q(1024u);
    CHECK(!q.IsInitialized());
    CHECK(q.Count() == 0u);
    CHECK(!q.HasFinalizedAfter(-1));

    Smash64Recorder::PendingFinalizedMatch* m = nullptr;
    CountdownRefList* refs = nullptr;
    std::vector<std::unique_ptr<rmgk::replay::EventBuffer::Slab>>* spares = nullptr;
    CHECK(!q.AcquireSlot(m, refs, spares));
    CHECK(m == nullptr && refs == nullptr && spares == nullptr);
    rmgk::replay::test::SetAllocFailureCountdown(-1);

    q.Initialize();
    CHECK(q.IsInitialized());
    CHECK(q.AcquireSlot(m, refs, spares));
    CHECK(m != nullptr && refs != nullptr && spares != nullptr && spares->size() == 1u);
    q.Release();
    CHECK(!q.IsInitialized() && q.Count() == 0u);
}

void TestDropNewestOnOverflowAndOrderedDelivery()
{
    using namespace rmgk::replay::smash64;
    Smash64Recorder recorder(64u);
    std::vector<FinishedMatch> delivered;
    recorder.StartSession(
        {true, "Super Smash Bros. (U) [!]", "t"}, {},
        [&](FinishedMatch fm) { delivered.push_back(std::move(fm)); });

    PendingMatchQueue q(64u);
    q.Initialize();

    for (int i = 0; i < static_cast<int>(kMaxPendingFinalizedMatches); ++i)
    {
        Smash64Recorder::PendingFinalizedMatch* m = nullptr;
        CountdownRefList* refs = nullptr;
        std::vector<std::unique_ptr<rmgk::replay::EventBuffer::Slab>>* spares = nullptr;
        CHECK(q.AcquireSlot(m, refs, spares));
        *m = MakeMatch(static_cast<std::uint64_t>((i + 1) * 1000));
        spares->clear();
        q.CommitAcquired(i * 10, i * 10 + 5);
    }
    CHECK(q.Count() == kMaxPendingFinalizedMatches);

    // Overflow: must preserve oldest 3 and reject the 4th (newest) match.
    Smash64Recorder::PendingFinalizedMatch* m = nullptr;
    CountdownRefList* refs = nullptr;
    std::vector<std::unique_ptr<rmgk::replay::EventBuffer::Slab>>* spares = nullptr;
    CHECK(!q.AcquireSlot(m, refs, spares));
    CHECK(m == nullptr && refs == nullptr && spares == nullptr);

    // Deliver oldest (frame 5 <= 6) and verify spare slab refilled.
    q.DeliverConfirmed(6, recorder);
    CHECK(delivered.size() == 1u && delivered[0].header.recordedAtEpochMillis == 1000u);
    CHECK(q.Count() == 2u);
    CHECK(q.AcquireSlot(m, refs, spares));
    CHECK(spares != nullptr && spares->size() == 1u);

    // DeliverAll with refillSpareSlabs=false must not allocate any 256 KiB slabs!
    delivered.reserve(4u);
    rmgk::replay::test::SetAllocFailureCountdown(0, 1024u);
    q.DeliverAll(recorder, false);
    rmgk::replay::test::SetAllocFailureCountdown(-1);
    CHECK(q.Count() == 0u && delivered.size() == 3u);
    if (delivered.size() == 3u)
    {
        CHECK(delivered[0].header.recordedAtEpochMillis == 1000u);
        CHECK(delivered[1].header.recordedAtEpochMillis == 2000u);
        CHECK(delivered[2].header.recordedAtEpochMillis == 3000u);
    }
}

void TestDiscardAfterRecyclesSlabZeroAlloc()
{
    using namespace rmgk::replay::smash64;
    PendingMatchQueue q(64u);
    q.Initialize();

    Smash64Recorder::PendingFinalizedMatch* m = nullptr;
    CountdownRefList* refs = nullptr;
    std::vector<std::unique_ptr<rmgk::replay::EventBuffer::Slab>>* spares = nullptr;
    CHECK(q.AcquireSlot(m, refs, spares));
    *m = MakeMatch(5000u);
    spares->clear();
    q.CommitAcquired(10, 15);
    CHECK(q.HasFinalizedAfter(14) && !q.HasFinalizedAfter(15));

    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);
    q.DiscardAfter(12);
    CHECK(q.Count() == 0u);
    CHECK(q.AcquireSlot(m, refs, spares));
    CHECK(spares != nullptr && spares->size() == 1u);
    rmgk::replay::test::SetAllocFailureCountdown(-1);
}
} // namespace

int main()
{
    TestLazyConstructionAndRelease();
    TestDropNewestOnOverflowAndOrderedDelivery();
    TestDiscardAfterRecyclesSlabZeroAlloc();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_pending_match_queue: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_pending_match_queue: all checks passed\n");
    return EXIT_SUCCESS;
}
