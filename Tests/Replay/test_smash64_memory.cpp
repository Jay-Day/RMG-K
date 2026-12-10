/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64Memory.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

// Synthetic N64 RDRAM storing host-endian 32-bit words matching mupen64plus-core's layout.
class FakeRdram
{
  public:
    explicit FakeRdram(std::size_t byteSize = 0x00400000u)
        : words_(byteSize / 4u, 0u)
    {
    }

    rmgk::replay::RdramView View() const noexcept
    {
        return rmgk::replay::RdramView(this->words_.data(), this->words_.size() * 4u);
    }

    std::uint32_t& WordAt(std::uint32_t addr)
    {
        return this->words_[(addr & 0x007FFFFFu) / 4u];
    }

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

void TestResolveRomVariant()
{
    using namespace rmgk::replay::smash64;

    CHECK(ResolveRomVariant("SmashRemix2.0.1") == RomVariant::Remix);
    CHECK(ResolveRomVariant("Super Smash Bros. (U) [!]") == RomVariant::VanillaNa);
    CHECK(ResolveRomVariant("Nintendo All-Star! Dairantou Smash Brothers (J) [!]") == RomVariant::VanillaJp);
    CHECK(ResolveRomVariant("19XX TE 1.6") == RomVariant::Te16Na);
    CHECK(ResolveRomVariant("19XXTEJ 1.1") == RomVariant::Te16Jp);

    // Unknown and near-miss names must never match. Note: 19XXTEJ 1.6 resolves via CRC
    // fallback in mupen64plus.ini to "19XXTEJ 1.1", so "19XXTEJ 1.6" is never produced.
    CHECK(ResolveRomVariant("") == RomVariant::Unknown);
    CHECK(ResolveRomVariant("Super Smash Bros. (USA)") == RomVariant::Unknown);
    CHECK(ResolveRomVariant("SmashRemix2.0.0") == RomVariant::Unknown);
    CHECK(ResolveRomVariant("19XXTEJ 1.6") == RomVariant::Unknown);
    CHECK(ResolveRomVariant("Super Mario 64 (U) [!]") == RomVariant::Unknown);
}

void TestWordSwapByteOrderAndGlobals()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    // Explicit word-swap check: write a single host-endian 32-bit word at 0x800A4AD0
    // where byte 0 (MSB) is currentScreen = 0x16, and verify RdramView extracts it.
    ram.WordAt(0x800A4AD0u) = 0x16AABBCCu;
    ram.WriteS32(0x8003B940u, -123456789);

    const auto v = ram.View();
    CHECK(ReadCurrentScreen(v, RomVariant::VanillaNa) == kVsBattleScreenId);
    CHECK(ReadCurrentScreen(v, RomVariant::Remix) == kVsBattleScreenId);
    CHECK(ReadCurrentScreen(v, RomVariant::Te16Na) == kVsBattleScreenId);
    CHECK(ReadRngSeed(v, RomVariant::VanillaNa) == -123456789);

    // JP globals live at shifted addresses.
    ram.WriteU8(0x800A2A90u, 0x10u);
    ram.WriteS32(0x8003BD50u, 0x13572468);
    CHECK(ReadCurrentScreen(v, RomVariant::VanillaJp) == 0x10u);
    CHECK(ReadCurrentScreen(v, RomVariant::Te16Jp) == 0x10u);
    CHECK(ReadRngSeed(v, RomVariant::VanillaJp) == 0x13572468);

    // Negative cases: Unknown variant and empty view.
    const rmgk::replay::RdramView empty;
    CHECK(!ReadCurrentScreen(v, RomVariant::Unknown).has_value());
    CHECK(!ReadCurrentScreen(empty, RomVariant::VanillaNa).has_value());
    CHECK(!ReadRngSeed(v, RomVariant::Unknown).has_value());
    CHECK(!ReadRngSeed(empty, RomVariant::VanillaNa).has_value());
}

void TestMatchInfoAndPortMatchInfo()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    // Distinct values per field so swapping/aliasing offsets (e.g. teams/handicap/teamAttack/
    // gameStatus/gameType/stockCount or reading matchResetFlag from SCBattleState) fails.
    ram.WriteU32(0x800A50E8u, kMi);
    ram.WriteU8(kMi + 0x01u, 0x06u);         // stageId: Dream Land
    ram.WriteU8(kMi + 0x02u, 1u);            // teamsEnabled: true
    ram.WriteU8(kMi + 0x03u, 3u);            // gameType: stock+time (distinct from stockCount)
    ram.WriteU8(kMi + 0x06u, 8u);            // timeLimitMinutes
    ram.WriteU8(kMi + 0x07u, 4u);            // stockCountSetting (0-based -> 5 stocks)
    ram.WriteU8(kMi + 0x08u, 2u);            // handicapMode: auto (non-zero, distinct from teamAttack=0)
    ram.WriteU8(kMi + 0x09u, 0u);            // teamAttack: false
    ram.WriteU8(kMi + 0x0Bu, 100u);          // damageRatio: 100%
    ram.WriteU32(kMi + 0x0Cu, 0x12345678u);  // itemToggles
    ram.WriteU8(kMi + 0x11u, 5u);            // gameStatus: ended (distinct from teams=1, handicap=2)
    ram.WriteU8(kMi + 0x1Cu, 7u);            // itemFrequency
    ram.WriteU8(0x800A4AE2u, 1u);            // global matchResetFlag = true
    ram.WriteS32(0x8003B940u, 424242);

    const auto v = ram.View();
    const auto mi = ReadMatchInfo(v, RomVariant::VanillaNa);
    CHECK(mi.has_value());
    if (mi)
    {
        CHECK(mi->matchInfoPtr == kMi);
        CHECK(mi->stageId == 0x06u);
        CHECK(mi->teamsEnabled && !mi->teamAttack && mi->matchWasReset);
        CHECK(mi->gameType == 3u && mi->timeLimitMinutes == 8u && mi->stockCountSetting == 4u);
        CHECK(mi->handicapMode == 2u && mi->damageRatio == 100u && mi->itemFrequency == 7u);
        CHECK(mi->itemToggles == 0x12345678u && mi->gameStatus == 5u && mi->rngSeed == 424242);
    }

    // Flip booleans independently (teams=0 while handicap=2, teamAttack=1, global resetFlag=0).
    ram.WriteU8(kMi + 0x02u, 0u);
    ram.WriteU8(kMi + 0x09u, 1u);
    ram.WriteU8(0x800A4AE2u, 0u);
    const auto mi2 = ReadMatchInfo(v, RomVariant::VanillaNa);
    CHECK(mi2.has_value() && !mi2->teamsEnabled && mi2->teamAttack && !mi2->matchWasReset && mi2->handicapMode == 2u);

    // Port 2 SCPlayerData at kMi + 0x20 + 2 * 0x74.
    const std::uint32_t p2 = kMi + 0x20u + 2u * 0x74u;
    ram.WriteU8(p2 + 0x00u, 9u);   // cpuLevel
    ram.WriteU8(p2 + 0x01u, 7u);   // handicap
    ram.WriteU8(p2 + 0x02u, 0u);   // human
    ram.WriteU8(p2 + 0x03u, 11u);  // character
    ram.WriteU8(p2 + 0x05u, 1u);   // team
    ram.WriteU8(p2 + 0x06u, 3u);   // costume
    ram.WriteU8(p2 + 0x08u, 2u);   // teamColor
    ram.WriteU8(p2 + 0x0Bu, static_cast<std::uint8_t>(-1)); // eliminated (-1 stocks)
    ram.WriteU32(p2 + 0x50u, 64u); // comboDamage
    ram.WriteU32(p2 + 0x54u, 4u);  // comboHitCount

    const auto pm = ReadPortMatchInfo(v, kMi, 2);
    CHECK(pm.has_value());
    if (pm)
    {
        CHECK(pm->cpuLevel == 9u && pm->handicap == 7u && pm->slotType == 0u && pm->seated);
        CHECK(pm->characterId == 11u && pm->costumeId == 3u && pm->team == 1u && pm->teamColor == 2u);
        CHECK(pm->stocksRemaining == -1 && pm->comboDamage == 64u && pm->comboHitCount == 4u);
    }

    // Empty port (slotType == 2).
    ram.WriteU8(kMi + 0x20u + 3u * 0x74u + 0x02u, 2u);
    const auto pm3 = ReadPortMatchInfo(v, kMi, 3);
    CHECK(pm3.has_value() && !pm3->seated && pm3->slotType == 2u);

    // JP MatchInfo uses shifted matchInfoPtr (0x800A30A8), matchResetFlag (0x800A2AA2), rngSeed (0x8003BD50).
    ram.WriteU32(0x800A30A8u, kMi);
    ram.WriteU8(0x800A2AA2u, 1u);
    ram.WriteS32(0x8003BD50u, 777777);
    const auto jpMi = ReadMatchInfo(v, RomVariant::VanillaJp);
    CHECK(jpMi.has_value() && jpMi->matchInfoPtr == kMi && jpMi->matchWasReset && jpMi->rngSeed == 777777);

    // Negative cases: null/KSEG1 pointer, struct spilling past 4 MiB, bad port, Unknown variant.
    CHECK(!ReadMatchInfo(v, RomVariant::Unknown).has_value());
    ram.WriteU32(0x800A50E8u, 0x00000000u);
    CHECK(!ReadMatchInfo(v, RomVariant::VanillaNa).has_value());
    ram.WriteU32(0x800A50E8u, 0xA0200000u); // KSEG1 rejected (KSEG0 only)
    CHECK(!ReadMatchInfo(v, RomVariant::VanillaNa).has_value());
    ram.WriteU32(0x800A50E8u, 0x803FFFF0u); // spills past 4 MiB (+0x1C OOB)
    CHECK(!ReadMatchInfo(v, RomVariant::VanillaNa).has_value());
    CHECK(!ReadPortMatchInfo(v, kMi, -1).has_value());
    CHECK(!ReadPortMatchInfo(v, kMi, 4).has_value());
    CHECK(!ReadPortMatchInfo(v, 0xA0200000u, 0).has_value());
    CHECK(!ReadPortMatchInfo(v, 0x803FFFF0u, 0).has_value());
    CHECK(!ReadPortMatchInfo(v, 0x00100000u, 0).has_value());
}

void TestFighterStateAndHitstunMasking()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    constexpr std::uint32_t kGObj = 0x80210000u;
    constexpr std::uint32_t kPs = 0x80220000u;
    constexpr std::uint32_t kTopJoint = 0x80230000u;
    constexpr std::uint32_t kPos = 0x80231000u;
    constexpr std::uint32_t kAttr = 0x80232000u;

    const std::uint32_t p0 = kMi + 0x20u;
    ram.WriteU32(p0 + 0x58u, kGObj);
    ram.WriteU32(kGObj + 0x84u, kPs);

    ram.WriteU32(kPs + 0x1Cu, 17u);    // actionFrame
    ram.WriteU32(kPs + 0x24u, 55u);    // DamageFlyRoll
    ram.WriteU32(kPs + 0x2Cu, 104u);   // damagePercent
    ram.WriteS32(kPs + 0x34u, 48);     // shieldHealth
    ram.WriteS32(kPs + 0x44u, -1);     // facing left
    ram.WriteF32(kPs + 0x48u, -12.5f); // velX
    ram.WriteF32(kPs + 0x4Cu, 34.25f); // velY
    ram.WriteU32(kPs + 0x78u, kPos);
    ram.WriteU8(kPs + 0x148u, 1u);     // jumpsUsed (u8!)
    ram.WriteU32(kPs + 0x14Cu, 1u);    // airborne
    ram.WriteU32(kPs + 0x18Cu, 0u);    // statusFlags (is_hitstun = 0)
    ram.WriteU16(kPs + 0x1BCu, 0x8000u);
    ram.WriteU8(kPs + 0x1C2u, static_cast<std::uint8_t>(-40));
    ram.WriteU8(kPs + 0x1C3u, 75u);
    ram.WriteU8(kPs + 0x5AFu, 2u);     // specialHitStatus
    ram.WriteU8(kPs + 0x5BBu, 1u);     // hurtboxState
    ram.WriteF32(kPs + 0x7E8u, 140.0f); // knockbackResist
    ram.WriteU32(kPs + 0x7ECu, 0u);    // knockback = 0
    ram.WriteU32(kPs + 0x8E8u, kTopJoint);
    ram.WriteU32(kPs + 0x9C8u, kAttr);
    ram.WriteS32(kPs + 0xADCu, 7);     // Samus full charge
    ram.WriteU16(kPs + 0xB1Au, 0xBEEFu); // stale union value outside hitstun

    ram.WriteF32(kTopJoint + 0x40u, 1.5f);
    ram.WriteF32(kTopJoint + 0x44u, 1.25f);
    ram.WriteF32(kPos + 0x00u, 3418.5f);
    ram.WriteF32(kPos + 0x04u, -1022.25f);
    ram.WriteS32(kAttr + 0x64u, 6);    // Jigglypuff max jumps

    const auto v = ram.View();
    CHECK(HasValidFighter(v, kMi, 0));
    CHECK(!HasValidFighter(v, kMi, 1));
    CHECK(!HasValidFighter(v, kMi, -1));
    CHECK(!HasValidFighter(v, kMi, 4));

    // 1. Outside hitstun: hitstunCounter must be masked to 0 (§5.2).
    const auto s1 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s1.has_value());
    if (s1)
    {
        CHECK(s1->actionStateId == 55u && s1->actionFrameCounter == 17u);
        CHECK(s1->damagePercent == 104u && s1->shieldHealth == 48 && s1->facingDirection == -1);
        CHECK(s1->velocityX == -12.5f && s1->velocityY == 34.25f);
        CHECK(s1->positionX == 3418.5f && s1->positionY == -1022.25f);
        CHECK(s1->scaleX == 1.5f && s1->scaleY == 1.25f);
        CHECK(s1->jumpsRemaining == 5 && s1->groundedState == 1u);
        CHECK(s1->processedButtons == 0x8000u && s1->stickX == -40 && s1->stickY == 75);
        CHECK(s1->hurtboxState == 1u && s1->specialHitStatus == 2u && s1->knockbackResist == 140.0f);
        CHECK(s1->characterSpecific == 7);
        CHECK(s1->hitstunCounter == 0u);
    }

    // 2. Non-zero statusFlags with bit 0 clear must still mask hitstunCounter to 0.
    ram.WriteU32(kPs + 0x18Cu, 0xFFFFFFFEu);
    ram.WriteU16(kPs + 0xB1Au, 0x0154u);
    const auto s1b = ReadPortPlayerState(v, kMi, 0);
    CHECK(s1b.has_value() && s1b->hitstunCounter == 0u);

    // 3. is_hitstun bit 0 set -> full u16 hitstunCounter (> 0xFF) exposed.
    ram.WriteU32(kPs + 0x18Cu, 1u);
    const auto s2 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s2.has_value() && s2->hitstunCounter == 0x0154u);

    // 4. is_hitstun == 0 but knockback != 0 (including -0.0f = 0x80000000 raw u32 per §5.2).
    ram.WriteU32(kPs + 0x18Cu, 0u);
    ram.WriteU32(kPs + 0x7ECu, 0x80000000u);
    const auto s3 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s3.has_value() && s3->hitstunCounter == 0x0154u);

    // 5. Missing optional pointers still return valid state with 0 defaults.
    ram.WriteU32(kPs + 0x8E8u, 0u);
    ram.WriteU32(kPs + 0x78u, 0u);
    ram.WriteU32(kPs + 0x9C8u, 0u);
    const auto s4 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s4.has_value() && s4->scaleX == 0.0f && s4->positionX == 0.0f && s4->jumpsRemaining == 0);

    // 6. Negative cases: OOB port, null/KSEG1 playerObj, FTStruct near end of 4 MiB (+0x24
    //    in bounds, +0xB1A past 4 MiB -> both HasValidFighter and ReadPortPlayerState fail).
    CHECK(!ReadPortPlayerState(v, kMi, 1).has_value());
    CHECK(!ReadPortPlayerState(v, kMi, 4).has_value());
    ram.WriteU32(kGObj + 0x84u, 0xA0220000u); // KSEG1 rejected
    CHECK(!HasValidFighter(v, kMi, 0));
    CHECK(!ReadPortPlayerState(v, kMi, 0).has_value());
    ram.WriteU32(kGObj + 0x84u, 0x803FFFC0u); // +0x24 in bounds, +0xB1A past 4 MiB
    CHECK(!HasValidFighter(v, kMi, 0));
    CHECK(!ReadPortPlayerState(v, kMi, 0).has_value());
}
} // namespace

int main()
{
    TestResolveRomVariant();
    TestWordSwapByteOrderAndGlobals();
    TestMatchInfoAndPortMatchInfo();
    TestFighterStateAndHitstunMasking();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_memory: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_memory: all checks passed\n");
    return EXIT_SUCCESS;
}
