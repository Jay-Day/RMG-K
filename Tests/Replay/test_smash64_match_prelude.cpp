/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64MatchPrelude.hpp"
#include "Replay/Smash64Format.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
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

std::uint32_t ReadLe32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) |
           (static_cast<std::uint32_t>(p[3]) << 24u);
}

std::int32_t ReadLeS32(const std::uint8_t* p)
{
    return static_cast<std::int32_t>(ReadLe32(p));
}

std::int32_t StepLcg(std::int32_t seed, std::uint32_t steps)
{
    std::uint32_t s = static_cast<std::uint32_t>(seed);
    for (std::uint32_t i = 0; i < steps; ++i) { s = s * 214013u + 2531011u; }
    return static_cast<std::int32_t>(s);
}

class FakeRdram
{
  public:
    explicit FakeRdram(std::size_t byteSize = 0x00800000u)
        : words_(byteSize / 4u, 0u) {}

    rmgk::replay::RdramView View() const noexcept
    {
        return rmgk::replay::RdramView(this->words_.data(), this->words_.size() * 4u);
    }

    std::uint32_t& WordAt(std::uint32_t addr) { return this->words_[(addr & 0x007FFFFFu) / 4u]; }
    void WriteU32(std::uint32_t addr, std::uint32_t v) { this->WordAt(addr) = v; }
    void WriteS32(std::uint32_t addr, std::int32_t v) { this->WriteU32(addr, static_cast<std::uint32_t>(v)); }

  private:
    std::vector<std::uint32_t> words_;
};

struct ParsedEvent
{
    std::uint8_t code = 0;
    std::size_t payloadOffset = 0;
    std::uint16_t payloadSize = 0;
};

std::vector<ParsedEvent> ParseStream(const std::vector<std::uint8_t>& bytes)
{
    std::vector<ParsedEvent> out;
    CHECK(bytes.size() >= 2u && bytes[0] == 0x01u);
    if (bytes.size() < 2u) { return out; }
    const std::uint8_t count = bytes[1];
    std::array<std::uint16_t, 256> sizes{};
    std::size_t pos = 2u;
    for (std::uint8_t i = 0; i < count; ++i)
    {
        CHECK(pos + 3u <= bytes.size());
        sizes[bytes[pos]] = ReadLe16(bytes.data() + pos + 1u);
        pos += 3u;
    }
    while (pos < bytes.size())
    {
        const std::uint8_t code = bytes[pos];
        const std::uint16_t sz = sizes[code];
        CHECK(pos + 1u + sz <= bytes.size());
        out.push_back({code, pos + 1u, sz});
        pos += 1u + sz;
    }
    return out;
}

void TestRemixPreludeAndZeroAllocMatchOpen()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram(0x00800000u);
    constexpr std::int32_t kSceneSeed = 0x12345678;
    constexpr std::int32_t kOpenSeed = 0x12345678; // updated via StepLcg below
    const std::int32_t openSeed = StepLcg(kSceneSeed, 240u);
    (void)kOpenSeed;

    ram.WriteS32(0x8003B940u, kSceneSeed); // sSYUtilsRandomSeed at 0x16 switch
    ram.WriteU32(0x8003CB30u, 1599u);      // Global.frame_counter
    ram.WriteU32(0x8044571Cu, 0x00000001u); // extendedItemToggles
    ram.WriteU32(0x804623F8u, 2u);         // legacy hitstun toggle

    // Two nodes on list 0 of Toggles.block_head_table.
    ram.WriteU32(0x80469DECu, 0x80600000u);
    ram.WriteU32(0x80600000u + 0x00u, 1u);
    ram.WriteU32(0x80600000u + 0x04u, 77u);
    ram.WriteU32(0x80600000u + 0x1Cu, 0x80600020u);
    ram.WriteU32(0x80600020u + 0x00u, 1u);
    ram.WriteU32(0x80600020u + 0x04u, 88u);
    ram.WriteU32(0x80600020u + 0x1Cu, 0u);
    ram.WriteU32(0x804E0808u, 13u);        // CSS Shield port 0
    ram.WriteU32(0x80444970u, 0x00F7u);    // sramRevision
    ram.WordAt(0x8050CD54u) = 0x0404FFFFu; // previous_stock_count_table at 0x16

    // Pre-allocate all session-owned storage BEFORE arming zero-allocation guard!
    auto remixBuf = std::make_unique<PendingRemixSettings>();
    RmgrWriter writer;
    CHECK(writer.ReserveSlabs(1u)); // 256 KiB pre-reserved at StartSession

    std::vector<std::uint8_t> sramBytes(32768u, 0xAAu);
    std::array<CheatCodeData, 2> cheats = {{
        {99, 0u, 0x80123456u, 0x0001u},
        {99, 0xFFFFu, 0x80123458u, 0x0002u}, // cheatIndex clamped to 0xFFFE
    }};
    std::array<RawSaveView, 1> saves = {{{SaveKind::Sram, sramBytes}}};
    // Names > 15 chars (past SSO) to prove zero std::string copy allocations!
    MatchOpenMetadataView meta;
    meta.playerNames = {
        "VeryLongPlayerOneNameBeyondSSO",
        "VeryLongPlayerTwoNameBeyondSSO",
        "",
        "",
    };
    meta.sessionSettings = SessionSettingsData{2u, 0u, 2304, 1u, 2u, 0u, 0u};
    meta.cheats = cheats;
    meta.saveData = saves;

    MatchInfo mi{};
    mi.stageId = 0x06u;
    mi.rngSeed = openSeed;
    mi.itemToggles = 0xFFFFFFFFu;
    std::array<PortMatchInfo, 4> ports{};
    ports[0].slotType = 0u; ports[0].seated = true; ports[0].characterId = 0u;
    ports[1].slotType = 1u; ports[1].seated = true; ports[1].characterId = 9u;
    ports[2].slotType = 2u; ports[2].seated = false;
    ports[3].slotType = 2u; ports[3].seated = false;

    // Arm strict zero-allocation guard across BOTH CaptureSceneSnapshot and WriteMatchPrelude!
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    const auto snap = CaptureSceneSnapshot(ram.View(), RomVariant::Remix, kSceneSeed, *remixBuf);
    CHECK(snap.has_value() && snap->hasRemixSettings && snap->sceneFrameCounter == 1599u);

    // Mutate RDRAM after 0x16 switch (like StockMode.set_initial_stock_count_); captureSource=0
    // must still write the 0x16 snapshot value (0x04), NOT the mutated value (0x09)!
    ram.WordAt(0x8050CD54u) = 0x0909FFFFu;
    CHECK(WriteMatchPrelude(
        writer, ram.View(), RomVariant::Remix, mi, ports, meta,
        snap ? &(*snap) : nullptr, *remixBuf));

    rmgk::replay::test::SetAllocFailureCountdown(-1);

    const std::vector<std::uint8_t> bytes = writer.CopyBytes();
    const auto events = ParseStream(bytes);
    // Expected: MatchStart(1) + SessionSettings(1) + CheatCode(2) + SaveData(128) +
    //           MatchSettings(1) + RemixSettings(kind0:1 + kind1:2 + kind2:1 = 4) = 137.
    CHECK(events.size() == 137u);
    if (events.size() == 137u)
    {
        CHECK(events[0].code == 0x02u); // MatchStart
        CHECK(events[1].code == 0x0Au); // SessionSettings
        CHECK(events[2].code == 0x0Bu); // CheatCode 0 (frame forced to 0)
        CHECK(ReadLeS32(bytes.data() + events[2].payloadOffset) == 0);
        CHECK(ReadLe16(bytes.data() + events[3].payloadOffset + 4u) == 0xFFFEu); // clamped cheatIndex
        CHECK(events[4].code == 0x0Eu); // first SaveData chunk
        CHECK(events[132].code == 0x08u); // MatchSettings
        const std::uint8_t* ms = bytes.data() + events[132].payloadOffset;
        CHECK(ms[0x24] == 2u);                          // legacy hitstun toggle
        CHECK(ReadLeS32(ms + 0x4C) == kSceneSeed);      // sceneSeed
        CHECK(ms[0x50] == 1u);                          // sceneSeedValid
        CHECK(ReadLe16(ms + 0x51) == 240u);             // sceneSeedDraws
        CHECK(ReadLe32(ms + 0x57) == 1599u);            // sceneFrameCounter

        // RemixSettings kind 0, kind 1 (2 chunks), kind 2 all have captureSource == 0.
        const std::uint8_t* rk0 = bytes.data() + events[133].payloadOffset;
        CHECK(events[133].code == 0x0Fu && rk0[0] == 0u && rk0[1] == 0u);
        CHECK(ReadLe32(rk0 + 0x04) == 2u && ReadLe32(rk0 + 0x0C) == 77u && ReadLe32(rk0 + 0x10) == 88u);

        const std::uint8_t* rk1 = bytes.data() + events[134].payloadOffset;
        CHECK(events[134].code == 0x0Fu && rk1[0] == 1u && rk1[1] == 0u && ReadLe32(rk1 + 0x0C) == 13u);

        const std::uint8_t* rk2 = bytes.data() + events[136].payloadOffset;
        CHECK(events[136].code == 0x0Fu && rk2[0] == 2u && rk2[1] == 0u);
        CHECK(ReadLe32(rk2 + 0x0C) == 0x00F7u);         // sramRevision
        CHECK(ReadLe32(rk2 + 0x0C + 10u * 4u) == 0x04u); // preserved 0x16 snapshot, not mutated 0x09!
    }

    // Live fallback (scene == nullptr, e.g. Salty Runback): captureSource == 1 sees mutated 0x09!
    writer.Reset();
    CHECK(WriteMatchPrelude(
        writer, ram.View(), RomVariant::Remix, mi, ports, meta, nullptr, *remixBuf));
    const auto fbBytes = writer.CopyBytes();
    const auto fbEvents = ParseStream(fbBytes);
    CHECK(fbEvents.size() == 137u);
    if (fbEvents.size() == 137u)
    {
        const std::uint8_t* ms = fbBytes.data() + fbEvents[132].payloadOffset;
        CHECK(ReadLeS32(ms + 0x4C) == 0 && ms[0x50] == 0u && ReadLe32(ms + 0x57) == 0u);
        const std::uint8_t* rk2 = fbBytes.data() + fbEvents[136].payloadOffset;
        CHECK(rk2[1] == 1u && ReadLe32(rk2 + 0x0C + 10u * 4u) == 0x09u);
    }
}

void TestVanillaPreludeAndWarningPaths()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram4(0x00400000u);
    const std::int32_t s0 = 0x01020304;
    ram4.WriteS32(0x8003B940u, s0);

    auto remixBuf = std::make_unique<PendingRemixSettings>();
    std::vector<std::string> warnings;
    auto warn = [&](std::string_view msg) { warnings.emplace_back(msg); };

    // 1. Vanilla NA: zero RemixSettings events, warns when sceneSeedPrev != sceneSeed.
    const auto snap = CaptureSceneSnapshot(ram4.View(), RomVariant::VanillaNa, s0 + 1, *remixBuf, warn);
    CHECK(snap.has_value() && !snap->hasRemixSettings && warnings.empty());

    MatchInfo mi{};
    mi.rngSeed = StepLcg(s0, 12u);
    std::array<PortMatchInfo, 4> ports{};
    ports[0].slotType = 0u; ports[0].seated = true;
    MatchOpenMetadataView meta{}; // empty cheats -> 0 CheatCode events!
    RmgrWriter w;
    CHECK(WriteMatchPrelude(w, ram4.View(), RomVariant::VanillaNa, mi, ports, meta, &(*snap), *remixBuf, warn));
    CHECK(warnings.size() == 1u); // sceneSeedPrev != sceneSeed warning

    const auto bytes = w.CopyBytes();
    const auto events = ParseStream(bytes);
    // MatchStart + SessionSettings + MatchSettings = 3 events (no CheatCode, no SaveData, no RemixSettings).
    CHECK(events.size() == 3u && events[2].code == 0x08u);
    if (events.size() == 3u)
    {
        const std::uint8_t* ms = bytes.data() + events[2].payloadOffset;
        CHECK(ms[0x50] == 1u && ReadLe16(ms + 0x51) == 12u && ReadLe32(ms + 0x57) == 0u);
    }

    // 2. Unreachable sceneSeed (>65535 draws) -> warns, preserves sceneSeed, sets valid=0/draws=0.
    warnings.clear();
    w.Reset();
    mi.rngSeed = StepLcg(s0, 70000u);
    CHECK(WriteMatchPrelude(w, ram4.View(), RomVariant::VanillaNa, mi, ports, meta, &(*snap), *remixBuf, warn));
    CHECK(warnings.size() == 1u);
    const auto b2 = w.CopyBytes();
    const auto e2 = ParseStream(b2);
    CHECK(e2.size() == 3u);
    if (e2.size() == 3u)
    {
        const std::uint8_t* ms = b2.data() + e2[2].payloadOffset;
        CHECK(ReadLeS32(ms + 0x4C) == s0 && ms[0x50] == 0u && ReadLe16(ms + 0x51) == 0u);
    }

    // 3. Remix on 4 MiB RDRAM: OOB Remix reads warn and emit empty 0-count chunks for kinds 0/1/2.
    warnings.clear();
    w.Reset();
    const auto badSnap = CaptureSceneSnapshot(ram4.View(), RomVariant::Remix, s0, *remixBuf, warn);
    CHECK(badSnap.has_value() && warnings.size() == 3u); // toggles, css, mode globals OOB (frame_counter at 0x8003CB30 is in 4 MiB)
    CHECK(WriteMatchPrelude(w, ram4.View(), RomVariant::Remix, mi, ports, meta, &(*badSnap), *remixBuf, warn));
    const auto b3 = w.CopyBytes();
    const auto e3 = ParseStream(b3);
    // MatchStart + SessionSettings + MatchSettings + 3 empty RemixSettings chunks = 6 events.
    CHECK(e3.size() == 6u);
    if (e3.size() == 6u)
    {
        for (std::size_t k = 0; k < 3u; ++k)
        {
            const std::uint8_t* rk = b3.data() + e3[3u + k].payloadOffset;
            CHECK(e3[3u + k].code == 0x0Fu && rk[0] == static_cast<std::uint8_t>(k));
            CHECK(ReadLe32(rk + 0x04) == 0u && ReadLe32(rk + 0x08) == 0u);
        }
    }
}
} // namespace

int main()
{
    TestRemixPreludeAndZeroAllocMatchOpen();
    TestVanillaPreludeAndWarningPaths();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_match_prelude: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_match_prelude: all checks passed\n");
    return EXIT_SUCCESS;
}
