#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <vector>

namespace
{
static_assert(!std::is_copy_constructible_v<rmgk::replay::smash64::CountdownRefList>);
static_assert(!std::is_copy_assignable_v<rmgk::replay::smash64::CountdownRefList>);
static_assert(!std::is_move_constructible_v<rmgk::replay::smash64::CountdownRefList>);
static_assert(!std::is_move_assignable_v<rmgk::replay::smash64::CountdownRefList>);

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

    rmgk::replay::RdramView ViewTruncated(std::size_t byteSize) const noexcept
    {
        return rmgk::replay::RdramView(this->words_.data(), byteSize);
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

void TestRmgrWriterSizeAndPatch()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    RmgrWriter w;
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
    const std::size_t afterPayloads = w.Size();
    CHECK(afterPayloads == 44u);

    CHECK(WriteRngSeed(w, 0, 12345));
    CHECK(w.Size() == afterPayloads + 9u);
    CHECK(w.PatchS32At(afterPayloads + 1u, -7));
    CHECK(ReadLeS32(w.CopyBytes().data() + afterPayloads + 1u) == -7);
}

void TestHasAllValidSeatedFighters()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    for (int p = 0; p < 4; ++p)
    {
        SetupFighter(ram, kMi, p, 0u, 0u, 2u, 0u, 0u, 0, 0);
    }
    CHECK(!HasAllValidSeatedFighters(ram.View(), kMi));

    SetupFighter(ram, kMi, 0, 0u, 0u, 0u, 0u, 0u, 0, 0);
    CHECK(!HasAllValidSeatedFighters(ram.View(), kMi));

    SetupFighter(ram, kMi, 0, 0x80210000u, 0x80220000u, 0u, 0u, 0u, 0, 0);
    SetupFighter(ram, kMi, 1, 0x80211000u, 0u, 1u, 9u, 0u, 0, 0);
    CHECK(!HasAllValidSeatedFighters(ram.View(), kMi));

    SetupFighter(ram, kMi, 1, 0x80211000u, 0x80222000u, 1u, 9u, 0u, 0, 0);
    CHECK(HasAllValidSeatedFighters(ram.View(), kMi));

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
    // Ports 0 (human) & 1 (CPU) seated; port 2 unseated BUT with a live FTStruct (must NOT be recorded!).
    SetupFighter(ram, kMi, 0, 0x80210000u, 0x80220000u, 0u, 0u, 0x1111u, 11, -11);
    SetupFighter(ram, kMi, 1, 0x80211000u, 0x80222000u, 1u, 9u, 0x2222u, 22, -22); // CPU slot (seated)
    SetupFighter(ram, kMi, 2, 0x80212000u, 0x80224000u, 2u, 3u, 0x3333u, 33, -33);
    WriteRawController(ram, 0, 0xAAA0u, -50, 60);
    WriteRawController(ram, 1, 0xBBB0u, 70, -80);

    // Two live objects across BOTH lists: one free Item (link 4) and one Weapon (link 5).
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80240000u);
    ram.WriteU8(0x80240000u + 0x0Cu, 4u);
    ram.WriteU32(0x80240000u + 0x74u, 0x80250000u);
    ram.WriteU32(0x80240000u + 0x84u, 0x80260000u);
    ram.WriteF32(0x80250000u + 0x1Cu, 200.0f);
    ram.WriteF32(0x80250000u + 0x40u, 1.0f);
    ram.WriteF32(0x80250000u + 0x44u, 1.0f);
    ram.WriteS32(0x80260000u + 0x0Cu, 7);

    ram.WriteU32(0x800466F0u + 5u * 4u, 0x80240100u);
    ram.WriteU8(0x80240100u + 0x0Cu, 5u);
    ram.WriteU32(0x80240100u + 0x74u, 0x80250100u);
    ram.WriteU32(0x80240100u + 0x84u, 0x80260100u);
    ram.WriteF32(0x80250100u + 0x1Cu, 5.0f);
    ram.WriteF32(0x80250100u + 0x40u, 2.0f);
    ram.WriteF32(0x80250100u + 0x44u, 2.0f);
    ram.WriteS32(0x80260100u + 0x0Cu, 2);

    ram.WriteU8(0x80131416u, 4u); // Whispy blowing
    ram.WriteU8(0x8013141Au, 1u); // right
    // First-frame seed == 0 must STILL emit RngSeed (proves !hasRecordedAnyFrame check).
    ram.WriteS32(0x8003B940u, 0);

    RmgrWriter w;
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads)); // allocates first 256 KiB slab once
    const std::size_t eventsStart = w.Size();

    FrameTrackState track{};
    track.pauseIndex = 5u; // verify GO resets pauseIndex to 0
    CountdownRefList cdRefs(64u);
    std::array<ItemObject, kMaxItemObjects> itemScratch{};

    // Prove no heap allocation inside RecordGameplayFrame once the slab is allocated.
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    // Countdown frame 0 (provisional 0 -> final -2): 2 Input + 2 State + 1 RngSeed(0) + 2 Item + 1 Hazard = 8 events.
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, true, track, cdRefs, itemScratch));
    CHECK(track.countdownCount == 1 && track.frameNumber == 0 && !track.countdownEnded);
    CHECK(cdRefs.Count() == 8u);

    // Countdown frame 1 (provisional 1 -> final -1): same seed 0 (omitted), Whispy off -> 2 Input + 2 State + 2 Item = 6 events.
    ram.WriteU8(0x80131416u, 1u);
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, true, track, cdRefs, itemScratch));
    CHECK(track.countdownCount == 2 && cdRefs.Count() == 14u);

    // Ongoing frame 0 (GO): raw device input STILL used; seed changes -> emitted; no countdown refs added.
    ram.WriteS32(0x8003B940u, 2002);
    ram.WriteU32(0x800466F0u + 4u * 4u, 0u);
    ram.WriteU32(0x800466F0u + 5u * 4u, 0u);
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, false, track, cdRefs, itemScratch));
    CHECK(track.countdownEnded && track.frameNumber == 1 && track.pauseIndex == 0u && cdRefs.Count() == 14u);

    // Ongoing frame 1: raw device input is read again (fv6) and the FTStruct processed input
    // (0x1111/0x2222) is NOT recorded; same seed (omitted).
    WriteRawController(ram, 0, 0xAAA1u, 5, 6);
    WriteRawController(ram, 1, 0xBBB1u, -7, -8);
    CHECK(RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, false, track, cdRefs, itemScratch));
    CHECK(track.frameNumber == 2 && cdRefs.Count() == 14u);

    // Renumber countdown frames (and verify idempotence by calling twice).
    CHECK(ApplyCountdownRenumbering(w, cdRefs.Span(), track.countdownCount));
    CHECK(ApplyCountdownRenumbering(w, cdRefs.Span(), track.countdownCount));

    rmgk::replay::test::SetAllocFailureCountdown(-1);

    const std::vector<std::uint8_t> bytes = w.CopyBytes();
    std::array<std::uint16_t, 256> sizes{};
    sizes[0x03] = 9; sizes[0x04] = 71; sizes[0x06] = 34; sizes[0x07] = 5; sizes[0x0C] = 8;

    struct SeenEvent { std::uint8_t code; std::int32_t frame; std::uint16_t buttons; std::int8_t sx; std::int8_t sy; std::uint8_t port; };
    std::vector<SeenEvent> seen;
    for (std::size_t off = eventsStart; off < bytes.size(); )
    {
        const std::uint8_t code = bytes[off];
        const std::uint16_t sz = sizes[code];
        CHECK(sz != 0u && off + 1u + sz <= bytes.size());
        const std::int32_t fr = ReadLeS32(bytes.data() + off + 1u);
        const std::uint16_t btns = (code == 0x03u) ? ReadLe16(bytes.data() + off + 1u + 5u) : 0u;
        const std::int8_t sx = (code == 0x03u) ? static_cast<std::int8_t>(bytes[off + 1u + 7u]) : std::int8_t{0};
        const std::int8_t sy = (code == 0x03u) ? static_cast<std::int8_t>(bytes[off + 1u + 8u]) : std::int8_t{0};
        const std::uint8_t port = (code == 0x03u || code == 0x04u) ? bytes[off + 1u + 4u] : 0xFFu;
        seen.push_back({code, fr, btns, sx, sy, port});
        off += 1u + sz;
    }

    // Total events: 8 (frame -2) + 6 (frame -1) + 5 (frame 0) + 4 (frame 1) = 23 (port 2 never emitted!).
    CHECK(seen.size() == 23u);
    for (const auto& ev : seen) { CHECK(ev.port != 2u); }
    if (seen.size() == 23u)
    {
        for (std::size_t i = 0; i < 8u; ++i) { CHECK(seen[i].frame == -2); }
        CHECK(seen[0].code == 0x03u && seen[0].buttons == 0xAAA0u);
        CHECK(seen[0].sx == -50 && seen[0].sy == 60);   // raw, not FTStruct 11/-11
        CHECK(seen[2].code == 0x03u && seen[2].buttons == 0xBBB0u);
        CHECK(seen[2].sx == 70 && seen[2].sy == -80);   // raw, not FTStruct 22/-22
        CHECK(seen[4].code == 0x0Cu && seen[5].code == 0x06u && seen[6].code == 0x06u && seen[7].code == 0x07u);

        for (std::size_t i = 8u; i < 14u; ++i) { CHECK(seen[i].frame == -1); }
        CHECK(seen[12].code == 0x06u && seen[13].code == 0x06u);

        for (std::size_t i = 14u; i < 19u; ++i) { CHECK(seen[i].frame == 0); }
        CHECK(seen[14].code == 0x03u && seen[14].buttons == 0xAAA0u);
        CHECK(seen[14].sx == -50 && seen[14].sy == 60);
        CHECK(seen[18].code == 0x0Cu);

        for (std::size_t i = 19u; i < 23u; ++i) { CHECK(seen[i].frame == 1); }
        CHECK(seen[19].code == 0x03u && seen[19].buttons == 0xAAA1u);
        CHECK(seen[19].sx == 5 && seen[19].sy == 6);    // raw, not FTStruct 11/-11
        // Port 1 is a CPU slot: its device state is recorded on an ongoing frame too.
        CHECK(seen[21].code == 0x03u && seen[21].port == 1u && seen[21].buttons == 0xBBB1u);
        CHECK(seen[21].sx == -7 && seen[21].sy == -8);  // raw, not FTStruct 22/-22
    }
}

void TestFailedControllerReadWritesZeros()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    // The view is truncated to 0x4524C (rounded down from the requested size), cutting port 3's
    // controller block (0x45246..0x4524F) mid-struct, so its stickX read fails too. The item link
    // table and Whispy addresses sit above the controller block and also fail harmlessly.
    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80010000u;
    MatchInfo mi{};
    mi.matchInfoPtr = kMi;
    for (int p = 0; p < 4; ++p) { SetupFighter(ram, kMi, p, 0u, 0u, 2u, 0u, 0u, 0, 0); }
    SetupFighter(ram, kMi, 0, 0x80018000u, 0x80019000u, 0u, 0u, 0x1111u, 11, -11);
    SetupFighter(ram, kMi, 3, 0x80018100u, 0x80019100u, 1u, 3u, 0x4444u, 44, -44);
    WriteRawController(ram, 0, 0x1234u, -33, 44);
    WriteRawController(ram, 3, 0x5678u, 99, -99); // present in RAM but unreadable via the view

    RmgrWriter w;
    CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
    const std::size_t eventsStart = w.Size();
    FrameTrackState track{};
    CountdownRefList refs(16u);
    std::array<ItemObject, kMaxItemObjects> items{};
    // Port 3 controller: base 0x45228 + 30 = 0x45246, stickY at +9 = 0x4524F; the view is cut there (rounded down to 0x4524C).
    const RdramView view = ram.ViewTruncated(0x4524Fu);
    CHECK(RecordGameplayFrame(w, view, RomVariant::VanillaNa, mi, false, track, refs, items));

    const std::vector<std::uint8_t> bytes = w.CopyBytes();
    std::array<std::uint16_t, 256> sizes{};
    sizes[0x03] = 9; sizes[0x04] = 71; sizes[0x06] = 34; sizes[0x07] = 5; sizes[0x0C] = 8;
    int inputs = 0;
    for (std::size_t off = eventsStart; off < bytes.size(); )
    {
        const std::uint8_t code = bytes[off];
        CHECK(sizes[code] != 0u);
        if (sizes[code] == 0u) { break; }
        if (code == 0x03u)
        {
            ++inputs;
            const std::uint8_t port = bytes[off + 1u + 4u];
            const std::uint16_t btns = ReadLe16(bytes.data() + off + 1u + 5u);
            const auto sx = static_cast<std::int8_t>(bytes[off + 1u + 7u]);
            const auto sy = static_cast<std::int8_t>(bytes[off + 1u + 8u]);
            if (port == 0u) { CHECK(btns == 0x1234u && sx == -33 && sy == 44); }
            else if (port == 3u) { CHECK(btns == 0u && sx == 0 && sy == 0); }
            else { CHECK(false); }
        }
        off += 1u + sizes[code];
    }
    CHECK(inputs == 2);
}

void TestErrorPathsDefaultCapOverflowAndPauseFrame()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    MatchInfo mi{};
    mi.matchInfoPtr = kMi;
    for (int p = 0; p < 4; ++p) { SetupFighter(ram, kMi, p, 0u, 0u, 2u, 0u, 0u, 0, 0); }
    SetupFighter(ram, kMi, 0, 0x80210000u, 0x80220000u, 0u, 0u, 0u, 0, 0);
    std::array<ItemObject, kMaxItemObjects> items{};

    // 1. Overflow at the default capacity (kMaxCountdownFrameRefs == 44400).
    {
        RmgrWriter w;
        CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
        CountdownRefList defaultRefs;
        CHECK(defaultRefs.Capacity() == kMaxCountdownFrameRefs);
        for (std::size_t i = 0; i < kMaxCountdownFrameRefs; ++i)
        {
            CHECK(defaultRefs.TryPush({static_cast<std::uint32_t>(i), 0}));
        }
        CHECK(!defaultRefs.TryPush({0u, 0}));

        FrameTrackState track{};
        std::vector<std::string> warnings;
        const bool ok = RecordGameplayFrame(
            w, ram.View(), RomVariant::VanillaNa, mi, true, track, defaultRefs, items,
            [&](std::string_view msg) { warnings.emplace_back(msg); });
        CHECK(!ok && w.Failed() && defaultRefs.Count() == kMaxCountdownFrameRefs && warnings.size() == 1u);
    }

    // 2. ReadRngSeed failure path (Unknown variant) fails writer.
    {
        RmgrWriter w;
        CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
        FrameTrackState track{};
        CountdownRefList refs(16u);
        CHECK(!RecordGameplayFrame(w, ram.View(), RomVariant::Unknown, mi, false, track, refs, items));
        CHECK(w.Failed());
    }

    // 3. ApplyCountdownRenumbering with countdownCount < 0 fails writer.
    {
        RmgrWriter w;
        CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
        CountdownRefList refs(4u);
        CHECK(!ApplyCountdownRenumbering(w, refs.Span(), -1));
        CHECK(w.Failed());
    }

    // 4. Early return on an already-failed writer across all three sampling/patching functions.
    {
        RmgrWriter w;
        CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
        w.MarkFailed();
        const std::size_t failedSize = w.Size();
        FrameTrackState track{};
        track.frameNumber = 5;
        CountdownRefList refs(4u);
        CHECK(!RecordGameplayFrame(w, ram.View(), RomVariant::VanillaNa, mi, false, track, refs, items));
        CHECK(!RecordPauseFrame(w, ram.View(), RomVariant::VanillaNa, track));
        CHECK(!ApplyCountdownRenumbering(w, refs.Span(), 0));
        CHECK(w.Size() == failedSize && track.pauseIndex == 0u);
    }

    // 5. RecordPauseFrame: early no-op when track.frameNumber <= 0; emits 4 ports and increments
    //    track.pauseIndex when track.frameNumber > 0.
    {
        RmgrWriter w;
        CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
        const std::size_t pStart = w.Size();
        FrameTrackState track{};
        track.frameNumber = 0;
        CHECK(RecordPauseFrame(w, ram.View(), RomVariant::VanillaNa, track));
        CHECK(w.Size() == pStart && track.pauseIndex == 0u);

        track.frameNumber = 43; // lastOngoingFrame = 42
        track.pauseIndex = 7u;
        ram.WriteU8(0x801317E4u, 2u); // pausingPort = 2
        for (int p = 0; p < 4; ++p)
        {
            WriteRawController(ram, p, static_cast<std::uint16_t>(0x1000u + p),
                               static_cast<std::int8_t>(10 + p), static_cast<std::int8_t>(-10 - p));
        }
        CHECK(RecordPauseFrame(w, ram.View(), RomVariant::VanillaNa, track));
        CHECK(track.pauseIndex == 8u);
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

    // CountdownRefList::TruncateTo, zero-alloc Swap, and ApplyCountdownRenumbering(DetachedBuffer&).
    {
        CountdownRefList a(8u);
        CountdownRefList b(8u);
        CHECK(a.TryPush({100u, 0}) && a.TryPush({200u, 1}) && a.TryPush({300u, 2}));
        a.TruncateTo(2u);
        CHECK(a.Count() == 2u);
        a.TruncateTo(99u); // larger count is a no-op
        CHECK(a.Count() == 2u);

        rmgk::replay::test::SetAllocFailureCountdown(0, 1u);
        a.Swap(b);
        rmgk::replay::test::SetAllocFailureCountdown(-1);
        CHECK(a.Count() == 0u && b.Count() == 2u && b.Span()[1].byteOffset == 200u);

        RmgrWriter w;
        CHECK(w.WriteEventPayloads(kSmash64EventPayloads));
        const std::size_t off0 = w.Size() + 1u;
        CHECK(w.WriteInputFrame({0, 0, 0, 0, 0}));
        const std::size_t off1 = w.Size() + 1u;
        CHECK(w.WriteInputFrame({1, 0, 0, 0, 0}));
        CHECK(w.WriteMatchEnd({-1, MatchEndReason::Normal}));
        auto detached = w.Detach();
        const std::array<CountdownFrameRef, 2> refs = {{
            {static_cast<std::uint32_t>(off0), 0},
            {static_cast<std::uint32_t>(off1), 1},
        }};
        CHECK(ApplyCountdownRenumbering(detached.buffer, refs, 2));
        std::vector<std::uint8_t> flat;
        detached.buffer.ForEachSlice([&](const std::uint8_t* p, std::size_t n) {
            flat.insert(flat.end(), p, p + n);
        });
        CHECK(ReadLeS32(flat.data() + off0) == -2 && ReadLeS32(flat.data() + off1) == -1);
    }
}
} // namespace

int main()
{
    TestRmgrWriterSizeAndPatch();
    TestHasAllValidSeatedFighters();
    TestGameplaySamplingRenumberingAndZeroAlloc();
    TestFailedControllerReadWritesZeros();
    TestErrorPathsDefaultCapOverflowAndPauseFrame();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_frame_sampler: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_frame_sampler: all checks passed\n");
    return EXIT_SUCCESS;
}
