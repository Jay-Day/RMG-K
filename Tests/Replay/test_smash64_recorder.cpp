/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64Recorder.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace
{
int g_Failures = 0;

void Check(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::uint16_t ReadLe16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8u);
}

std::int32_t ReadLeS32(const std::uint8_t* p)
{
    const std::uint32_t u =
        static_cast<std::uint32_t>(p[0]) |
        (static_cast<std::uint32_t>(p[1]) << 8u) |
        (static_cast<std::uint32_t>(p[2]) << 16u) |
        (static_cast<std::uint32_t>(p[3]) << 24u);
    return static_cast<std::int32_t>(u);
}

class FakeRdram
{
  public:
    explicit FakeRdram(std::size_t byteSize = 0x00400000u)
        : words_(byteSize / 4u, 0u) {}

    rmgk::replay::RdramView View() const noexcept
    {
        return rmgk::replay::RdramView(this->words_.data(), this->words_.size() * 4u);
    }

    std::uint32_t& WordAt(std::uint32_t addr) { return this->words_[(addr & 0x007FFFFFu) / 4u]; }
    void WriteU32(std::uint32_t addr, std::uint32_t v) { this->WordAt(addr) = v; }
    void WriteS32(std::uint32_t addr, std::int32_t v) { this->WriteU32(addr, static_cast<std::uint32_t>(v)); }
    void WriteF32(std::uint32_t addr, float v) { this->WriteU32(addr, std::bit_cast<std::uint32_t>(v)); }

    void WriteU8(std::uint32_t addr, std::uint8_t v)
    {
        std::uint32_t& w = this->WordAt(addr);
        const unsigned shift = (3u - (addr & 3u)) * 8u;
        w = (w & ~(0xFFu << shift)) | (static_cast<std::uint32_t>(v) << shift);
    }

  private:
    std::vector<std::uint32_t> words_;
};

constexpr std::uint32_t kMi = 0x80200000u;

void SetupBasicMatch(FakeRdram& ram, std::uint8_t stageId, bool spawnFighters)
{
    ram.WriteU32(0x800A50E8u, kMi);
    ram.WriteU8(kMi + 0x01u, stageId);
    ram.WriteU8(kMi + 0x11u, 0u); // gameStatus = 0
    ram.WriteU8(0x800A4AE2u, 0u); // matchResetFlag = 0
    for (int p = 0; p < 4; ++p)
    {
        const std::uint32_t pb = kMi + 0x20u + static_cast<std::uint32_t>(p) * 0x74u;
        ram.WriteU8(pb + 0x02u, (p == 0) ? 0u : 2u); // port 0 seated only for compact sequences
        ram.WriteU8(pb + 0x0Bu, (p == 0) ? 2u : 0u); // stocks = 2 on port 0
        if (p == 0 && spawnFighters)
        {
            ram.WriteU32(pb + 0x58u, 0x80210000u);
            ram.WriteU32(0x80210000u + 0x84u, 0x80220000u);
        }
        else
        {
            ram.WriteU32(pb + 0x58u, 0u);
        }
    }
}

void SetScreen(FakeRdram& ram, std::uint8_t screenId) { ram.WriteU8(0x800A4AD0u, screenId); }
void SetStatus(FakeRdram& ram, std::uint8_t status) { ram.WriteU8(kMi + 0x11u, status); }
void SetSeed(FakeRdram& ram, std::int32_t seed) { ram.WriteS32(0x8003B940u, seed); }

struct EventTag
{
    std::uint8_t code = 0;
    std::int32_t frame = 0; // 0 for headerless events without a frame field
    std::uint8_t extra = 0; // endReason (0x05), captureSource (0x0F), pauseIndex (0x0D)
};

std::vector<EventTag> DecodeSequence(const rmgk::replay::smash64::FinishedMatch& m)
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(m.events.buffer.size);
    m.events.buffer.ForEachSlice([&](const std::uint8_t* ptr, std::size_t len) {
        bytes.insert(bytes.end(), ptr, ptr + len);
    });

    std::vector<EventTag> seq;
    CHECK(bytes.size() >= 2u && bytes[0] == 0x01u);
    if (bytes.size() < 2u) { return seq; }
    const std::uint8_t count = bytes[1];
    std::array<std::uint16_t, 256> sizes{};
    std::size_t pos = 2u;
    for (std::uint8_t i = 0; i < count; ++i)
    {
        sizes[bytes[pos]] = ReadLe16(bytes.data() + pos + 1u);
        pos += 3u;
    }
    while (pos < bytes.size())
    {
        const std::uint8_t code = bytes[pos];
        const std::uint16_t sz = sizes[code];
        const std::uint8_t* p = bytes.data() + pos + 1u;
        std::int32_t fr = 0;
        std::uint8_t extra = 0;
        if (code == 0x03u || code == 0x04u || code == 0x05u || code == 0x06u ||
            code == 0x07u || code == 0x0Cu || code == 0x0Du)
        {
            fr = ReadLeS32(p);
        }
        if (code == 0x05u) { extra = p[4]; }
        else if (code == 0x0Du) { extra = static_cast<std::uint8_t>(ReadLeS32(p + 4)); }
        else if (code == 0x0Fu) { extra = p[1]; }
        seq.push_back({code, fr, extra});
        pos += 1u + sz;
    }
    return seq;
}

void CheckSequence(const std::vector<EventTag>& got, const std::vector<EventTag>& expected, int line)
{
    if (got.size() != expected.size())
    {
        std::fprintf(stderr, "FAIL line %d: sequence len %zu != expected %zu\n",
                     line, got.size(), expected.size());
        ++g_Failures;
        return;
    }
    for (std::size_t i = 0; i < got.size(); ++i)
    {
        if (got[i].code != expected[i].code || got[i].frame != expected[i].frame ||
            got[i].extra != expected[i].extra)
        {
            std::fprintf(stderr,
                "FAIL line %d: idx %zu got (0x%02X, fr=%d, ex=%u) != exp (0x%02X, fr=%d, ex=%u)\n",
                line, i, got[i].code, got[i].frame, got[i].extra,
                expected[i].code, expected[i].frame, expected[i].extra);
            ++g_Failures;
            return;
        }
    }
}

#define CHECK_SEQ(got, exp) CheckSequence((got), (exp), __LINE__)

void TestFullMatchWithCountdownPauseItemsWhispyAndNormalEnd()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    SetupBasicMatch(ram, 0x06u /*Dream Land*/, false);
    SetScreen(ram, 0x10u); // CSS
    SetSeed(ram, 1000);

    auto rec = std::make_unique<Smash64Recorder>(128u);
    std::vector<FinishedMatch> finished;
    rec->StartSession(
        {true, "Super Smash Bros. (U) [!]", "RMG-K test"},
        []() { return MatchOpenMetadataView{}; },
        [&](FinishedMatch m) { finished.push_back(std::move(m)); });

    // Arm strict zero-allocation guard across CSS -> 0x16 -> pre-spawn -> countdown -> GO -> pause -> gameplay!
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    rec->StepFrame(ram.View(), 1000u); // CSS
    SetScreen(ram, kVsBattleScreenId);
    rec->StepFrame(ram.View(), 1016u); // 0x16 switch + opens match, fighter not spawned yet -> 0 frames
    SetupBasicMatch(ram, 0x06u, true);
    rec->StepFrame(ram.View(), 1032u); // countdown 0 (final -2), emits initial RngSeed
    rec->StepFrame(ram.View(), 1048u); // countdown 1 (final -1), same seed omitted
    SetStatus(ram, 1u);
    rec->StepFrame(ram.View(), 1064u); // GO frame 0
    rec->StepFrame(ram.View(), 1080u); // frame 1
    SetStatus(ram, 2u);
    rec->StepFrame(ram.View(), 1096u); // pause (pauseIndex=0, frame=1, 4 ports)
    SetStatus(ram, 3u);
    rec->StepFrame(ram.View(), 1112u); // unpause (pauseIndex=1, frame=1, 4 ports)
    // Resume at frame 2 with a free item, Dream Land Whispy blowing, and changed seed.
    SetStatus(ram, 1u);
    SetSeed(ram, 2000);
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80240000u);
    ram.WriteU8(0x80240000u + 0x0Cu, 4u);
    ram.WriteU32(0x80240000u + 0x74u, 0x80250000u);
    ram.WriteF32(0x80250000u + 0x1Cu, 150.0f);
    ram.WriteU8(0x80131416u, 4u);
    ram.WriteU8(0x8013141Au, 1u);
    rec->StepFrame(ram.View(), 1128u); // frame 2

    rmgk::replay::test::SetAllocFailureCountdown(-1);

    SetStatus(ram, 5u);
    rec->StepFrame(ram.View(), 1144u); // normal end

    CHECK(finished.size() == 1u && rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch);
    if (finished.size() == 1u)
    {
        CHECK(finished[0].header.recordedAtEpochMillis == 1016u);
        const std::vector<EventTag> expected = {
            {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0}, // MatchStart, SessionSettings, MatchSettings
            {0x03, -2, 0}, {0x04, -2, 0}, {0x0C, -2, 0}, // countdown -2
            {0x03, -1, 0}, {0x04, -1, 0},                // countdown -1
            {0x03, 0, 0}, {0x04, 0, 0},                  // GO frame 0
            {0x03, 1, 0}, {0x04, 1, 0},                  // frame 1
            {0x0D, 1, 0}, {0x0D, 1, 0}, {0x0D, 1, 0}, {0x0D, 1, 0}, // pauseIndex 0 (4 ports)
            {0x0D, 1, 1}, {0x0D, 1, 1}, {0x0D, 1, 1}, {0x0D, 1, 1}, // pauseIndex 1 (4 ports)
            {0x03, 2, 0}, {0x04, 2, 0}, {0x0C, 2, 0}, {0x06, 2, 0}, {0x07, 2, 0}, // frame 2
            {0x05, 2, 1}, {0x09, 0, 0}, // MatchEnd(finalFrame=2, Normal), MatchResult
        };
        CHECK_SEQ(DecodeSequence(finished[0]), expected);
    }
}

void TestAbortMidCountdownAndResetAndLeaveAndStop()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    // 1. Abort mid-countdown (via StopSession) -> finalFrame = -1, endReason = 0, countdown -2, -1.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        rec->StepFrame(ram.View(), 1u);
        rec->StepFrame(ram.View(), 2u);
        rec->StopSession(ram.View());
        CHECK(finished.size() == 1u && rec->CurrentPhase() == Smash64Recorder::Phase::Idle);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, -2, 0}, {0x04, -2, 0}, {0x0C, -2, 0},
                {0x03, -1, 0}, {0x04, -1, 0},
                {0x05, -1, 0}, {0x09, 0, 0}, // finalFrame=-1, Aborted
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);
        }
    }

    // 2. Pause-menu reset during match (status 2 -> 7 with matchWasReset = 1) -> endReason = 0.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        SetStatus(ram, 1u);
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        rec->StepFrame(ram.View(), 1u); // frame 0
        SetStatus(ram, 2u);
        rec->StepFrame(ram.View(), 2u); // pauseIndex 0
        SetStatus(ram, 7u);
        ram.WriteU8(0x800A4AE2u, 1u); // matchWasReset = 1
        rec->StepFrame(ram.View(), 3u);
        CHECK(finished.size() == 1u);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
                {0x0D, 0, 0}, {0x0D, 0, 0}, {0x0D, 0, 0}, {0x0D, 0, 0},
                {0x05, 0, 0}, {0x09, 0, 0}, // finalFrame=0, Aborted
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);
        }
    }

    // 3. Leaving VS battle screen mid-match -> Aborted.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        SetStatus(ram, 1u);
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        rec->StepFrame(ram.View(), 1u); // frame 0
        SetScreen(ram, 0x10u);
        rec->StepFrame(ram.View(), 2u);
        CHECK(finished.size() == 1u && rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
                {0x05, 0, 0}, {0x09, 0, 0},
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);
        }
    }

    // 4. StopSession mid-match -> Aborted, phase Idle.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        SetStatus(ram, 1u);
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        rec->StepFrame(ram.View(), 1u); // frame 0
        rec->StepFrame(ram.View(), 2u); // frame 1
        rec->StopSession(ram.View());
        CHECK(finished.size() == 1u && rec->CurrentPhase() == Smash64Recorder::Phase::Idle);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
                {0x03, 1, 0}, {0x04, 1, 0},
                {0x05, 1, 0}, {0x09, 0, 0},
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);
        }
    }
}

void TestSaltyRunbackBackToBackAndUnknownVariantAndRecovery()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    // 1. Smash Remix Salty Runback + back-to-back runback (flag stays 1 across match 2 open!).
    {
        FakeRdram ram8(0x00800000u);
        SetupBasicMatch(ram8, 0x06u, true);
        SetScreen(ram8, 0x10u);
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "SmashRemix2.0.1", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });

        rec->StepFrame(ram8.View(), 1u); // CSS
        SetScreen(ram8, kVsBattleScreenId);
        SetStatus(ram8, 1u);
        rec->StepFrame(ram8.View(), 2u); // Match 1 opens with captureSource=0, frame 0

        // Trigger Salty Runback (0 -> 1 edge) -> finalizes Match 1 as Normal.
        ram8.WriteU32(0x8048B174u, 1u);
        rec->StepFrame(ram8.View(), 3u);
        CHECK(finished.size() == 1u);

        // Match 2 opens immediately while is_salty_runback is STILL 1 (back-to-back runback):
        // must re-baseline prevSaltyRunbackActive=true so it does NOT misfire on frame 0,
        // emit RemixSettings with captureSource=1, AND perform zero heap allocations because
        // Match 1's FinalizeCurrentMatch re-reserved one slab right after Detach()!
        SetStatus(ram8, 0u);
        rmgk::replay::test::SetAllocFailureCountdown(0, 1u);
        rec->StepFrame(ram8.View(), 4u); // Match 2 opens (captureSource=1), countdown 0 (final -1)
        SetStatus(ram8, 1u);
        rec->StepFrame(ram8.View(), 5u); // frame 0
        // Flag drops to 0, then triggers a second runback (0 -> 1) -> finalizes Match 2!
        ram8.WriteU32(0x8048B174u, 0u);
        rec->StepFrame(ram8.View(), 6u); // frame 1
        rmgk::replay::test::SetAllocFailureCountdown(-1);
        ram8.WriteU32(0x8048B174u, 1u);
        rec->StepFrame(ram8.View(), 7u); // Match 2 ends on second runback edge!

        CHECK(finished.size() == 2u);
        if (finished.size() == 2u)
        {
            const std::vector<EventTag> exp1 = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x0F, 0, 0}, {0x0F, 0, 0}, {0x0F, 0, 0}, {0x0F, 0, 0}, // captureSource=0
                {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
                {0x05, 0, 1}, {0x09, 0, 0},
            };
            const std::vector<EventTag> exp2 = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x0F, 0, 1}, {0x0F, 0, 1}, {0x0F, 0, 1}, {0x0F, 0, 1}, // captureSource=1
                {0x03, -1, 0}, {0x04, -1, 0}, {0x0C, -1, 0},
                {0x03, 0, 0}, {0x04, 0, 0},
                {0x03, 1, 0}, {0x04, 1, 0},
                {0x05, 1, 1}, {0x09, 0, 0},
            };
            CHECK_SEQ(DecodeSequence(finished[0]), exp1);
            CHECK_SEQ(DecodeSequence(finished[1]), exp2);
        }
    }

    // 2. Unknown ROM variant warns exactly once and stays Idle across StepFrame calls.
    {
        FakeRdram ram;
        SetScreen(ram, kVsBattleScreenId);
        auto rec = std::make_unique<Smash64Recorder>(16u);
        std::vector<std::string> warnings;
        std::vector<FinishedMatch> finished;
        rec->StartSession(
            {true, "Super Mario 64 (U) [!]", "t"}, {},
            [&](FinishedMatch m) { finished.push_back(std::move(m)); },
            [&](std::string_view msg) { warnings.emplace_back(msg); });
        for (int i = 0; i < 10; ++i) { rec->StepFrame(ram.View(), static_cast<std::uint64_t>(i)); }
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::Idle);
        CHECK(warnings.size() == 1u && finished.empty());
    }

    // 3. Countdown ref overflow enters WaitingForNextMatch and cleanly records the next match.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        auto rec = std::make_unique<Smash64Recorder>(2u); // too small for 3 events on countdown frame 0
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        rec->StepFrame(ram.View(), 1u); // overflows -> WaitingForNextMatch
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch && finished.empty());
        SetStatus(ram, 1u);
        rec->StepFrame(ram.View(), 2u); // ignored while WaitingForNextMatch
        SetStatus(ram, 5u);
        rec->StepFrame(ram.View(), 3u); // match 1 ended -> back to WaitingForMatch
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch);
        SetStatus(ram, 1u);
        rec->StepFrame(ram.View(), 4u); // match 2 opens and records frame 0
        SetStatus(ram, 5u);
        rec->StepFrame(ram.View(), 5u); // match 2 ends cleanly
        CHECK(finished.size() == 1u);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
                {0x05, 0, 1}, {0x09, 0, 0},
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);
        }
    }
}

void TestStopSessionReleasesSessionCallbacks()
{
    using namespace rmgk::replay::smash64;
    FakeRdram ram;
    auto rec = std::make_unique<Smash64Recorder>(16u);
    auto metaToken = std::make_shared<int>(1);
    auto sinkToken = std::make_shared<int>(2);
    auto warnToken = std::make_shared<int>(3);
    std::weak_ptr<int> wMeta = metaToken;
    std::weak_ptr<int> wSink = sinkToken;
    std::weak_ptr<int> wWarn = warnToken;
    rec->StartSession(
        {true, "Super Smash Bros. (U) [!]", "t"},
        [tok = std::move(metaToken)]() { (void)tok; return MatchOpenMetadataView{}; },
        [tok = std::move(sinkToken)](FinishedMatch) { (void)tok; },
        [tok = std::move(warnToken)](std::string_view) { (void)tok; });
    CHECK(!wMeta.expired() && !wSink.expired() && !wWarn.expired());
    rec->StopSession(ram.View());
    CHECK(wMeta.expired() && wSink.expired() && wWarn.expired());
}

void TestFighterDropoutMidCountdownKeepsRecording()
{
    // Guards countdownCount > 0 latch: once countdown recording starts, a transient
    // fighter-struct dropout on a later countdown frame must still record that frame (RngSeed).
    using namespace rmgk::replay::smash64;
    FakeRdram ram;
    SetupBasicMatch(ram, 0x06u, true);
    SetScreen(ram, kVsBattleScreenId);
    auto rec = std::make_unique<Smash64Recorder>(64u);
    std::vector<FinishedMatch> finished;
    rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                      [&](FinishedMatch m) { finished.push_back(std::move(m)); });
    ram.WriteS32(0x8003B940u, 111);
    rec->StepFrame(ram.View(), 1u); // countdown 0 (port 0 valid)
    ram.WriteU32(kMi + 0x20u + 0x58u, 0u); // fighter struct drops out on countdown 1
    ram.WriteS32(0x8003B940u, 222);        // new RNG seed so frame 1 emits RngSeed
    rec->StepFrame(ram.View(), 2u);        // countdown 1 must STILL be recorded!
    SetStatus(ram, 5u);
    rec->StepFrame(ram.View(), 3u);
    CHECK(finished.size() == 1u);
    if (finished.size() == 1u)
    {
        const std::vector<EventTag> expected = {
            {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
            {0x03, -2, 0}, {0x04, -2, 0}, {0x0C, -2, 0},
            {0x0C, -1, 0}, // countdown frame 1 recorded despite port 0 dropout
            {0x05, -1, 1}, {0x09, 0, 0},
        };
        CHECK_SEQ(DecodeSequence(finished[0]), expected);
    }
}

void TestNoSceneCaptureOnFirstObservedFrame()
{
    // Guards prevScreen != -1: starting already on VS screen 0x16 must NOT capture a scene snapshot.
    using namespace rmgk::replay::smash64;
    FakeRdram ram8(0x00800000u);
    SetupBasicMatch(ram8, 0x06u, true);
    SetScreen(ram8, kVsBattleScreenId);
    SetStatus(ram8, 1u);
    ram8.WriteS32(0x8003B940u, 0x12345);
    ram8.WriteS32(kMi + 0x00u, 0x12345); // matchInfo rngSeed equals current seed
    auto rec = std::make_unique<Smash64Recorder>(64u);
    std::vector<FinishedMatch> finished;
    rec->StartSession({true, "SmashRemix2.0.1", "t"}, {},
                      [&](FinishedMatch m) { finished.push_back(std::move(m)); });
    rec->StepFrame(ram8.View(), 1u); // first observed frame already on 0x16
    SetStatus(ram8, 5u);
    rec->StepFrame(ram8.View(), 2u);
    CHECK(finished.size() == 1u);
    if (finished.size() == 1u)
    {
        const std::vector<EventTag> expected = {
            {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
            {0x0F, 0, 1}, {0x0F, 0, 1}, {0x0F, 0, 1}, {0x0F, 0, 1}, // captureSource=1 (no scene)
            {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
            {0x05, 0, 1}, {0x09, 0, 0},
        };
        CHECK_SEQ(DecodeSequence(finished[0]), expected);
    }
}

void TestStatus7WithoutResetDoesNotEndMatch()
{
    // Guards (gameStatus == 7 && matchWasReset): status 7 with matchWasReset==0 must not end match.
    using namespace rmgk::replay::smash64;
    FakeRdram ram;
    SetupBasicMatch(ram, 0x06u, true);
    SetScreen(ram, kVsBattleScreenId);
    SetStatus(ram, 1u);
    auto rec = std::make_unique<Smash64Recorder>(64u);
    std::vector<FinishedMatch> finished;
    rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                      [&](FinishedMatch m) { finished.push_back(std::move(m)); });
    rec->StepFrame(ram.View(), 1u); // frame 0
    SetStatus(ram, 7u);
    ram.WriteU8(0x800A4AE2u, 0u); // matchWasReset = 0
    rec->StepFrame(ram.View(), 2u);
    CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::Recording && finished.empty());
    SetStatus(ram, 1u);
    rec->StepFrame(ram.View(), 3u); // frame 1
    SetStatus(ram, 5u);
    rec->StepFrame(ram.View(), 4u);
    CHECK(finished.size() == 1u);
    if (finished.size() == 1u)
    {
        const std::vector<EventTag> expected = {
            {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
            {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
            {0x03, 1, 0}, {0x04, 1, 0},
            {0x05, 1, 1}, {0x09, 0, 0},
        };
        CHECK_SEQ(DecodeSequence(finished[0]), expected);
    }
}

void TestWaitingForNextMatchTransitionsAndSaltyEdge()
{
    // Guards: status 6 exits WaitingForNextMatch; no fall-through on nonzero status after exit;
    // salty flag updates and triggers in WaitingForNextMatch; invalidatedSawNonCountdown gate.
    using namespace rmgk::replay::smash64;

    // 1. Status 6 exits WaitingForNextMatch -> WaitingForMatch without opening.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        auto rec = std::make_unique<Smash64Recorder>(2u);
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {}, {});
        rec->StepFrame(ram.View(), 1u); // overflow -> WaitingForNextMatch
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch);
        SetStatus(ram, 6u);
        rec->StepFrame(ram.View(), 2u);
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch);
    }

    // 2. Salty edge in WaitingForNextMatch on status 1 must NOT fall through on that frame;
    //    and a 1->0->1 cycle while in WaitingForNextMatch updates prevSaltyRunbackActive and
    //    falls through immediately when status == 0!
    {
        FakeRdram ram8(0x00800000u);
        SetupBasicMatch(ram8, 0x06u, true);
        SetScreen(ram8, kVsBattleScreenId);
        auto rec = std::make_unique<Smash64Recorder>(2u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "SmashRemix2.0.1", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        ram8.WriteU32(0x8048B174u, 1u); // salty already 1 when match 1 opens
        rec->StepFrame(ram8.View(), 1u); // overflow -> WaitingForNextMatch (prevSalty=1)
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch);
        SetStatus(ram8, 1u);
        ram8.WriteU32(0x8048B174u, 0u); // drop to 0 while in WaitingForNextMatch (updates prevSalty=0!)
        rec->StepFrame(ram8.View(), 2u);
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch);
        // Trigger 0->1 salty edge while status == 1 -> transitions to WaitingForMatch, NO fall-through!
        ram8.WriteU32(0x8048B174u, 1u);
        rec->StepFrame(ram8.View(), 3u);
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch && finished.empty());
    }

    // 3. invalidatedSawNonCountdown: status 0 stays in WaitingForNextMatch; status 1 sets flag;
    //    subsequent status 0 immediately falls through and opens match 2!
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        auto rec = std::make_unique<Smash64Recorder>(2u);
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {}, {});
        rec->StepFrame(ram.View(), 1u); // overflow on status 0 -> WaitingForNextMatch
        rec->StepFrame(ram.View(), 2u); // still status 0 -> stays WaitingForNextMatch
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch);
        SetStatus(ram, 1u);
        rec->StepFrame(ram.View(), 3u); // sets invalidatedSawNonCountdown = true
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch);
        SetStatus(ram, 0u);
        ram.WriteU32(kMi + 0x20u + 0x58u, 0u); // delay fighter spawn so match 2 opens without overflowing cap 2
        rec->StepFrame(ram.View(), 4u);        // falls through into WaitingForMatch -> opens match 2!
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::Recording);
    }
}

void TestCountdownEndedSceneSeedPrevMatchResultAndRestartWithoutStop()
{
    using namespace rmgk::replay::smash64;

    // 1. !countdownEnded guard + MatchResult placements asserted + sceneSeedPrev from prevCallbackSeed.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        // Seat port 0 (3 stocks) and port 1 (0 stocks); ports 2 & 3 unseated (-1).
        ram.WriteU8(kMi + 0x20u + 0x0Bu, 3u);
        const std::uint32_t p1 = kMi + 0x20u + 0x74u;
        ram.WriteU8(p1 + 0x02u, 1u); // CPU seated
        ram.WriteU8(p1 + 0x0Bu, 0u); // 0 stocks
        ram.WriteU32(p1 + 0x58u, 0x80210100u);
        ram.WriteU32(0x80210100u + 0x84u, 0x80220100u);

        SetScreen(ram, 0x10u); // CSS
        ram.WriteS32(0x8003B940u, 0x11111111); // prevCallbackSeed on CSS
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        std::vector<std::string> warnings;
        rec->StartSession(
            {true, "Super Smash Bros. (U) [!]", "t"}, {},
            [&](FinishedMatch m) { finished.push_back(std::move(m)); },
            [&](std::string_view w) { warnings.emplace_back(w); });
        rec->StepFrame(ram.View(), 1u); // CSS: records prevCallbackSeed = 0x11111111

        SetScreen(ram, kVsBattleScreenId);
        ram.WriteS32(0x8003B940u, 0x22222222); // sceneSeed at 0x16 switch (differs from prev!)
        ram.WriteS32(kMi + 0x00u, 0x22222222); // matchInfo rngSeed = sceneSeed (0 draws)
        SetStatus(ram, 1u);
        rec->StepFrame(ram.View(), 2u); // opens match, records frame 0, sets countdownEnded=true

        SetStatus(ram, 0u);
        rec->StepFrame(ram.View(), 3u); // must NOT record countdown because countdownEnded==true!
        SetStatus(ram, 5u);
        rec->StepFrame(ram.View(), 4u); // ends normally

        CHECK(finished.size() == 1u && warnings.size() == 1u);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0},
                {0x0C, 0, 0},
                {0x05, 0, 1}, {0x09, 0, 0},
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);

            // Inspect raw MatchSettings (sceneSeedPrev at 0x53) and MatchResult (placements {3, 0, -1, -1}).
            std::vector<std::uint8_t> bytes;
            bytes.reserve(finished[0].events.buffer.size);
            finished[0].events.buffer.ForEachSlice([&](const std::uint8_t* ptr, std::size_t len) {
                bytes.insert(bytes.end(), ptr, ptr + len);
            });
            std::size_t pos = 2u + static_cast<std::size_t>(bytes[1]) * 3u;
            std::array<std::uint16_t, 256> sizes{};
            for (std::size_t i = 0; i < bytes[1]; ++i)
            {
                sizes[bytes[2u + i * 3u]] = ReadLe16(bytes.data() + 2u + i * 3u + 1u);
            }
            bool checkedMs = false;
            bool checkedMr = false;
            while (pos < bytes.size())
            {
                const std::uint8_t code = bytes[pos];
                const std::uint8_t* p = bytes.data() + pos + 1u;
                if (code == 0x08u)
                {
                    CHECK(ReadLeS32(p + 0x4Cu) == 0x22222222);
                    CHECK(ReadLeS32(p + 0x53u) == 0x11111111); // sceneSeedPrev from prevCallbackSeed!
                    checkedMs = true;
                }
                else if (code == 0x09u)
                {
                    CHECK(static_cast<std::int8_t>(p[0]) == 3);
                    CHECK(static_cast<std::int8_t>(p[1]) == 0);
                    CHECK(static_cast<std::int8_t>(p[2]) == -1);
                    CHECK(static_cast<std::int8_t>(p[3]) == -1);
                    checkedMr = true;
                }
                pos += 1u + sizes[code];
            }
            CHECK(checkedMs && checkedMr);
        }
    }

    // 2. StartSession without StopSession resets state and drops leftover prior recording.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        SetStatus(ram, 1u);
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        rec->StepFrame(ram.View(), 1u); // session 1 Recording (frame 0)
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::Recording);

        // Call StartSession again WITHOUT StopSession -> drops session 1 cleanly!
        rec->StartSession({true, "Super Smash Bros. (U) [!]", "t"}, {},
                          [&](FinishedMatch m) { finished.push_back(std::move(m)); });
        CHECK(rec->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch && finished.empty());
        rec->StepFrame(ram.View(), 2u); // session 2 frame 0
        SetStatus(ram, 5u);
        rec->StepFrame(ram.View(), 3u); // session 2 ends
        CHECK(finished.size() == 1u);
        if (finished.size() == 1u)
        {
            const std::vector<EventTag> expected = {
                {0x02, 0, 0}, {0x0A, 0, 0}, {0x08, 0, 0},
                {0x03, 0, 0}, {0x04, 0, 0}, {0x0C, 0, 0},
                {0x05, 0, 1}, {0x09, 0, 0},
            };
            CHECK_SEQ(DecodeSequence(finished[0]), expected);
        }
    }
}

void TestPlayerNamesCapturedAtOpenDirectAndDeferred()
{
    using namespace rmgk::replay::smash64;

    // 1. Direct path: names snapshotted at match open, raw invalid UTF-8 preserved (not sanitized
    // by WriteFixedUtf8), and later metadata changes before match end do not alter delivered names.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        SetStatus(ram, 1u);

        std::array<std::string, 4> liveNames = {"\xFF\xFE" "Isai", "Boom", "", "P4"};
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession(
            {true, "Super Smash Bros. (U) [!]", "t"},
            [&]() {
                MatchOpenMetadataView m{};
                for (std::size_t i = 0; i < 4u; ++i) { m.playerNames[i] = liveNames[i]; }
                return m;
            },
            [&](FinishedMatch m) { finished.push_back(std::move(m)); });

        rec->StepFrame(ram.View(), 1000u); // opens match and snapshots liveNames
        liveNames = {"Mutated1", "Mutated2", "Mutated3", "Mutated4"};
        SetStatus(ram, 5u);
        rec->StepFrame(ram.View(), 2000u); // direct finalize -> delivers snapshotted names

        CHECK(finished.size() == 1u);
        if (finished.size() == 1u)
        {
            CHECK(std::string(finished[0].playerNames[0].data()) == std::string("\xFF\xFE" "Isai"));
            CHECK(std::string(finished[0].playerNames[1].data()) == "Boom");
            CHECK(std::string(finished[0].playerNames[2].data()).empty());
            CHECK(std::string(finished[0].playerNames[3].data()) == "P4");
        }
    }

    // 2. Rollback/deferred path: names kept in PendingFinalizedMatch and delivered via DeliverConfirmedMatch.
    {
        FakeRdram ram;
        SetupBasicMatch(ram, 0x06u, true);
        SetScreen(ram, kVsBattleScreenId);
        SetStatus(ram, 1u);

        std::array<std::string, 4> liveNames = {"RollbackP1", "\x80" "RawP2", "", ""};
        auto rec = std::make_unique<Smash64Recorder>(64u);
        std::vector<FinishedMatch> finished;
        rec->StartSession(
            {true, "Super Smash Bros. (U) [!]", "t"},
            [&]() {
                MatchOpenMetadataView m{};
                for (std::size_t i = 0; i < 4u; ++i) { m.playerNames[i] = liveNames[i]; }
                return m;
            },
            [&](FinishedMatch m) { finished.push_back(std::move(m)); });

        struct SlotHolder
        {
            Smash64Recorder::PendingFinalizedMatch pending;
            CountdownRefList refs;
            std::vector<std::unique_ptr<rmgk::replay::EventBuffer::Slab>> spare;
        } holder;
        holder.spare.push_back(std::make_unique<rmgk::replay::EventBuffer::Slab>());
        Smash64Recorder::DeferredSlotAcquirer acquirer{
            &holder,
            [](void* ctx, Smash64Recorder::PendingFinalizedMatch*& pOut, CountdownRefList*& rOut,
               std::vector<std::unique_ptr<rmgk::replay::EventBuffer::Slab>>*& sOut) noexcept {
                auto* h = static_cast<SlotHolder*>(ctx);
                pOut = &h->pending;
                rOut = &h->refs;
                sOut = &h->spare;
            }};

        CHECK(!rec->StepFrameDeferred(ram.View(), 3000u, acquirer)); // opens & records f0
        liveNames = {"Changed", "After", "Open", ""};
        SetStatus(ram, 5u);
        CHECK(rec->StepFrameDeferred(ram.View(), 4000u, acquirer)); // deferred finalize
        CHECK(finished.empty());
        CHECK(std::string(holder.pending.playerNames[0].data()) == "RollbackP1");
        CHECK(std::string(holder.pending.playerNames[1].data()) == std::string("\x80" "RawP2"));

        rec->DeliverConfirmedMatch(std::move(holder.pending), holder.refs);
        CHECK(finished.size() == 1u);
        if (finished.size() == 1u)
        {
            CHECK(std::string(finished[0].playerNames[0].data()) == "RollbackP1");
            CHECK(std::string(finished[0].playerNames[1].data()) == std::string("\x80" "RawP2"));
            CHECK(std::string(finished[0].playerNames[2].data()).empty());
            CHECK(std::string(finished[0].playerNames[3].data()).empty());
        }
    }
}
} // namespace

int main()
{
    TestFullMatchWithCountdownPauseItemsWhispyAndNormalEnd();
    TestAbortMidCountdownAndResetAndLeaveAndStop();
    TestSaltyRunbackBackToBackAndUnknownVariantAndRecovery();
    TestStopSessionReleasesSessionCallbacks();
    TestFighterDropoutMidCountdownKeepsRecording();
    TestNoSceneCaptureOnFirstObservedFrame();
    TestStatus7WithoutResetDoesNotEndMatch();
    TestWaitingForNextMatchTransitionsAndSaltyEdge();
    TestCountdownEndedSceneSeedPrevMatchResultAndRestartWithoutStop();
    TestPlayerNamesCapturedAtOpenDirectAndDeferred();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_recorder: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_recorder: all checks passed\n");
    return EXIT_SUCCESS;
}
