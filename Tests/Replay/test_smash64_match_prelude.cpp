#include "Replay/Smash64MatchPrelude.hpp"
#include "Replay/Smash64Format.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

void TestRemixPreludeAndRealSizeZeroAllocSave()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram(0x00800000u);
    constexpr std::int32_t kSceneSeed = 0x12345678;
    constexpr std::int32_t kPrevSeed = 0x12345678;
    const std::int32_t openSeed = StepLcg(kSceneSeed, 240u);

    ram.WriteS32(0x8003B940u, kSceneSeed);  // sSYUtilsRandomSeed at 0x16 switch
    ram.WriteU32(0x8003CB30u, 1599u);       // Global.frame_counter
    ram.WriteU32(0x8044571Cu, 0x12345678u); // extendedItemToggles (offset 0x5F in MatchSettings)
    ram.WriteU32(0x804623F8u, 2u);          // legacy hitstun toggle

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
    auto sceneRemixBuf = std::make_unique<PendingRemixSettings>();
    auto fallbackRemixBuf = std::make_unique<PendingRemixSettings>();
    RmgrWriter writer;
    CHECK(writer.ReserveSlabs(1u)); // 1x 256 KiB slab covers all 3 cartridge saves (~195 KiB max)

    // Real-size cartridge saves: 2 KiB EEPROM + 32 KiB non-uniform SRAM + 128 KiB FlashRAM.
    std::vector<std::uint8_t> eepromBytes(2048u, 0x55u);
    eepromBytes[0] = 0xA1u; eepromBytes[1] = 0xB2u; eepromBytes[2] = 0xC3u; eepromBytes[3] = 0xD4u;
    std::vector<std::uint8_t> sramBytes(32768u, 0u);
    for (std::size_t i = 0; i < sramBytes.size(); ++i) { sramBytes[i] = static_cast<std::uint8_t>(i & 0xFFu); }
    sramBytes[0] = 0x11u; sramBytes[1] = 0x22u; sramBytes[2] = 0x33u; sramBytes[3] = 0x44u;
    std::vector<std::uint8_t> flashBytes(131072u, 0xEEu);
    flashBytes[0] = 0x01u; flashBytes[1] = 0x02u; flashBytes[2] = 0x03u; flashBytes[3] = 0x04u;

    // Pass saves intentionally OUT OF ORDER (2, 0, 1); prelude must emit 0, 1, 2!
    std::array<RawSaveView, 3> saves = {{
        {SaveKind::FlashRam, flashBytes},
        {SaveKind::Eeprom, eepromBytes},
        {SaveKind::Sram, sramBytes},
    }};
    std::array<AppliedCheatView, 3> cheats = {{
        {0u, 0x80123456u, 0x0001u},
        {0xFFFFu, 0x80123458u, 0x0002u},   // 0xFFFF clamped to 0xFFFE
        {0x10000u, 0x8012345Cu, 0x0003u},  // u32 > 0xFFFF must clamp to 0xFFFE, not wrap to 0!
    }};
    // Names > 15 chars (past SSO) to prove zero std::string copy allocations!
    MatchOpenMetadataView meta;
    meta.playerNames = {
        "VeryLongPlayerOneNameBeyondSSO",
        "VeryLongPlayerTwoNameBeyondSSO",
        "P3",
        "",
    };
    meta.sessionSettings = SessionSettingsData{2u, 1u, 2304, 1u, 2u, 1u, 3u};
    meta.sessionSettings.gfxPlugin = MakePluginId("mupen64plus-video-parallel.so");
    meta.sessionSettings.rspPlugin = MakePluginId("mupen64plus-rsp-cxd4.so");
    meta.sessionSettings.frameBufferEmulation = kFbEmulationUnknown;
    meta.cheats = cheats;
    meta.saveDataAvailable = true;
    meta.saveData = saves;

    MatchInfo mi{};
    mi.stageId = 0x06u;
    mi.rngSeed = openSeed;
    mi.itemToggles = 0xAABBCCDDu;
    std::array<PortMatchInfo, 4> ports{};
    ports[0].slotType = 0u; ports[0].seated = true; ports[0].characterId = 0u;
    ports[1].slotType = 1u; ports[1].seated = true; ports[1].characterId = 9u;
    ports[2].slotType = 2u; ports[2].seated = false;
    ports[3].slotType = 2u; ports[3].seated = false;

    // Arm strict zero-allocation guard across BOTH CaptureSceneSnapshot and WriteMatchPrelude!
    rmgk::replay::test::SetAllocFailureCountdown(0, 1u);

    const auto snap = CaptureSceneSnapshot(ram.View(), RomVariant::Remix201, kPrevSeed, *sceneRemixBuf);
    CHECK(snap.has_value() && snap->hasRemixSettings && snap->remixGeneration == 1u);
    CHECK(snap && snap->sceneFrameCounter == 1599u);

    // Mutate RDRAM after 0x16 switch (like StockMode.set_initial_stock_count_); captureSource=0
    // must still write the 0x16 snapshot value (0x04), NOT the mutated value (0x09)!
    ram.WordAt(0x8050CD54u) = 0x0909FFFFu;
    CHECK(WriteMatchPrelude(
        writer, ram.View(), RomVariant::Remix201, mi, ports, meta,
        snap ? &(*snap) : nullptr, *sceneRemixBuf, *fallbackRemixBuf));

    rmgk::replay::test::SetAllocFailureCountdown(-1);

    const std::vector<std::uint8_t> bytes = writer.CopyBytes();
    const auto events = ParseStream(bytes);
    // MatchStart(1) + SessionSettings(1) + CheatCode(3) +
    // SaveData(8 EEPROM + 128 SRAM + 512 Flash = 648) +
    // MatchSettings(1) + RemixSettings(kind0:1 + kind1:2 + kind2:1 = 4) = 658.
    CHECK(events.size() == 658u);
    if (events.size() == 658u)
    {
        // MatchStart names & slotType bytes.
        CHECK(events[0].code == 0x02u);
        const std::uint8_t* ms0 = bytes.data() + events[0].payloadOffset;
        CHECK(std::memcmp(ms0 + 0x00, "VeryLongPlayerOneNameBeyondSSO\0\0", 32u) == 0);
        CHECK(std::memcmp(ms0 + 0x20, "VeryLongPlayerTwoNameBeyondSSO\0\0", 32u) == 0);
        CHECK(ms0[0x40] == 'P' && ms0[0x41] == '3' && ms0[0x42] == 0u);
        CHECK(ms0[0x60] == 0u);
        CHECK(ms0[0x80] == 0u && ms0[0x81] == 1u && ms0[0x82] == 2u && ms0[0x83] == 2u);

        // SessionSettings payload bytes.
        CHECK(events[1].code == 0x0Au);
        const std::uint8_t* ss = bytes.data() + events[1].payloadOffset;
        CHECK(ReadLe32(ss + 0x00) == 2u && ReadLe32(ss + 0x04) == 1u && ReadLeS32(ss + 0x08) == 2304);
        CHECK(ss[0x0C] == 1u && ss[0x0D] == 2u && ss[0x0E] == 1u && ss[0x0F] == 3u);
        CHECK(std::memcmp(ss + 0x10, "mupen64plus-video-parallel\0\0\0\0\0\0", 32u) == 0);
        CHECK(std::memcmp(ss + 0x30, "mupen64plus-rsp-cxd4\0", 21u) == 0 && ss[0x50] == 0xFFu);

        // CheatCode: frame=0 and u32 cheatIndex clamping.
        for (std::size_t i = 0; i < 3u; ++i)
        {
            CHECK(events[2u + i].code == 0x0Bu);
            CHECK(ReadLeS32(bytes.data() + events[2u + i].payloadOffset) == 0);
        }
        CHECK(ReadLe16(bytes.data() + events[2].payloadOffset + 4u) == 0u);
        CHECK(ReadLe16(bytes.data() + events[3].payloadOffset + 4u) == 0xFFFEu);
        CHECK(ReadLe16(bytes.data() + events[4].payloadOffset + 4u) == 0xFFFEu);

        // SaveData: canonical order 0 (8 chunks), 1 (128 chunks), 2 (512 chunks), frame == 0,
        // EEPROM not swizzled, SRAM and FlashRAM ^3 word-unswizzled!
        for (std::size_t i = 0; i < 648u; ++i)
        {
            const std::uint8_t* sd = bytes.data() + events[5u + i].payloadOffset;
            CHECK(events[5u + i].code == 0x0Eu);
            CHECK(ReadLeS32(sd + 0x00) == 0); // SaveData frame == 0
            const std::uint8_t expKind = (i < 8u) ? 0u : ((i < 136u) ? 1u : 2u);
            CHECK(sd[0x04] == expKind);
        }
        const std::uint8_t* eepromData = bytes.data() + events[5u].payloadOffset + 0x10u;
        CHECK(eepromData[0] == 0xA1u && eepromData[1] == 0xB2u &&
              eepromData[2] == 0xC3u && eepromData[3] == 0xD4u);
        const std::uint8_t* sramData = bytes.data() + events[5u + 8u].payloadOffset + 0x10u;
        CHECK(sramData[0] == 0x44u && sramData[1] == 0x33u &&
              sramData[2] == 0x22u && sramData[3] == 0x11u);
        const std::uint8_t* flashData = bytes.data() + events[5u + 136u].payloadOffset + 0x10u;
        CHECK(flashData[0] == 0x04u && flashData[1] == 0x03u &&
              flashData[2] == 0x02u && flashData[3] == 0x01u);

        // MatchSettings including sceneSeedPrev (0x53) and extendedItemToggles (0x5F).
        CHECK(events[653].code == 0x08u);
        const std::uint8_t* ms = bytes.data() + events[653].payloadOffset;
        CHECK(ms[0x24] == 2u);                          // legacy hitstun toggle
        CHECK(ReadLeS32(ms + 0x4C) == kSceneSeed);      // sceneSeed
        CHECK(ms[0x50] == 1u);                          // sceneSeedValid
        CHECK(ReadLe16(ms + 0x51) == 240u);             // sceneSeedDraws
        CHECK(ReadLeS32(ms + 0x53) == kPrevSeed);       // sceneSeedPrev
        CHECK(ReadLe32(ms + 0x57) == 1599u);            // sceneFrameCounter
        CHECK(ReadLe32(ms + 0x5B) == 0xAABBCCDDu);      // itemToggles low32
        CHECK(ReadLe32(ms + 0x5F) == 0x12345678u);      // extendedItemToggles high32

        // RemixSettings kind 0, kind 1 (2 chunks), kind 2 all have captureSource == 0.
        const std::uint8_t* rk0 = bytes.data() + events[654].payloadOffset;
        CHECK(events[654].code == 0x0Fu && rk0[0] == 0u && rk0[1] == 0u);
        CHECK(ReadLe32(rk0 + 0x04) == 2u && ReadLe32(rk0 + 0x0C) == 77u && ReadLe32(rk0 + 0x10) == 88u);

        const std::uint8_t* rk1 = bytes.data() + events[655].payloadOffset;
        CHECK(events[655].code == 0x0Fu && rk1[0] == 1u && rk1[1] == 0u && ReadLe32(rk1 + 0x0C) == 13u);

        const std::uint8_t* rk2 = bytes.data() + events[657].payloadOffset;
        CHECK(events[657].code == 0x0Fu && rk2[0] == 2u && rk2[1] == 0u);
        CHECK(ReadLe32(rk2 + 0x0C) == 0x00F7u);          // sramRevision
        CHECK(ReadLe32(rk2 + 0x0C + 10u * 4u) == 0x04u); // preserved 0x16 snapshot, not mutated 0x09!
    }

    // Fallback (scene == nullptr) writes into fallbackRemixBuf without clobbering sceneRemixBuf!
    meta.saveDataAvailable = false; // unavailable -> 0 SaveData events
    meta.cheats = {};
    writer.Reset();
    CHECK(WriteMatchPrelude(
        writer, ram.View(), RomVariant::Remix201, mi, ports, meta, nullptr,
        *sceneRemixBuf, *fallbackRemixBuf));
    const auto fbBytes = writer.CopyBytes();
    const auto fbEvents = ParseStream(fbBytes);
    // MatchStart(1) + SessionSettings(1) + MatchSettings(1) + RemixSettings(4) = 7 events.
    CHECK(fbEvents.size() == 7u);
    if (fbEvents.size() == 7u)
    {
        const std::uint8_t* ms = fbBytes.data() + fbEvents[2].payloadOffset;
        CHECK(ReadLeS32(ms + 0x4C) == 0 && ms[0x50] == 0u && ReadLe32(ms + 0x57) == 0u);
        const std::uint8_t* rk2 = fbBytes.data() + fbEvents[6].payloadOffset;
        CHECK(rk2[1] == 1u && ReadLe32(rk2 + 0x0C + 10u * 4u) == 0x09u);
    }
    // sceneRemixBuf must still hold untouched 0x16 data (generation 1, previous_stock_count 0x04)!
    CHECK(sceneRemixBuf->generation == 1u && sceneRemixBuf->modeGlobals[10] == 0x04u);

    // !hasRemixSettings guard on Remix: keeps verified sceneSeed, uses captureSource=1 fallback.
    SceneSnapshot noRemixSnap = *snap;
    noRemixSnap.hasRemixSettings = false;
    std::vector<std::string> warnings;
    auto warn = [&](std::string_view msg) { warnings.emplace_back(msg); };
    writer.Reset();
    CHECK(WriteMatchPrelude(
        writer, ram.View(), RomVariant::Remix201, mi, ports, meta, &noRemixSnap,
        *sceneRemixBuf, *fallbackRemixBuf, warn));
    CHECK(warnings.empty());
    const auto nrBytes = writer.CopyBytes();
    const auto nrEvents = ParseStream(nrBytes);
    CHECK(nrEvents.size() == 7u);
    if (nrEvents.size() == 7u)
    {
        const std::uint8_t* ms = nrBytes.data() + nrEvents[2].payloadOffset;
        CHECK(ReadLeS32(ms + 0x4C) == kSceneSeed && ms[0x50] == 1u && ReadLe16(ms + 0x51) == 240u);
        const std::uint8_t* rk2 = nrBytes.data() + nrEvents[6].payloadOffset;
        CHECK(rk2[1] == 1u && ReadLe32(rk2 + 0x0C + 10u * 4u) == 0x09u);
    }

    // Generation mismatch (e.g. rollback restored older snap after newer 0x16 overwrote sceneRemixBuf):
    // must warn and fall back to captureSource=1 live reads rather than emitting mismatched data!
    warnings.clear();
    SceneSnapshot staleSnap = *snap; // generation 1
    ram.WordAt(0x8050CD54u) = 0x0707FFFFu;
    const auto newerSnap = CaptureSceneSnapshot(ram.View(), RomVariant::Remix201, kPrevSeed, *sceneRemixBuf, warn);
    CHECK(newerSnap.has_value() && newerSnap->remixGeneration == 2u && sceneRemixBuf->generation == 2u);
    ram.WordAt(0x8050CD54u) = 0x0505FFFFu; // live RDRAM value
    writer.Reset();
    CHECK(WriteMatchPrelude(
        writer, ram.View(), RomVariant::Remix201, mi, ports, meta, &staleSnap,
        *sceneRemixBuf, *fallbackRemixBuf, warn));
    CHECK(warnings.size() == 1u); // generation mismatch warning
    const auto mmBytes = writer.CopyBytes();
    const auto mmEvents = ParseStream(mmBytes);
    CHECK(mmEvents.size() == 7u);
    if (mmEvents.size() == 7u)
    {
        const std::uint8_t* rk2 = mmBytes.data() + mmEvents[6].payloadOffset;
        CHECK(rk2[1] == 1u && ReadLe32(rk2 + 0x0C + 10u * 4u) == 0x05u); // live 0x05, NOT mismatched 0x07!
    }
}

void TestVanillaEmptySavesStaleBufferAndNulloptVsZeroScene()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    FakeRdram ram4(0x00400000u);
    const std::int32_t s0 = 0x01020304;
    const std::int32_t prevDiff = 0x05060708;
    ram4.WriteS32(0x8003B940u, s0);

    auto sceneRemixBuf = std::make_unique<PendingRemixSettings>();
    auto fallbackRemixBuf = std::make_unique<PendingRemixSettings>();
    std::vector<std::string> warnings;
    auto warn = [&](std::string_view msg) { warnings.emplace_back(msg); };

    // 1. Unknown variant -> ReadRngSeed fails -> CaptureSceneSnapshot returns nullopt.
    CHECK(!CaptureSceneSnapshot(ram4.View(), RomVariant::Unknown, 0, *sceneRemixBuf, warn).has_value());

    // 2. Vanilla NA: zero RemixSettings events, warns when sceneSeedPrev != sceneSeed,
    //    verifies sceneSeedPrev (0x53), and saveDataAvailable=true with empty span emits
    //    3 totalSize=0 events for kinds 0, 1, 2 (all frame == 0).
    const auto snap = CaptureSceneSnapshot(ram4.View(), RomVariant::VanillaNa, prevDiff, *sceneRemixBuf, warn);
    CHECK(snap.has_value() && !snap->hasRemixSettings && warnings.empty());

    MatchInfo mi{};
    mi.rngSeed = StepLcg(s0, 12u);
    std::array<PortMatchInfo, 4> ports{};
    ports[0].slotType = 0u; ports[0].seated = true;
    MatchOpenMetadataView meta{};
    meta.saveDataAvailable = true; // empty saveData span -> 3 totalSize=0 events for kinds 0, 1, 2
    RmgrWriter w;
    CHECK(WriteMatchPrelude(
        w, ram4.View(), RomVariant::VanillaNa, mi, ports, meta,
        &(*snap), *sceneRemixBuf, *fallbackRemixBuf, warn));
    CHECK(warnings.size() == 1u); // sceneSeedPrev != sceneSeed warning

    const auto bytes = w.CopyBytes();
    const auto events = ParseStream(bytes);
    // MatchStart(1) + SessionSettings(1) + SaveData(3 empty kinds) + MatchSettings(1) = 6 events.
    CHECK(events.size() == 6u);
    if (events.size() == 6u)
    {
        for (std::size_t k = 0; k < 3u; ++k)
        {
            const std::uint8_t* sd = bytes.data() + events[2u + k].payloadOffset;
            CHECK(events[2u + k].code == 0x0Eu);
            CHECK(ReadLeS32(sd + 0x00) == 0);
            CHECK(sd[0x04] == static_cast<std::uint8_t>(k));
            CHECK(ReadLe32(sd + 0x08) == 0u && ReadLe32(sd + 0x0C) == 0u);
        }
        const std::uint8_t* ms = bytes.data() + events[5].payloadOffset;
        CHECK(events[5].code == 0x08u);
        CHECK(ms[0x50] == 1u && ReadLe16(ms + 0x51) == 12u);
        CHECK(ReadLeS32(ms + 0x53) == prevDiff && ReadLe32(ms + 0x57) == 0u);
    }

    // 3. nullopt/nullptr scene vs SceneSnapshot{}: nullptr gives valid=0; SceneSnapshot{} with
    //    reachable rngSeed from seed 0 gives valid=1 and draws=5!
    warnings.clear();
    meta.saveDataAvailable = false;
    mi.rngSeed = StepLcg(0, 5u);
    w.Reset();
    CHECK(WriteMatchPrelude(
        w, ram4.View(), RomVariant::VanillaNa, mi, ports, meta,
        nullptr, *sceneRemixBuf, *fallbackRemixBuf, warn));
    const auto bNull = w.CopyBytes();
    const auto eNull = ParseStream(bNull);
    CHECK(eNull.size() == 3u && bNull[eNull[2].payloadOffset + 0x50u] == 0u);

    w.Reset();
    const SceneSnapshot zeroSnap{};
    CHECK(WriteMatchPrelude(
        w, ram4.View(), RomVariant::VanillaNa, mi, ports, meta,
        &zeroSnap, *sceneRemixBuf, *fallbackRemixBuf, warn));
    const auto bZero = w.CopyBytes();
    const auto eZero = ParseStream(bZero);
    CHECK(eZero.size() == 3u && warnings.empty());
    if (eZero.size() == 3u)
    {
        const std::uint8_t* ms = bZero.data() + eZero[2].payloadOffset;
        CHECK(ReadLeS32(ms + 0x4C) == 0 && ms[0x50] == 1u && ReadLe16(ms + 0x51) == 5u);
    }

    // 4. Unreachable sceneSeed (>65535 draws) -> warns, preserves sceneSeed, sets valid=0/draws=0.
    warnings.clear();
    w.Reset();
    mi.rngSeed = StepLcg(s0, 70000u);
    CHECK(WriteMatchPrelude(
        w, ram4.View(), RomVariant::VanillaNa, mi, ports, meta,
        &(*snap), *sceneRemixBuf, *fallbackRemixBuf, warn));
    CHECK(warnings.size() == 1u);
    const auto b2 = w.CopyBytes();
    const auto e2 = ParseStream(b2);
    CHECK(e2.size() == 3u);
    if (e2.size() == 3u)
    {
        const std::uint8_t* ms = b2.data() + e2[2].payloadOffset;
        CHECK(ReadLeS32(ms + 0x4C) == s0 && ms[0x50] == 0u && ReadLe16(ms + 0x51) == 0u);
    }

    // 5. Stale-state failure on an already-populated buffer (4 MiB RDRAM where Remix 0x80400000+
    //    fails): must clear stale toggleCount and zero-fill fixed 76/22 elements for kinds 1/2!
    warnings.clear();
    w.Reset();
    sceneRemixBuf->toggleCount = 5u;
    sceneRemixBuf->toggles[0] = 0x11111111u;
    sceneRemixBuf->cssPanel.fill(0x22222222u);
    sceneRemixBuf->modeGlobals.fill(0x33333333u);
    const auto badSnap = CaptureSceneSnapshot(ram4.View(), RomVariant::Remix201, s0, *sceneRemixBuf, warn);
    CHECK(badSnap.has_value() && warnings.size() == 3u);
    CHECK(sceneRemixBuf->toggleCount == 0u);
    for (std::uint32_t v : sceneRemixBuf->cssPanel) { CHECK(v == 0u); }
    for (std::uint32_t v : sceneRemixBuf->modeGlobals) { CHECK(v == 0u); }

    CHECK(WriteMatchPrelude(
        w, ram4.View(), RomVariant::Remix201, mi, ports, meta,
        &(*badSnap), *sceneRemixBuf, *fallbackRemixBuf, warn));
    const auto b3 = w.CopyBytes();
    const auto e3 = ParseStream(b3);
    // MatchStart(1) + SessionSettings(1) + MatchSettings(1) +
    // RemixSettings(kind0:1 empty + kind1:2 chunks of 76 zeros + kind2:1 chunk of 22 zeros = 4) = 7.
    CHECK(e3.size() == 7u);
    if (e3.size() == 7u)
    {
        const std::uint8_t* rk0 = b3.data() + e3[3].payloadOffset;
        CHECK(e3[3].code == 0x0Fu && rk0[0] == 0u && rk0[1] == 0u && ReadLe32(rk0 + 0x04) == 0u);

        const std::uint8_t* rk1a = b3.data() + e3[4].payloadOffset;
        const std::uint8_t* rk1b = b3.data() + e3[5].payloadOffset;
        CHECK(e3[4].code == 0x0Fu && rk1a[0] == 1u && ReadLe32(rk1a + 0x04) == 76u && ReadLe32(rk1a + 0x08) == 0u);
        CHECK(e3[5].code == 0x0Fu && rk1b[0] == 1u && ReadLe32(rk1b + 0x04) == 76u && ReadLe32(rk1b + 0x08) == 64u);
        for (std::size_t i = 0; i < 64u; ++i) { CHECK(ReadLe32(rk1a + 0x0C + i * 4u) == 0u); }
        for (std::size_t i = 0; i < 12u; ++i) { CHECK(ReadLe32(rk1b + 0x0C + i * 4u) == 0u); }

        const std::uint8_t* rk2 = b3.data() + e3[6].payloadOffset;
        CHECK(e3[6].code == 0x0Fu && rk2[0] == 2u && ReadLe32(rk2 + 0x04) == 22u && ReadLe32(rk2 + 0x08) == 0u);
        for (std::size_t i = 0; i < 22u; ++i) { CHECK(ReadLe32(rk2 + 0x0C + i * 4u) == 0u); }
    }
}
} // namespace

int main()
{
    TestRemixPreludeAndRealSizeZeroAllocSave();
    TestVanillaEmptySavesStaleBufferAndNulloptVsZeroScene();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_match_prelude: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_match_prelude: all checks passed\n");
    return EXIT_SUCCESS;
}
