#include "Replay/Smash64Format.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

std::uint64_t ReadLe64(const std::uint8_t* p)
{
    return static_cast<std::uint64_t>(ReadLe32(p)) |
           (static_cast<std::uint64_t>(ReadLe32(p + 4)) << 32u);
}

std::int32_t StepLcg(std::int32_t seed, std::uint32_t steps)
{
    std::uint32_t s = static_cast<std::uint32_t>(seed);
    for (std::uint32_t i = 0; i < steps; ++i)
    {
        s = s * 214013u + 2531011u;
    }
    return static_cast<std::int32_t>(s);
}

// Initializes a writer with smash64 EventPayloads and returns the byte offset after the table.
std::size_t InitSmash64Writer(rmgk::replay::RmgrWriter& writer)
{
    writer.Reset();
    CHECK(writer.WriteEventPayloads(rmgk::replay::smash64::kSmash64EventPayloads));
    // 2-byte header (0x01, count=14) + 14 * 3-byte entries = 44 bytes.
    const std::size_t len = writer.CopyBytes().size();
    CHECK(len == 44u);
    return len;
}

void TestWriteExtensionEventValidationAndAtomicity()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    // 1. Calling WriteExtensionEvent before WriteEventPayloads fails and marks writer failed.
    RmgrWriter w;
    std::array<std::uint8_t, 4> dummy = {1, 2, 3, 4};
    CHECK(!w.WriteExtensionEvent(0x09u, dummy));
    CHECK(w.Failed());

    // 2. Reject core event codes (e.g. MatchStart 0x02, EventPayloads 0x01) and undeclared codes.
    InitSmash64Writer(w);
    CHECK(!w.WriteExtensionEvent(0x02u, dummy));
    CHECK(w.Failed());

    InitSmash64Writer(w);
    CHECK(!w.WriteExtensionEvent(0x7Fu, dummy));
    CHECK(w.Failed());

    // 3. Reject wrong payload size for a declared extension code.
    InitSmash64Writer(w);
    std::array<std::uint8_t, 5> wrongSize = {1, 2, 3, 4, 5};
    CHECK(!w.WriteExtensionEvent(0x09u, wrongSize));
    CHECK(w.Failed());

    // 4. Reset() and Detach() clear the declared-extension table so extension writes fail afterward.
    InitSmash64Writer(w);
    w.Reset();
    CHECK(!w.WriteExtensionEvent(0x09u, dummy));
    CHECK(w.Failed());

    InitSmash64Writer(w);
    (void)w.Detach();
    CHECK(!w.WriteExtensionEvent(0x09u, dummy));
    CHECK(w.Failed());

    // 5. Atomic rollback on allocation failure mid-event leaves buffer at pre-event size.
    InitSmash64Writer(w);
    const std::size_t beforeFail = w.CopyBytes().size();
    // Fill most of the first 256 KiB slab so the next event crosses into a second slab allocation.
    std::array<PortMatchInfo, 4> res{};
    res[0].seated = true;
    res[0].stocksRemaining = 1;
    for (std::size_t approx = beforeFail; approx + 5u <= EventBuffer::kSlabSize; approx += 5u)
    {
        CHECK(WriteMatchResult(w, res));
    }
    const std::size_t preCross = w.CopyBytes().size();
    CHECK(preCross > beforeFail);
    rmgk::replay::test::SetAllocFailureCountdown(0, EventBuffer::kSlabSize);
    const bool ok = WriteRngSeed(w, 123, 456);
    rmgk::replay::test::SetAllocFailureCountdown(-1);
    CHECK(!ok);
    CHECK(w.Failed());
    CHECK(w.CopyBytes().size() == preCross);
}

void TestStepsToReachSeed()
{
    using namespace rmgk::replay::smash64;

    constexpr std::int32_t kBase = 0x137B75FE;
    CHECK(StepsToReachSeed(kBase, kBase) == std::optional<std::uint16_t>{0u});
    CHECK(StepsToReachSeed(kBase, StepLcg(kBase, 1u)) == std::optional<std::uint16_t>{1u});
    CHECK(StepsToReachSeed(kBase, StepLcg(kBase, 3900u)) == std::optional<std::uint16_t>{3900u});
    CHECK(StepsToReachSeed(kBase, StepLcg(kBase, 65535u)) == std::optional<std::uint16_t>{65535u});
    CHECK(!StepsToReachSeed(kBase, StepLcg(kBase, 65536u)).has_value());

    // 1 step backwards == 2^32 - 1 steps forward (exercises bit 31 in mask shift under UBSan).
    CHECK(!StepsToReachSeed(StepLcg(kBase, 1u), kBase).has_value());

    // Negative signed seeds crossing INT32_MIN/INT32_MAX boundary.
    constexpr std::int32_t kNeg = -1833174379;
    CHECK(StepsToReachSeed(kNeg, StepLcg(kNeg, 4217u)) == std::optional<std::uint16_t>{4217u});
}

void TestMatchSettingsOffsetsAndSentinels()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    CHECK(kSmash64FamilyVersion == 7u && kMatchSettingsPayloadSize == 100u && kItemUpdatePayloadSize == 34u);

    RmgrWriter w;
    const std::size_t base = InitSmash64Writer(w);

    MatchSettingsInput in{};
    in.matchInfo.stageId = 0x06u;
    in.matchInfo.gameType = 0x03u;
    in.matchInfo.stockCountSetting = 0x04u;
    in.matchInfo.timeLimitMinutes = 0x08u;
    in.matchInfo.damageRatio = 0x96u;
    in.matchInfo.itemFrequency = 0x05u;
    in.matchInfo.teamsEnabled = true;
    in.matchInfo.handicapMode = 0x02u;
    in.matchInfo.teamAttack = true;
    in.matchInfo.rngSeed = -0x12345678;
    in.matchInfo.itemToggles = 0x89ABCDEFu;
    in.matchInfo.backupErrorFlags = 0x02u;

    for (std::size_t p = 0; p < 4u; ++p)
    {
        in.ports[p].seated = (p < 2u);
        in.ports[p].characterId = static_cast<std::uint8_t>(0x10u + p);
        in.ports[p].costumeId = static_cast<std::uint8_t>(0x20u + p);
        in.ports[p].teamColor = static_cast<std::uint8_t>(0x30u + p);
        in.ports[p].team = static_cast<std::uint8_t>(0x40u + p);
        in.ports[p].handicap = static_cast<std::uint8_t>(0x50u + p);
        in.ports[p].cpuLevel = static_cast<std::uint8_t>(0x60u + p);
    }

    std::array<std::uint8_t, 39> toggles{};
    for (std::size_t i = 0; i < 39u; ++i) { toggles[i] = static_cast<std::uint8_t>(0x70u + i); }
    in.legacyRemixToggles = toggles;
    in.extendedItemToggles = 0x01234567u;
    in.sceneCapture = SceneCapture{
        /*sceneSeed=*/0x11223344,
        /*sceneSeedPrev=*/0x55667788,
        /*sceneFrameCounter=*/0x99AABBCCu,
        /*draws=*/std::optional<std::uint16_t>{0x0F48u},
    };

    CHECK(WriteMatchSettings(w, in));
    const std::vector<std::uint8_t> bytes = w.CopyBytes();
    CHECK(bytes.size() == base + 1u + 100u);
    CHECK(bytes[base] == 0x08u);

    // Offsets verified directly against docs/RMGR_SPEC.md §5.1 table.
    const std::uint8_t* p = bytes.data() + base + 1u;
    CHECK(p[0x00] == 0x06u); // stageId
    CHECK(p[0x01] == 0x03u); // gameType
    CHECK(p[0x02] == 0x04u); // stockCountSetting
    CHECK(p[0x03] == 0x08u); // timeLimitMinutes
    CHECK(p[0x04] == 0x96u); // damageRatio
    CHECK(p[0x05] == 0x05u); // itemFrequency
    CHECK(p[0x06] == 0x01u); // teamsEnabled
    CHECK(p[0x07] == 0x02u); // handicapMode
    for (std::size_t i = 0; i < 4u; ++i)
    {
        CHECK(p[0x08 + i] == static_cast<std::uint8_t>(0x10u + i)); // characterId
        CHECK(p[0x0C + i] == static_cast<std::uint8_t>(0x20u + i)); // costumeId
        CHECK(p[0x10 + i] == static_cast<std::uint8_t>(0x30u + i)); // teamColor
        CHECK(p[0x14 + i] == static_cast<std::uint8_t>(0x40u + i)); // portTeam
        // Unseated ports (2, 3) leave handicap and cpuLevel at 0.
        CHECK(p[0x18 + i] == (i < 2u ? static_cast<std::uint8_t>(0x50u + i) : 0u));
        CHECK(p[0x1C + i] == (i < 2u ? static_cast<std::uint8_t>(0x60u + i) : 0u));
    }
    CHECK(ReadLeS32(p + 0x20) == -0x12345678); // rngSeed
    for (std::size_t i = 0; i < 39u; ++i)
    {
        CHECK(p[0x24 + i] == static_cast<std::uint8_t>(0x70u + i)); // legacy toggles
    }
    CHECK(p[0x4B] == 0x01u);                     // teamAttack
    CHECK(ReadLeS32(p + 0x4C) == 0x11223344);    // sceneSeed
    CHECK(p[0x50] == 0x01u);                     // sceneSeedValid
    CHECK(ReadLe16(p + 0x51) == 0x0F48u);        // sceneSeedDraws
    CHECK(ReadLeS32(p + 0x53) == 0x55667788);    // sceneSeedPrev
    CHECK(ReadLe32(p + 0x57) == 0x99AABBCCu);    // sceneFrameCounter
    CHECK(ReadLe64(p + 0x5B) == 0x0123456789ABCDEFULL); // itemToggles
    CHECK(p[0x63] == 0x02u);                     // backupErrorFlags (familyVersion 6)

    // Unverified scene capture (draws == nullopt): keeps sceneSeed/Prev/Sfc, writes valid=0, draws=0.
    const std::size_t base2 = InitSmash64Writer(w);
    in.sceneCapture->draws = std::nullopt;
    in.legacyRemixToggles = std::nullopt;
    in.extendedItemToggles = std::nullopt;
    CHECK(WriteMatchSettings(w, in));
    const std::vector<std::uint8_t> b2 = w.CopyBytes();
    const std::uint8_t* p2 = b2.data() + base2 + 1u;
    for (std::size_t i = 0; i < 39u; ++i) { CHECK(p2[0x24 + i] == 0u); }
    CHECK(ReadLeS32(p2 + 0x4C) == 0x11223344);
    CHECK(p2[0x50] == 0u && ReadLe16(p2 + 0x51) == 0u);
    CHECK(ReadLeS32(p2 + 0x53) == 0x55667788 && ReadLe32(p2 + 0x57) == 0x99AABBCCu);
    CHECK(ReadLe64(p2 + 0x5B) == 0x0000000089ABCDEFULL);

    // No screen switch observed (sceneCapture == nullopt): all five scene fields are 0.
    const std::size_t base3 = InitSmash64Writer(w);
    in.sceneCapture = std::nullopt;
    CHECK(WriteMatchSettings(w, in));
    const std::vector<std::uint8_t> b3 = w.CopyBytes();
    const std::uint8_t* p3 = b3.data() + base3 + 1u;
    CHECK(ReadLeS32(p3 + 0x4C) == 0 && p3[0x50] == 0u && ReadLe16(p3 + 0x51) == 0u);
    CHECK(ReadLeS32(p3 + 0x53) == 0 && ReadLe32(p3 + 0x57) == 0u);
}

void TestRemixSettingsChunkBoundaries()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    auto verifyCount = [](std::size_t count, std::uint8_t kind, std::uint8_t src) {
        RmgrWriter w;
        const std::size_t base = InitSmash64Writer(w);
        std::vector<std::uint32_t> vals(count);
        for (std::size_t i = 0; i < count; ++i) { vals[i] = static_cast<std::uint32_t>(0xA0000000u + i); }

        CHECK(WriteRemixSettingsKind(w, kind, src, vals));
        const std::vector<std::uint8_t> bytes = w.CopyBytes();
        const std::size_t expectedChunks = (count == 0u) ? 1u : ((count + 63u) / 64u);
        CHECK(bytes.size() == base + expectedChunks * (1u + 268u));

        for (std::size_t c = 0; c < expectedChunks; ++c)
        {
            const std::uint8_t* ev = bytes.data() + base + c * 269u;
            CHECK(ev[0] == 0x0Fu);
            const std::uint8_t* p = ev + 1u;
            // Offsets from docs/RMGR_SPEC.md §5.8.
            CHECK(p[0x00] == kind);
            CHECK(p[0x01] == src);
            CHECK(p[0x02] == 0u && p[0x03] == 0u); // reserved[2]
            CHECK(ReadLe32(p + 0x04) == static_cast<std::uint32_t>(count));
            CHECK(ReadLe32(p + 0x08) == static_cast<std::uint32_t>(c * 64u));
            for (std::size_t j = 0; j < 64u; ++j)
            {
                const std::size_t idx = c * 64u + j;
                const std::uint32_t expected = (idx < count) ? vals[idx] : 0u;
                CHECK(ReadLe32(p + 0x0C + j * 4u) == expected);
            }
        }
    };

    verifyCount(0u, 0u, 1u);
    verifyCount(1u, 2u, 0u);
    verifyCount(64u, 1u, 0u);
    verifyCount(65u, 1u, 1u);
    verifyCount(531u, 0u, 0u);
}

void TestPerFrameAndResultEvents()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    RmgrWriter w;
    const std::size_t base = InitSmash64Writer(w);

    // 1. StateFrame (0x04, 71 bytes, §5.2) with distinct sentinels, negative floats, and -0.0f.
    PortMatchInfo pm{};
    pm.characterId = 0x0Bu;
    pm.stocksRemaining = -1;
    pm.comboHitCount = 0x11223344u;
    pm.comboDamage = 0x55667788u;

    PortPlayerState st{};
    st.actionStateId = 0x0123u;
    st.positionX = -123.5f;
    st.positionY = -0.0f; // 0x80000000
    st.facingDirection = -1;
    st.velocityX = -45.25f;
    st.velocityY = 67.75f;
    st.damagePercent = 0x000001A4u;
    st.jumpsRemaining = -3; // clamped to 0
    st.groundedState = 0x01u;
    st.hurtboxState = 0x03u;
    st.hitstunCounter = 0x0246u;
    st.actionFrameCounter = 0x00010203u;
    st.scaleX = 1.25f;
    st.scaleY = 0.75f;
    st.characterSpecific = -7;
    st.shieldHealth = 55;
    st.specialHitStatus = 0x02u;
    st.knockbackResist = 140.0f;

    CHECK(WriteStateFrame(w, -392, 2u, pm, st));
    const std::vector<std::uint8_t> sfBytes = w.CopyBytes();
    CHECK(sfBytes.size() == base + 1u + 71u);
    CHECK(sfBytes[base] == 0x04u);
    const std::uint8_t* p = sfBytes.data() + base + 1u;
    CHECK(ReadLeS32(p + 0x00) == -392);
    CHECK(p[0x04] == 2u && p[0x05] == 0x0Bu && ReadLe16(p + 0x06) == 0x0123u);
    CHECK(ReadLe32(p + 0x08) == std::bit_cast<std::uint32_t>(-123.5f));
    CHECK(ReadLe32(p + 0x0C) == 0x80000000u); // exact -0.0f bit pattern
    CHECK(ReadLeS32(p + 0x10) == -1);
    CHECK(ReadLe32(p + 0x14) == std::bit_cast<std::uint32_t>(-45.25f));
    CHECK(ReadLe32(p + 0x18) == std::bit_cast<std::uint32_t>(67.75f));
    CHECK(ReadLe32(p + 0x1C) == 0x000001A4u);
    CHECK(static_cast<std::int8_t>(p[0x20]) == -1);
    CHECK(p[0x21] == 0u); // negative jumpsRemaining clamped to 0
    CHECK(p[0x22] == 0x01u && p[0x23] == 0x03u && ReadLe16(p + 0x24) == 0x0246u);
    CHECK(ReadLe32(p + 0x26) == 0x00010203u);
    CHECK(ReadLe32(p + 0x2A) == 0x11223344u && ReadLe32(p + 0x2E) == 0x55667788u);
    CHECK(ReadLe32(p + 0x32) == std::bit_cast<std::uint32_t>(1.25f));
    CHECK(ReadLe32(p + 0x36) == std::bit_cast<std::uint32_t>(0.75f));
    CHECK(ReadLeS32(p + 0x3A) == -7 && ReadLeS32(p + 0x3E) == 55);
    CHECK(p[0x42] == 0x02u && ReadLe32(p + 0x43) == std::bit_cast<std::uint32_t>(140.0f));

    // Invalid port >= 4 fails StateFrame and marks writer failed.
    CHECK(!WriteStateFrame(w, 0, 4u, pm, st) && w.Failed());

    // 2. ItemUpdate (0x06, 34 bytes, §5.3), StageHazardUpdate (0x07, 5 bytes, §5.4),
    //    RngSeed (0x0C, 8 bytes, §5.6), PauseFrame (0x0D, 14 bytes, §5.7), MatchResult (0x09, 4 bytes, §5.5).
    const std::size_t b = InitSmash64Writer(w);
    const ItemObject item{0x8032C3A0u, 5u, -4, -10.5f, -0.0f, 50.25f, 1.5f, 2.25f, 2u};
    CHECK(WriteItemUpdate(w, 549, item));
    CHECK(EncodeStageHazardFlags({false, false}) == 0x00u);
    CHECK(EncodeStageHazardFlags({false, true}) == 0x00u);
    CHECK(EncodeStageHazardFlags({true, false}) == 0x01u);
    CHECK(EncodeStageHazardFlags({true, true}) == 0x03u);
    CHECK(WriteStageHazardUpdate(w, 549, EncodeStageHazardFlags({true, true})));
    CHECK(WriteRngSeed(w, -392, -1833174379));
    CHECK(WritePauseFrame(w, 549, 17u, 3u, ControllerInput{0xA010u, -80, 64}, 1u));
    // MatchResult: seated ports write stocksRemaining (including -1 eliminated and 0 last stock);
    // unseated port 3 has stale stocksRemaining=3 that must be mapped to -1 per §5.5.
    std::array<PortMatchInfo, 4> endPorts{};
    endPorts[0].seated = true;  endPorts[0].stocksRemaining = 2;
    endPorts[1].seated = true;  endPorts[1].stocksRemaining = -1;
    endPorts[2].seated = true;  endPorts[2].stocksRemaining = 0;
    endPorts[3].seated = false; endPorts[3].stocksRemaining = 3;
    CHECK(WriteMatchResult(w, endPorts));

    const std::vector<std::uint8_t> all = w.CopyBytes();
    std::size_t off = b;

    CHECK(all[off] == 0x06u);
    const std::uint8_t* it = all.data() + off + 1u;
    CHECK(ReadLeS32(it + 0x00) == 549 && ReadLe32(it + 0x04) == 0x8032C3A0u);
    CHECK(it[0x08] == 5u && ReadLeS32(it + 0x09) == -4);
    CHECK(ReadLe32(it + 0x0D) == std::bit_cast<std::uint32_t>(-10.5f));
    CHECK(ReadLe32(it + 0x11) == 0x80000000u);
    CHECK(ReadLe32(it + 0x15) == std::bit_cast<std::uint32_t>(50.25f));
    CHECK(ReadLe32(it + 0x19) == std::bit_cast<std::uint32_t>(1.5f));
    CHECK(ReadLe32(it + 0x1D) == std::bit_cast<std::uint32_t>(2.25f));
    CHECK(it[0x21] == 2u); // holderPort
    off += 1u + 34u;

    CHECK(all[off] == 0x07u);
    CHECK(ReadLeS32(all.data() + off + 1u + 0x00) == 549 && all[off + 1u + 0x04] == 0x03u);
    off += 1u + 5u;

    CHECK(all[off] == 0x0Cu);
    CHECK(ReadLeS32(all.data() + off + 1u + 0x00) == -392);
    CHECK(ReadLeS32(all.data() + off + 1u + 0x04) == -1833174379);
    off += 1u + 8u;

    CHECK(all[off] == 0x0Du);
    const std::uint8_t* pf = all.data() + off + 1u;
    CHECK(ReadLeS32(pf + 0x00) == 549 && ReadLe32(pf + 0x04) == 17u);
    CHECK(pf[0x08] == 3u && ReadLe16(pf + 0x09) == 0xA010u);
    CHECK(static_cast<std::int8_t>(pf[0x0B]) == -80 && static_cast<std::int8_t>(pf[0x0C]) == 64);
    CHECK(pf[0x0D] == 1u);
    off += 1u + 14u;

    CHECK(all[off] == 0x09u);
    CHECK(static_cast<std::int8_t>(all[off + 1u + 0]) == 2);
    CHECK(static_cast<std::int8_t>(all[off + 1u + 1]) == -1);
    CHECK(static_cast<std::int8_t>(all[off + 1u + 2]) == 0);
    CHECK(static_cast<std::int8_t>(all[off + 1u + 3]) == -1);
    off += 1u + 4u;
    CHECK(off == all.size());

    // Invalid port >= 4 fails PauseFrame and marks writer failed.
    CHECK(!WritePauseFrame(w, 0, 0u, 4u, ControllerInput{}, 0u) && w.Failed());
}

void TestGoldenFv7ByteEquivalence()
{
    using namespace rmgk::replay;
    using namespace rmgk::replay::smash64;

    // Hand-transcribed exact wire bytes for the first MatchSettings, StateFrame, ItemUpdate,
    // and RngSeed events from a real fv5 Smash Remix match,
    // with the fv6 backupErrorFlags byte (0) appended to MatchSettings and the fv7 holderPort
    // byte (0xFF, not held) appended to ItemUpdate.
    constexpr std::array<std::uint8_t, 101> kGoldenMatchSettings = {
        0x08, 0x06, 0x03, 0x03, 0x08, 0x64, 0x00, 0x00, 0x00, 0x00, 0x09, 0x1C, 0x1C,
        0x02, 0x02, 0x00, 0x00, 0x00, 0x01, 0x04, 0x04, 0x00, 0x01, 0x02, 0x03, 0x09,
        0x09, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00, 0xFE, 0x75, 0x7B, 0x13, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xFE,
        0x75, 0x7B, 0x13, 0x01, 0x00, 0x00, 0xFE, 0x75, 0x7B, 0x13, 0x3F, 0x06, 0x00,
        0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0x00, 0x00,
    };
    constexpr std::array<std::uint8_t, 72> kGoldenStateFrame = {
        0x04, 0x78, 0xFE, 0xFF, 0xFF, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0xAF, 0xC4,
        0x00, 0x00, 0x62, 0x44, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x02, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x29,
        0x5C, 0x8F, 0x3F, 0x29, 0x5C, 0x8F, 0x3F, 0x00, 0x00, 0x00, 0x00, 0x37, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
    };
    constexpr std::array<std::uint8_t, 35> kGoldenItemUpdate = {
        0x06, 0x25, 0x02, 0x00, 0x00, 0xA0, 0xC3, 0x32, 0x80, 0x05, 0x00, 0x00, 0x00,
        0x00, 0x75, 0x74, 0x92, 0xC4, 0x6B, 0xDA, 0x37, 0x44, 0x1F, 0x82, 0x4B, 0x42,
        0x00, 0x00, 0x80, 0x3F, 0x00, 0x00, 0x80, 0x3F, 0xFF,
    };
    constexpr std::array<std::uint8_t, 9> kGoldenRngSeed = {
        0x0C, 0x78, 0xFE, 0xFF, 0xFF, 0x95, 0xFA, 0xBB, 0x92,
    };

    auto checkExact = [](const std::vector<std::uint8_t>& buf, std::size_t off,
                         std::span<const std::uint8_t> expected) {
        CHECK(buf.size() == off + expected.size());
        if (buf.size() == off + expected.size())
        {
            CHECK(std::memcmp(buf.data() + off, expected.data(), expected.size()) == 0);
        }
    };

    RmgrWriter w;

    // 1. MatchSettings golden match.
    std::size_t base = InitSmash64Writer(w);
    MatchSettingsInput ms{};
    ms.matchInfo.stageId = 6u;
    ms.matchInfo.gameType = 3u;
    ms.matchInfo.stockCountSetting = 3u;
    ms.matchInfo.timeLimitMinutes = 8u;
    ms.matchInfo.damageRatio = 100u;
    ms.matchInfo.itemFrequency = 0u;
    ms.matchInfo.teamsEnabled = false;
    ms.matchInfo.handicapMode = 0u;
    ms.matchInfo.teamAttack = true;
    ms.matchInfo.rngSeed = 326858238;
    ms.matchInfo.itemToggles = 0xFFFFFFFFu;
    ms.ports[0] = PortMatchInfo{3u, 9u, 0u, true, 0u, 2u, 0u, 0u, 3, 0u, 0u};
    ms.ports[1] = PortMatchInfo{3u, 9u, 0u, true, 9u, 2u, 1u, 1u, 3, 0u, 0u};
    ms.ports[2] = PortMatchInfo{3u, 9u, 2u, false, 28u, 0u, 2u, 4u, 0, 0u, 0u};
    ms.ports[3] = PortMatchInfo{3u, 9u, 2u, false, 28u, 0u, 3u, 4u, 0, 0u, 0u};
    std::array<std::uint8_t, 39> legacy{};
    legacy[9] = 1u; // improvedAI
    ms.legacyRemixToggles = legacy;
    ms.extendedItemToggles = 1u;
    ms.sceneCapture = SceneCapture{
        326858238, 326858238, 1599u, StepsToReachSeed(326858238, 326858238)};
    CHECK(WriteMatchSettings(w, ms));
    checkExact(w.CopyBytes(), base, kGoldenMatchSettings);

    // 2. StateFrame golden match.
    base = InitSmash64Writer(w);
    PortMatchInfo sfPort{};
    sfPort.characterId = 0u;
    sfPort.stocksRemaining = 3;
    PortPlayerState sfState{};
    sfState.actionStateId = 5u;
    sfState.positionX = -1400.0f;
    sfState.positionY = 904.0f;
    sfState.facingDirection = 1;
    sfState.jumpsRemaining = 2;
    sfState.groundedState = 0u;
    sfState.hurtboxState = 1u;
    sfState.scaleX = std::bit_cast<float>(0x3F8F5C29u);
    sfState.scaleY = std::bit_cast<float>(0x3F8F5C29u);
    sfState.shieldHealth = 55;
    sfState.specialHitStatus = 1u;
    CHECK(WriteStateFrame(w, -392, 0u, sfPort, sfState));
    checkExact(w.CopyBytes(), base, kGoldenStateFrame);

    // 3. ItemUpdate golden match.
    base = InitSmash64Writer(w);
    const ItemObject goldenItem{
        0x8032C3A0u, 5u, 0,
        std::bit_cast<float>(0xC4927475u),
        std::bit_cast<float>(0x4437DA6Bu),
        std::bit_cast<float>(0x424B821Fu),
        1.0f, 1.0f, 0xFFu,
    };
    CHECK(WriteItemUpdate(w, 549, goldenItem));
    checkExact(w.CopyBytes(), base, kGoldenItemUpdate);

    // 4. RngSeed golden match.
    base = InitSmash64Writer(w);
    CHECK(WriteRngSeed(w, -392, -1833174379));
    checkExact(w.CopyBytes(), base, kGoldenRngSeed);
}
} // namespace

int main()
{
    TestWriteExtensionEventValidationAndAtomicity();
    TestStepsToReachSeed();
    TestMatchSettingsOffsetsAndSentinels();
    TestRemixSettingsChunkBoundaries();
    TestPerFrameAndResultEvents();
    TestGoldenFv7ByteEquivalence();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_format: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_format: all checks passed\n");
    return EXIT_SUCCESS;
}
