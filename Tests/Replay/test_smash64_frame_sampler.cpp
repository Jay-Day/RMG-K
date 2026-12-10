/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

    void WriteU16(std::uint32_t addr, std::uint16_t v)
    {
        std::uint32_t& w = this->WordAt(addr);
        const unsigned shift = ((addr & 2u) == 0u) ? 16u : 0u;
        w = (w & ~(0xFFFFu << shift)) | (static_cast<std::uint32_t>(v) << shift);
    }

    void WriteU8(std::uint32_t addr, std::uint8_t v)
    {
        std::uint32_t& w = this->WordAt(addr);
        const unsigned shift = (3u - (addr & 3u)) * 8u;
        w = (w & ~(0xFFu << shift)) | (static_cast<std::uint32_t>(v) << shift);
    }

  private:
    std::vector<std::uint32_t> words_;
};

void SetupFighter(FakeRdram& ram, std::uint32_t mi, int port, std::uint32_t gobj, std::uint32_t ps,
                  std::uint8_t slotType, std::uint8_t charId, std::uint16_t processedBtns,
                  std::int8_t processedSx, std::int8_t processedSy)
{
    const std::uint32_t pBase = mi + 0x20u + static_cast<std::uint32_t>(port) * 0x74u;
    ram.WriteU8(pBase + 0x02u, slotType);
    ram.WriteU8(pBase + 0x03u, charId);
    ram.WriteU8(pBase + 0x0Bu, 3u); // stocks
    ram.WriteU32(pBase + 0x58u, gobj);
    if (gobj != 0u) { ram.WriteU32(gobj + 0x84u, ps); }
    if (ps != 0u)
    {
        ram.WriteU32(ps + 0x24u, 10u); // actionState
        ram.WriteU16(ps + 0x1BCu, processedBtns);
        ram.WriteU8(ps + 0x1C2u, static_cast<std::uint8_t>(processedSx));
        ram.WriteU8(ps + 0x1C3u, static_cast<std::uint8_t>(processedSy));
    }
}

void WriteRawController(FakeRdram& ram, int port, std::uint16_t btns, std::int8_t sx, std::int8_t sy)
{
    const std::uint32_t base = 0x80045228u + static_cast<std::uint32_t>(port) * 0x0Au;
    ram.WriteU16(base + 0x00u, btns);
    ram.WriteU8(base + 0x08u, static_cast<std::uint8_t>(sx));
    ram.WriteU8(base + 0x09u, static_cast<std::uint8_t>(sy));
}

void TestRmgrWriterTruncateAndPatch()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    RmgrWriter w;
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
    const std::size_t afterPayloads = w.Size();
    CHECK(afterPayloads == 44u);

    CHECK(WriteRngSeed(w, 0, 12345));
    const std::size_t afterSeed = w.Size();
    CHECK(w.PatchS32At(afterPayloads + 1u, -7));
    CHECK(ReadLeS32(w.CopyBytes().data() + afterPayloads + 1u) == -7);

    // Truncating past MatchEnd clears hasMatchEnd while preserving EventPayloads.
    CHECK(w.WriteMatchEnd({0, MatchEndReason::Normal}));
    w.TruncateTo(afterSeed);
    CHECK(w.Size() == afterSeed);
    CHECK(WriteRngSeed(w, 1, 99999)); // extension table still active
    const auto detached = w.Detach();
    CHECK(!detached.hasMatchEnd);

    // Truncating into EventPayloads clears EventPayloads and extension declarations.
    w.Reset();
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
    w.TruncateTo(10u);
    CHECK(!WriteRngSeed(w, 0, 1));
    CHECK(w.Failed());
}

void TestHasAllValidSeatedFighters()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    // All 4 ports empty (slotType = 2) -> false.
    for (int p = 0; p < 4; ++p)
    {
        SetupFighter(ram, kMi, p, 0u, 0u, 2u, 0u, 0u, 0, 0);
    }
    CHECK(!HasAllValidSeatedFighters(ram.View(), kMi));

    // Port 0 seated with no fighter yet -> false.
    SetupFighter(ram, kMi, 0, 0u, 0u, 0u, 0u, 0u, 0, 0);
    CHECK(!HasAllValidSeatedFighters(ram.View(), kMi));

    // Port 0 ready, port 1 seated without fighter -> false.
    SetupFighter(ram, kMi, 0, 0x80210000u, 0x80220000u, 0u, 0u, 0u, 0, 0);
    SetupFighter(ram, kMi, 1, 0x80211000u, 0u, 1u, 9u, 0u, 0, 0);
    CHECK(!HasAllValidSeatedFighters(ram.View(), kMi));

    // Both seated ports ready -> true.
    SetupFighter(ram, kMi, 1, 0x80211000u, 0x80222000u, 1u, 9u, 0u, 0, 0);
    CHECK(HasAllValidSeatedFighters(ram.View(), kMi));

    // Out-of-range matchInfoPtr -> false.
    CHECK(!HasAllValidSeatedFighters(ram.View(), 0x803FFFF0u));
}

void TestGameplaySamplingRenumberingAndZeroAlloc()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    MatchInfo mi{};
    mi.matchInfoPtr = kMi;
    mi.stageId = 0x06u; // Dream Land

    for (int p = 0; p < 4; ++p) { SetupFighter(ram, kMi, p, 0u, 0u, 2u, 0u, 0u, 0, 0); }
    // Port 0 and Port 1 seated; raw device inputs differ from processed FTStruct inputs.
    SetupFighter(ram, kMi, 0, 0x80210000u, 0x80220000u, 0u, 0u, 0x1111u, 11, -11);
    SetupFighter(ram, kMi, 1, 0x80211000u, 0x80222000u, 0u, 9u, 0x2222u, 22, -22);
    WriteRawController(ram, 0, 0xAAA0u, -50, 60);
    WriteRawController(ram, 1, 0xBBB0u, 70, -80);

    // One free item on gGCCommonLinks[4] and Dream Land Whispy blowing right.
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80240000u);
    ram.WriteU8(0x80240000u + 0x0Cu, 4u);
    ram.WriteU32(0x80240000u + 0x74u, 0x80250000u);
    ram.WriteU32(0x80240000u + 0x84u, 0x80260000u);
    ram.WriteF32(0x80250000u + 0x1Cu, 200.0f);
    ram.WriteF32(0x80250000u + 0x40u, 1.0f);
    ram.WriteF32(0x80250000u + 0x44u, 1.0f);
    ram.WriteS32(0x80260000u + 0x0Cu, 7);
    ram.WriteU8(0x80131416u, 4u); // Whispy blowing
    ram.WriteU8(0x8013141Au, 1u); // right
    ram.WriteS32(0x8003B940u, 1001);

    RmgrWriter w;
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads)); // allocates first 256 KiB slab once
    const std::size_t eventsStart = w.Size();

    FrameTrackState track{};
    track.pauseIndex = 5u; // verify GO resets pauseIndex to 0
    CountdownRefList cdRefs(64u);
    std::array<ItemObject, kMaxItemObjects> itemScratch{};

    // Prove ZERO heap allocations inside RecordGameplayFrame once the slab is allocated!
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    // Countdown frame 0 (provisional 0 -> final -2): 2 Input + 2 State + 1 RngSeed + 1 Item + 1 Hazard = 7 events.
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, true, track, cdRefs, itemScratch));
    CHECK(track.countdownCount == 1 && track.frameNumber == 0 && !track.countdownEnded);
    CHECK(cdRefs.Count() == 7u);

    // Countdown frame 1 (provisional 1 -> final -1): same seed (omitted), Whispy off (omitted) -> 2 Input + 2 State + 1 Item = 5 events.
    ram.WriteU8(0x80131416u, 1u);
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, true, track, cdRefs, itemScratch));
    CHECK(track.countdownCount == 2 && cdRefs.Count() == 12u);

    // Ongoing frame 0 (GO): raw device input STILL used; seed changes -> emitted; no countdown refs added.
    ram.WriteS32(0x8003B940u, 2002);
    ram.WriteU32(0x800466F0u + 4u * 4u, 0u); // no items
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, false, track, cdRefs, itemScratch));
    CHECK(track.countdownEnded && track.frameNumber == 1 && track.pauseIndex == 0u && cdRefs.Count() == 12u);

    // Ongoing frame 1: processed FTStruct inputs used; same seed (omitted).
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, false, track, cdRefs, itemScratch));
    CHECK(track.frameNumber == 2 && cdRefs.Count() == 12u);

    // Renumber countdown frames (and verify idempotence by calling twice).
    CHECK(ApplyCountdownRenumbering(w, cdRefs.Span(), track.countdownCount));
    CHECK(ApplyCountdownRenumbering(w, cdRefs.Span(), track.countdownCount));

    rmgk::replay::test::SetAllocFailureCountdown(-1);

    // Walk emitted events and verify exact frame numbers & raw-vs-processed buttons.
    const std::vector<std::uint8_t> bytes = w.CopyBytes();
    std::array<std::uint16_t, 256> sizes{};
    sizes[0x03] = 9; sizes[0x04] = 71; sizes[0x06] = 33; sizes[0x07] = 5; sizes[0x0C] = 8;

    struct SeenEvent { std::uint8_t code; std::int32_t frame; std::uint16_t buttons; };
    std::vector<SeenEvent> seen;
    for (std::size_t off = eventsStart; off < bytes.size(); )
    {
        const std::uint8_t code = bytes[off];
        const std::uint16_t sz = sizes[code];
        CHECK(sz != 0u && off + 1u + sz <= bytes.size());
        const std::int32_t fr = ReadLeS32(bytes.data() + off + 1u);
        const std::uint16_t btns = (code == 0x03u) ? ReadLe16(bytes.data() + off + 1u + 5u) : 0u;
        seen.push_back({code, fr, btns});
        off += 1u + sz;
    }

    // Total events: 7 (frame -2) + 5 (frame -1) + 5 (frame 0) + 4 (frame 1) = 21.
    CHECK(seen.size() == 21u);
    if (seen.size() == 21u)
    {
        for (std::size_t i = 0; i < 7u; ++i) { CHECK(seen[i].frame == -2); }
        CHECK(seen[0].code == 0x03u && seen[0].buttons == 0xAAA0u); // raw p0 during countdown
        CHECK(seen[2].code == 0x03u && seen[2].buttons == 0xBBB0u); // raw p1 during countdown
        CHECK(seen[4].code == 0x0Cu && seen[5].code == 0x06u && seen[6].code == 0x07u);

        for (std::size_t i = 7u; i < 12u; ++i) { CHECK(seen[i].frame == -1); }
        CHECK(seen[11].code == 0x06u);

        for (std::size_t i = 12u; i < 17u; ++i) { CHECK(seen[i].frame == 0); }
        CHECK(seen[12].code == 0x03u && seen[12].buttons == 0xAAA0u); // raw p0 at frame 0!
        CHECK(seen[16].code == 0x0Cu);

        for (std::size_t i = 17u; i < 21u; ++i) { CHECK(seen[i].frame == 1); }
        CHECK(seen[17].code == 0x03u && seen[17].buttons == 0x1111u); // processed p0 at frame 1!
        CHECK(seen[19].code == 0x03u && seen[19].buttons == 0x2222u); // processed p1 at frame 1!
    }
}

void TestCountdownRefOverflowAndPauseFrame()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    MatchInfo mi{};
    mi.matchInfoPtr = kMi;
    for (int p = 0; p < 4; ++p) { SetupFighter(ram, kMi, p, 0u, 0u, 2u, 0u, 0u, 0, 0); }
    SetupFighter(ram, kMi, 0, 0x80210000u, 0x80220000u, 0u, 0u, 0u, 0, 0);
    SetupFighter(ram, kMi, 1, 0x80211000u, 0x80222000u, 0u, 9u, 0u, 0, 0);

    // Capacity 3 cannot hold 2 Input + 2 State + 1 RngSeed -> must warn, fail writer, and not grow.
    RmgrWriter w;
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
    FrameTrackState track{};
    CountdownRefList tinyRefs(3u);
    std::array<ItemObject, kMaxItemObjects> items{};
    std::vector<std::string> warnings;
    const bool ok = RecordGameplayFrame(
        w, ram.View(), RomVariant::VanillaNa, mi, true, track, tinyRefs, items,
        [&](std::string_view msg) { warnings.emplace_back(msg); });
    CHECK(!ok && w.Failed() && tinyRefs.Count() == 3u && warnings.size() == 1u);

    // RecordPauseFrame writes all 4 ports (including unseated ports) with raw controller devices.
    w.Reset();
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
    const std::size_t pStart = w.Size();
    ram.WriteU8(0x801317E4u, 2u); // pausingPort = 2
    for (int p = 0; p < 4; ++p)
    {
        WriteRawController(ram, p, static_cast<std::uint16_t>(0x1000u + p),
                           static_cast<std::int8_t>(10 + p), static_cast<std::int8_t>(-10 - p));
    }
    CHECK(RecordPauseFrame(w, ram.View(), RomVariant::VanillaNa, 42, 7u));
    const std::vector<std::uint8_t> pb = w.CopyBytes();
    CHECK(pb.size() == pStart + 4u * (1u + 14u));
    for (std::size_t p = 0; p < 4u; ++p)
    {
        const std::uint8_t* ev = pb.data() + pStart + p * 15u;
        CHECK(ev[0] == 0x0Du);
        CHECK(ReadLeS32(ev + 1u + 0x00) == 42);
        CHECK(ReadLeS32(ev + 1u + 0x04) == 7);
        CHECK(ev[1u + 0x08] == static_cast<std::uint8_t>(p));
        CHECK(ReadLe16(ev + 1u + 0x09) == static_cast<std::uint16_t>(0x1000u + p));
        CHECK(static_cast<std::int8_t>(ev[1u + 0x0B]) == static_cast<std::int8_t>(10 + p));
        CHECK(static_cast<std::int8_t>(ev[1u + 0x0C]) == static_cast<std::int8_t>(-10 - p));
        CHECK(ev[1u + 0x0D] == 2u);
    }
}
} // namespace

int main()
{
    TestRmgrWriterTruncateAndPatch();
    TestHasAllValidSeatedFighters();
    TestGameplaySamplingRenumberingAndZeroAlloc();
    TestCountdownRefOverflowAndPauseFrame();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_frame_sampler: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_frame_sampler: all checks passed\n");
    return EXIT_SUCCESS;
}
