/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/RollbackRecorder.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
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

std::uint32_t ReadLe32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) |
           (static_cast<std::uint32_t>(p[3]) << 24u);
}

std::vector<std::uint8_t> Flatten(const rmgk::replay::smash64::FinishedMatch& m)
{
    std::vector<std::uint8_t> out;
    out.reserve(m.events.buffer.size);
    m.events.buffer.ForEachSlice([&](const std::uint8_t* ptr, std::size_t len) {
        out.insert(out.end(), ptr, ptr + len);
    });
    return out;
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

    void WriteU16(std::uint32_t addr, std::uint16_t v)
    {
        this->WriteU8(addr, static_cast<std::uint8_t>(v >> 8u));
        this->WriteU8(addr + 1u, static_cast<std::uint8_t>(v & 0xFFu));
    }

  private:
    std::vector<std::uint32_t> words_;
};

constexpr std::uint32_t kMi = 0x80200000u;

struct FrameSpec
{
    std::uint8_t screen = 0x16u;
    std::uint8_t status = 1u;
    std::uint8_t matchWasReset = 0u;
    bool spawned = true;
    std::int32_t rngSeed = 100;
    std::uint16_t buttons = 0u;
    std::int8_t stickX = 0;
    std::int8_t stickY = 0;
    std::uint8_t stocksP0 = 3u;
    bool whispyBlow = false;
    bool hasItem = false;
    std::uint8_t pausingPort = 0u;
    std::uint64_t epochMs = 1000u;
};

void ApplyFrame(FakeRdram& ram, const FrameSpec& f)
{
    ram.WriteU8(0x800A4AD0u, f.screen);
    ram.WriteS32(0x8003B940u, f.rngSeed);
    ram.WriteU32(0x800A50E8u, kMi);
    ram.WriteU8(kMi + 0x01u, 0x06u); // Dream Land
    ram.WriteU8(kMi + 0x11u, f.status);
    ram.WriteS32(kMi + 0x00u, f.rngSeed);
    ram.WriteU8(0x800A4AE2u, f.matchWasReset);

    for (int p = 0; p < 4; ++p)
    {
        const std::uint32_t pb = kMi + 0x20u + static_cast<std::uint32_t>(p) * 0x74u;
        ram.WriteU8(pb + 0x02u, (p == 0) ? 0u : 2u);
        ram.WriteU8(pb + 0x0Bu, (p == 0) ? f.stocksP0 : 0u);
        if (p == 0 && f.spawned)
        {
            ram.WriteU32(pb + 0x58u, 0x80210000u);
            ram.WriteU32(0x80210000u + 0x84u, 0x80220000u);
            ram.WriteU16(0x80220000u + 0x01BCu, f.buttons);
            ram.WriteU8(0x80220000u + 0x01C2u, static_cast<std::uint8_t>(f.stickX));
            ram.WriteU8(0x80220000u + 0x01C3u, static_cast<std::uint8_t>(f.stickY));
            ram.WriteU32(0x80220000u + 0x0024u, 0x0010u + static_cast<std::uint32_t>(f.buttons & 7u));
        }
        else
        {
            ram.WriteU32(pb + 0x58u, 0u);
        }
        const std::uint32_t dev = 0x80045228u + static_cast<std::uint32_t>(p) * 10u;
        ram.WriteU16(dev + 0x02u, f.buttons);
        ram.WriteU8(dev + 0x08u, static_cast<std::uint8_t>(f.stickX));
        ram.WriteU8(dev + 0x09u, static_cast<std::uint8_t>(f.stickY));
    }

    ram.WriteU8(0x801317E4u, f.pausingPort);
    ram.WriteU32(0x801313FCu, f.whispyBlow ? 1u : 0u);
    ram.WriteS32(0x801313E0u, f.whispyBlow ? 1 : -1);

    if (f.hasItem)
    {
        ram.WriteU32(0x80046A20u + 4u * 4u, 0x80240000u);
        ram.WriteU32(0x80240000u + 0x04u, 0u);
        ram.WriteU32(0x80240000u + 0x74u, 0x80250000u);
        ram.WriteU32(0x80240000u + 0x84u, 0x80260000u);
        ram.WriteS32(0x80260000u + 0x0Cu, 12);
        ram.WriteF32(0x80250000u + 0x1Cu, 200.0f);
        ram.WriteF32(0x80250000u + 0x20u, 300.0f);
        ram.WriteF32(0x80250000u + 0x24u, 0.0f);
        ram.WriteF32(0x80250000u + 0x40u, 1.0f);
        ram.WriteF32(0x80250000u + 0x44u, 1.0f);
    }
    else
    {
        ram.WriteU32(0x80046A20u + 4u * 4u, 0u);
    }
}

std::vector<rmgk::replay::smash64::FinishedMatch> RunLinear(
    const std::vector<FrameSpec>& timeline)
{
    using namespace rmgk::replay::smash64;
    FakeRdram ram;
    auto rec = std::make_unique<Smash64Recorder>(1024u);
    std::vector<FinishedMatch> out;
    rec->StartSession(
        {true, "Super Smash Bros. (U) [!]", "test-client"}, {},
        [&](FinishedMatch m) { out.push_back(std::move(m)); });
    for (const FrameSpec& f : timeline)
    {
        ApplyFrame(ram, f);
        rec->StepFrame(ram.View(), f.epochMs);
    }
    rec->StopSession(ram.View());
    return out;
}

void AssertMatchesByteIdentical(
    const std::vector<rmgk::replay::smash64::FinishedMatch>& a,
    const std::vector<rmgk::replay::smash64::FinishedMatch>& b)
{
    CHECK(a.size() == b.size());
    const std::size_t n = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i)
    {
        CHECK(a[i].header.recordedAtEpochMillis == b[i].header.recordedAtEpochMillis);
        CHECK(a[i].header.goodName == b[i].header.goodName);
        CHECK(Flatten(a[i]) == Flatten(b[i]));
    }
}

void TestRollbackAcrossGoAndPauseAndZeroAlloc()
{
    using namespace rmgk::replay::smash64;

    // Canonical timeline: CSS -> 3 countdown -> 2 ongoing -> 2 pause -> 2 ongoing -> normal end.
    std::vector<FrameSpec> canonical = {
        {.screen = 0x10u, .status = 0u, .rngSeed = 10, .epochMs = 100},
        {.screen = 0x16u, .status = 0u, .rngSeed = 10, .buttons = 1, .epochMs = 200}, // cd 0
        {.screen = 0x16u, .status = 0u, .rngSeed = 11, .buttons = 2, .epochMs = 216}, // cd 1
        {.screen = 0x16u, .status = 0u, .rngSeed = 12, .buttons = 3, .epochMs = 232}, // cd 2
        {.screen = 0x16u, .status = 1u, .rngSeed = 13, .buttons = 4, .epochMs = 248}, // GO frame 0
        {.screen = 0x16u, .status = 1u, .rngSeed = 14, .buttons = 5, .epochMs = 264}, // frame 1
        {.screen = 0x16u, .status = 2u, .rngSeed = 14, .buttons = 6, .pausingPort = 0, .epochMs = 280}, // pause 0
        {.screen = 0x16u, .status = 3u, .rngSeed = 14, .buttons = 7, .pausingPort = 0, .epochMs = 296}, // pause 1
        {.screen = 0x16u, .status = 1u, .rngSeed = 15, .buttons = 8, .epochMs = 312}, // frame 2
        {.screen = 0x16u, .status = 1u, .rngSeed = 16, .buttons = 9, .epochMs = 328}, // frame 3
        {.screen = 0x16u, .status = 5u, .rngSeed = 16, .stocksP0 = 2, .epochMs = 344}, // end
    };
    const auto expected = RunLinear(canonical);
    CHECK(expected.size() == 1u);

    FakeRdram ram;
    auto rb = std::make_unique<RollbackRecorder>(1024u);
    std::vector<FinishedMatch> got;
    rb->StartSession(
        {true, "Super Smash Bros. (U) [!]", "test-client"}, {},
        [&](FinishedMatch m) { got.push_back(std::move(m)); });

    // Arm strict zero-allocation guard across ALL OnRollbackFrame & OnRollbackLoad calls!
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    // Run through GO (frames 0..5), then roll back ACROSS GO to frame 2 (mid-countdown)!
    for (int f = 0; f <= 5; ++f)
    {
        ApplyFrame(ram, canonical[static_cast<std::size_t>(f)]);
        rb->OnRollbackFrame(f, ram.View(), canonical[static_cast<std::size_t>(f)].epochMs);
    }
    rb->OnRollbackLoad(2, ram.View()); // rewind across GO back to countdown frame 1!

    // Re-simulate frames 3..8 (through GO and pause), then roll back ACROSS pause to frame 6!
    for (int f = 3; f <= 8; ++f)
    {
        FrameSpec spec = canonical[static_cast<std::size_t>(f)];
        if (f == 7) { spec.buttons = 0xBEEFu; } // speculative wrong pause input
        ApplyFrame(ram, spec);
        rb->OnRollbackFrame(f, ram.View(), spec.epochMs);
    }
    rb->OnRollbackLoad(6, ram.View()); // rewind into middle of pause (pauseIndex must rewind!)

    // Re-simulate canonical frames 7..10 (including speculative MatchEnd on frame 10 -> zero alloc!).
    for (int f = 7; f <= 10; ++f)
    {
        ApplyFrame(ram, canonical[static_cast<std::size_t>(f)]);
        rb->OnRollbackFrame(f, ram.View(), canonical[static_cast<std::size_t>(f)].epochMs);
    }
    CHECK(got.empty()); // not delivered until confirmed!

    rmgk::replay::test::SetAllocFailureCountdown(-1);
    rb->OnRollbackConfirmed(10);
    CHECK(got.size() == 1u && rb->MissingCheckpointCount() == 0u);
    AssertMatchesByteIdentical(got, expected);
}

void TestRollbackAcrossMatchEndAndMatchOpenZeroAlloc()
{
    using namespace rmgk::replay::smash64;

    // Canonical: CSS (0) -> open+cd0 (1) -> cd1 (2) -> GO f0 (3) -> f1 (4) -> f2 (5) -> end (6).
    std::vector<FrameSpec> canonical = {
        {.screen = 0x10u, .status = 0u, .rngSeed = 50, .epochMs = 500},
        {.screen = 0x16u, .status = 0u, .rngSeed = 50, .buttons = 10, .epochMs = 516},
        {.screen = 0x16u, .status = 0u, .rngSeed = 51, .buttons = 20, .epochMs = 532},
        {.screen = 0x16u, .status = 1u, .rngSeed = 52, .buttons = 30, .epochMs = 548},
        {.screen = 0x16u, .status = 1u, .rngSeed = 53, .buttons = 40, .epochMs = 564},
        {.screen = 0x16u, .status = 1u, .rngSeed = 54, .buttons = 50, .epochMs = 580},
        {.screen = 0x16u, .status = 5u, .rngSeed = 54, .stocksP0 = 1, .epochMs = 596},
    };
    const auto expected = RunLinear(canonical);
    CHECK(expected.size() == 1u);

    FakeRdram ram;
    auto rb = std::make_unique<RollbackRecorder>(1024u);
    std::vector<FinishedMatch> got;
    rb->StartSession(
        {true, "Super Smash Bros. (U) [!]", "test-client"}, {},
        [&](FinishedMatch m) { got.push_back(std::move(m)); });

    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    // 1. Speculatively open match on frame 1..2, then roll back ACROSS match open to frame 0!
    for (int f = 0; f <= 2; ++f)
    {
        FrameSpec spec = canonical[static_cast<std::size_t>(f)];
        if (f >= 1) { spec.buttons = 0xDEADu; }
        ApplyFrame(ram, spec);
        rb->OnRollbackFrame(f, ram.View(), spec.epochMs);
    }
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::Recording);
    rb->OnRollbackLoad(0, ram.View()); // discard speculative match open!
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch && got.empty());

    // 2. Re-open and run to frame 4, then speculatively END early on frame 5!
    for (int f = 1; f <= 4; ++f)
    {
        ApplyFrame(ram, canonical[static_cast<std::size_t>(f)]);
        rb->OnRollbackFrame(f, ram.View(), canonical[static_cast<std::size_t>(f)].epochMs);
    }
    FrameSpec earlyEnd = canonical[5];
    earlyEnd.status = 5u;
    earlyEnd.stocksP0 = 0u;
    ApplyFrame(ram, earlyEnd);
    rb->OnRollbackFrame(5, ram.View(), earlyEnd.epochMs); // speculative MatchEnd!
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch && got.empty());

    // 3. Roll back ACROSS MatchEnd to frame 4 (re-attaches unrenumbered buffer + swapped refs with 0 alloc!).
    rb->OnRollbackLoad(4, ram.View());
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::Recording && got.empty());

    // Re-simulate canonical frames 5 and 6 (finalizes again at frame 6).
    for (int f = 5; f <= 6; ++f)
    {
        ApplyFrame(ram, canonical[static_cast<std::size_t>(f)]);
        rb->OnRollbackFrame(f, ram.View(), canonical[static_cast<std::size_t>(f)].epochMs);
    }
    CHECK(got.empty());

    rmgk::replay::test::SetAllocFailureCountdown(-1);
    rb->OnRollbackConfirmed(5); // < 6: must NOT deliver yet, AND retains checkpoint 5!
    CHECK(got.empty());
    rb->OnRollbackConfirmed(6); // == 6: delivers once with single countdown renumbering!
    CHECK(got.size() == 1u && rb->MissingCheckpointCount() == 0u);
    AssertMatchesByteIdentical(got, expected);

    // Loading confirmedFrame itself (6) must still find the retained checkpoint!
    rb->OnRollbackLoad(6, ram.View());
    CHECK(rb->MissingCheckpointCount() == 0u);
}

void TestRollbackAcrossSceneCaptureGenerationFallback()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram8(0x00800000u);
    auto rb = std::make_unique<RollbackRecorder>(64u);
    std::vector<FinishedMatch> got;
    std::vector<std::string> warnings;
    rb->StartSession(
        {true, "SmashRemix2.0.1", "t"}, {},
        [&](FinishedMatch m) { got.push_back(std::move(m)); },
        [&](std::string_view w) { warnings.emplace_back(w); });

    // Frame 0: CSS.
    FrameSpec f0{.screen = 0x10u, .status = 7u, .rngSeed = 100};
    ApplyFrame(ram8, f0);
    rb->OnRollbackFrame(0, ram8.View(), 10u);

    // Frame 1: 0x16 switch #1 captures sceneRemixBuf gen 1 with previous_stock_count = 0x04
    // (status 7 so match hasn't opened yet).
    FrameSpec f1{.screen = 0x16u, .status = 7u, .rngSeed = 100};
    ApplyFrame(ram8, f1);
    ram8.WordAt(0x8050CD54u) = 0x0404FFFFu;
    rb->OnRollbackFrame(1, ram8.View(), 20u);

    // Frame 2: speculative bounce to CSS, then Frame 3: speculative 0x16 switch #2 overwrites
    // sceneRemixBuf to gen 2 with previous_stock_count = 0x09!
    ApplyFrame(ram8, f0);
    rb->OnRollbackFrame(2, ram8.View(), 30u);
    ApplyFrame(ram8, f1);
    ram8.WordAt(0x8050CD54u) = 0x0909FFFFu;
    rb->OnRollbackFrame(3, ram8.View(), 40u);

    // Roll back to Frame 1 (restores pendingScene with gen 1 while sceneRemixBuf is gen 2!).
    rb->OnRollbackLoad(1, ram8.View());

    // Frame 2 opens match with live RDRAM previous_stock_count = 0x05 -> MUST warn and fall
    // back to captureSource = 1 reading live 0x05 (NOT gen 2's 0x09)!
    FrameSpec fOpen{.screen = 0x16u, .status = 1u, .rngSeed = 100};
    ApplyFrame(ram8, fOpen);
    ram8.WordAt(0x8050CD54u) = 0x0505FFFFu;
    rb->OnRollbackFrame(2, ram8.View(), 50u);

    FrameSpec fEnd{.screen = 0x16u, .status = 5u, .rngSeed = 100};
    ApplyFrame(ram8, fEnd);
    rb->OnRollbackFrame(3, ram8.View(), 60u);
    rb->OnRollbackConfirmed(3);

    CHECK(got.size() == 1u && warnings.size() == 1u && rb->MissingCheckpointCount() == 0u);
    if (got.size() == 1u)
    {
        const auto bytes = Flatten(got[0]);
        std::array<std::uint16_t, 256> sizes{};
        const std::uint8_t cnt = bytes[1];
        std::size_t pos = 2u;
        for (std::uint8_t i = 0; i < cnt; ++i)
        {
            sizes[bytes[pos]] = ReadLe16(bytes.data() + pos + 1u);
            pos += 3u;
        }
        bool checkedKind2 = false;
        while (pos < bytes.size())
        {
            const std::uint8_t code = bytes[pos];
            const std::uint8_t* p = bytes.data() + pos + 1u;
            if (code == 0x0Fu && p[0] == 2u)
            {
                CHECK(p[1] == 1u); // captureSource = 1 (live fallback on generation mismatch!)
                CHECK(ReadLe32(p + 0x0Cu + 10u * 4u) == 0x05u); // live 0x05, NOT gen 2's 0x09!
                checkedKind2 = true;
            }
            pos += 1u + sizes[code];
        }
        CHECK(checkedKind2);
    }
}

void TestMissingCheckpointRingWraparoundAndRecovery()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    auto rb = std::make_unique<RollbackRecorder>(256u);
    std::vector<FinishedMatch> got;
    std::vector<std::string> warnings;
    rb->StartSession(
        {true, "Super Smash Bros. (U) [!]", "t"}, {},
        [&](FinishedMatch m) { got.push_back(std::move(m)); },
        [&](std::string_view w) { warnings.emplace_back(w); });

    // Run 80 frames (wraps the 64-entry ring past frame 0..15).
    for (int f = 0; f < 80; ++f)
    {
        FrameSpec spec{.screen = 0x16u, .status = 1u, .rngSeed = 100 + f, .epochMs = 1000u + static_cast<std::uint64_t>(f)};
        ApplyFrame(ram, spec);
        rb->OnRollbackFrame(f, ram.View(), spec.epochMs);
    }
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::Recording);
    CHECK(rb->MissingCheckpointCount() == 0u);

    // Loading evicted frame 5 must increment MissingCheckpointCount, warn, and enter WaitingForNextMatch!
    rb->OnRollbackLoad(5, ram.View());
    CHECK(rb->MissingCheckpointCount() == 1u && warnings.size() == 1u);
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch && got.empty());

    // Ongoing frames ignored in WaitingForNextMatch; status 5 returns to WaitingForMatch;
    // next match opens and records cleanly!
    FrameSpec fMid{.screen = 0x16u, .status = 1u, .rngSeed = 200};
    ApplyFrame(ram, fMid);
    rb->OnRollbackFrame(6, ram.View(), 2000u);
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::WaitingForNextMatch);

    FrameSpec fEnd1{.screen = 0x16u, .status = 5u, .rngSeed = 200};
    ApplyFrame(ram, fEnd1);
    rb->OnRollbackFrame(7, ram.View(), 2016u);
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch);

    FrameSpec fNew{.screen = 0x16u, .status = 1u, .rngSeed = 300};
    ApplyFrame(ram, fNew);
    rb->OnRollbackFrame(8, ram.View(), 2032u);
    CHECK(rb->CurrentPhase() == Smash64Recorder::Phase::Recording);

    FrameSpec fEnd2{.screen = 0x16u, .status = 5u, .rngSeed = 300};
    ApplyFrame(ram, fEnd2);
    rb->OnRollbackFrame(9, ram.View(), 2048u);
    rb->OnRollbackSessionReset();
    CHECK(got.size() == 1u && rb->MissingCheckpointCount() == 1u);
}

void TestRandomizedRollbackSchedulesByteIdentical()
{
    using namespace rmgk::replay::smash64;

    for (std::uint32_t seed = 1u; seed <= 60u; ++seed)
    {
        std::mt19937 rng(seed * 2654435761u);

        // Build a 140-frame multi-match canonical timeline exercising every event type.
        std::vector<FrameSpec> canonical;
        canonical.reserve(140u);
        int m = 0;
        while (canonical.size() < 140u)
        {
            const int cssLen = 12 + static_cast<int>(rng() % 5u);
            for (int i = 0; i < cssLen && canonical.size() < 140u; ++i)
            {
                canonical.push_back({
                    .screen = 0x10u,
                    .status = 0u,
                    .rngSeed = static_cast<std::int32_t>(seed * 1000u + canonical.size()),
                    .epochMs = 10000u + canonical.size() * 16u,
                });
            }
            const int preSpawn = static_cast<int>(rng() % 3u);
            for (int i = 0; i < preSpawn && canonical.size() < 140u; ++i)
            {
                canonical.push_back({
                    .screen = 0x16u,
                    .status = 0u,
                    .spawned = false,
                    .rngSeed = static_cast<std::int32_t>(seed * 1000u + canonical.size()),
                    .epochMs = 10000u + canonical.size() * 16u,
                });
            }
            const int cdLen = static_cast<int>(rng() % 5u);
            for (int i = 0; i < cdLen && canonical.size() < 140u; ++i)
            {
                canonical.push_back({
                    .screen = 0x16u,
                    .status = 0u,
                    .spawned = true,
                    .rngSeed = static_cast<std::int32_t>(seed * 1000u + canonical.size()),
                    .buttons = static_cast<std::uint16_t>(rng() & 0xFFFFu),
                    .stickX = static_cast<std::int8_t>(rng() % 120 - 60),
                    .stickY = static_cast<std::int8_t>(rng() % 120 - 60),
                    .epochMs = 10000u + canonical.size() * 16u,
                });
            }
            const int playLen = 10 + static_cast<int>(rng() % 12u);
            for (int i = 0; i < playLen && canonical.size() < 140u; ++i)
            {
                const bool isPause = (i >= 3 && i <= 5 && ((rng() % 3u) == 0u));
                canonical.push_back({
                    .screen = 0x16u,
                    .status = static_cast<std::uint8_t>(isPause ? (2u + static_cast<unsigned>(i & 1)) : 1u),
                    .spawned = true,
                    .rngSeed = static_cast<std::int32_t>(seed * 1000u + canonical.size()),
                    .buttons = static_cast<std::uint16_t>(rng() & 0xFFFFu),
                    .stickX = static_cast<std::int8_t>(rng() % 120 - 60),
                    .stickY = static_cast<std::int8_t>(rng() % 120 - 60),
                    .stocksP0 = static_cast<std::uint8_t>(1u + (rng() % 3u)),
                    .whispyBlow = (rng() % 4u) == 0u,
                    .hasItem = (rng() % 3u) == 0u,
                    .pausingPort = static_cast<std::uint8_t>(rng() % 4u),
                    .epochMs = 10000u + canonical.size() * 16u,
                });
            }
            if (canonical.size() < 140u)
            {
                const bool isReset = (m % 3 == 1);
                canonical.push_back({
                    .screen = 0x16u,
                    .status = static_cast<std::uint8_t>(isReset ? 7u : 5u),
                    .matchWasReset = static_cast<std::uint8_t>(isReset ? 1u : 0u),
                    .spawned = true,
                    .rngSeed = static_cast<std::int32_t>(seed * 1000u + canonical.size()),
                    .stocksP0 = static_cast<std::uint8_t>(rng() % 4u),
                    .epochMs = 10000u + canonical.size() * 16u,
                });
            }
            ++m;
        }

        const auto expected = RunLinear(canonical);

        // Drive RollbackRecorder with random rollbacks up to 10 frames within [confirmed, cur - 1],
        // injecting speculative mispredicted frames before rolling back to canonical truth!
        FakeRdram ram;
        auto rb = std::make_unique<RollbackRecorder>(1024u);
        std::vector<FinishedMatch> got;
        rb->StartSession(
            {true, "Super Smash Bros. (U) [!]", "test-client"}, {},
            [&](FinishedMatch fm) { got.push_back(std::move(fm)); });

        int confirmed = -1;
        int cur = 0;
        const int total = static_cast<int>(canonical.size());
        while (cur < total)
        {
            // Advance 1..4 frames, possibly with a speculative divergence if we plan to roll back.
            const bool doRollback = (cur > 0) && ((rng() % 3u) == 0u);
            if (doRollback)
            {
                const int maxDepth = std::min(10, cur - std::max(0, confirmed));
                if (maxDepth >= 1)
                {
                    const int depth = 1 + static_cast<int>(rng() % static_cast<std::uint32_t>(maxDepth));
                    const int specCount = 1 + static_cast<int>(rng() % 3u);
                    // Run 1..3 speculative mispredicted frames before rolling back!
                    for (int s = 0; s < specCount && cur + s < total; ++s)
                    {
                        FrameSpec bad = canonical[static_cast<std::size_t>(cur + s)];
                        bad.buttons ^= 0x55AAu;
                        bad.rngSeed ^= 0x123456;
                        if (s == specCount - 1 && (rng() % 3u) == 0u) { bad.status = 5u; } // speculative end!
                        ApplyFrame(ram, bad);
                        rb->OnRollbackFrame(cur + s, ram.View(), bad.epochMs);
                    }
                    const int loadFrame = cur - depth;
                    rb->OnRollbackLoad(loadFrame, ram.View());
                    // Re-simulate canonical frames loadFrame + 1 .. cur - 1.
                    for (int f = loadFrame + 1; f < cur; ++f)
                    {
                        ApplyFrame(ram, canonical[static_cast<std::size_t>(f)]);
                        rb->OnRollbackFrame(f, ram.View(), canonical[static_cast<std::size_t>(f)].epochMs);
                    }
                }
            }

            ApplyFrame(ram, canonical[static_cast<std::size_t>(cur)]);
            rb->OnRollbackFrame(cur, ram.View(), canonical[static_cast<std::size_t>(cur)].epochMs);
            if (cur >= 10)
            {
                confirmed = cur - 10;
                rb->OnRollbackConfirmed(confirmed);
            }
            ++cur;
        }
        rb->OnRollbackConfirmed(total - 1);
        rb->StopSession(ram.View());

        CHECK(rb->MissingCheckpointCount() == 0u);
        AssertMatchesByteIdentical(got, expected);
    }
}
} // namespace

int main()
{
    TestRollbackAcrossGoAndPauseAndZeroAlloc();
    TestRollbackAcrossMatchEndAndMatchOpenZeroAlloc();
    TestRollbackAcrossSceneCaptureGenerationFallback();
    TestMissingCheckpointRingWraparoundAndRecovery();
    TestRandomizedRollbackSchedulesByteIdentical();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_rollback_recorder: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_rollback_recorder: all checks passed\n");
    return EXIT_SUCCESS;
}
