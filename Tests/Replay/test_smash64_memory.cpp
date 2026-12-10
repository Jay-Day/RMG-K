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

#include <array>
#include <bit>
#include <cmath>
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

    void WriteU32(std::uint32_t addr, std::uint32_t v)
    {
        this->WordAt(addr) = v;
    }

    void WriteS32(std::uint32_t addr, std::int32_t v)
    {
        this->WriteU32(addr, static_cast<std::uint32_t>(v));
    }

    void WriteF32(std::uint32_t addr, float v)
    {
        this->WriteU32(addr, std::bit_cast<std::uint32_t>(v));
    }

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

    // Unknown and near-miss names must never match (different dumps/versions shift RDRAM).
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
    // Pause player at 0x801317E4 (aligned word MSB).
    ram.WordAt(0x801317E4u) = 0x02000000u;
    // Controller device port 1 at 0x80045228 + 1 * 0x0A = 0x80045232 (half-word aligned!).
    ram.WriteU16(0x80045232u + 0x00u, 0xA010u);
    ram.WriteU8(0x80045232u + 0x08u, static_cast<std::uint8_t>(-80));
    ram.WriteU8(0x80045232u + 0x09u, static_cast<std::uint8_t>(64));

    const auto v = ram.View();
    CHECK(ReadCurrentScreen(v, RomVariant::VanillaNa) == kVsBattleScreenId);
    CHECK(ReadCurrentScreen(v, RomVariant::Remix) == kVsBattleScreenId);
    CHECK(ReadCurrentScreen(v, RomVariant::Te16Na) == kVsBattleScreenId);
    CHECK(ReadRngSeed(v, RomVariant::VanillaNa) == -123456789);
    CHECK(ReadPausingPort(v, RomVariant::VanillaNa) == 2u);

    const auto ctl = ReadControllerDevice(v, RomVariant::VanillaNa, 1);
    CHECK(ctl.has_value());
    if (ctl)
    {
        CHECK(ctl->buttons == 0xA010u);
        CHECK(ctl->stickX == -80);
        CHECK(ctl->stickY == 64);
    }

    // JP globals live at shifted addresses.
    ram.WriteU8(0x800A2A90u, 0x10u);
    ram.WriteS32(0x8003BD50u, 0x13572468);
    ram.WriteU8(0x8012F374u, 3u);
    ram.WriteU16(0x80045218u + 2u * 0x0Au + 0x00u, 0x4000u);
    ram.WriteU8(0x80045218u + 2u * 0x0Au + 0x08u, 12u);
    ram.WriteU8(0x80045218u + 2u * 0x0Au + 0x09u, static_cast<std::uint8_t>(-5));

    CHECK(ReadCurrentScreen(v, RomVariant::VanillaJp) == 0x10u);
    CHECK(ReadCurrentScreen(v, RomVariant::Te16Jp) == 0x10u);
    CHECK(ReadRngSeed(v, RomVariant::VanillaJp) == 0x13572468);
    CHECK(ReadPausingPort(v, RomVariant::Te16Jp) == 3u);
    const auto jpCtl = ReadControllerDevice(v, RomVariant::VanillaJp, 2);
    CHECK(jpCtl.has_value() && jpCtl->buttons == 0x4000u && jpCtl->stickX == 12 && jpCtl->stickY == -5);

    // Negative cases: Unknown variant, empty view, out-of-range ports.
    const rmgk::replay::RdramView empty;
    CHECK(!ReadCurrentScreen(v, RomVariant::Unknown).has_value());
    CHECK(!ReadCurrentScreen(empty, RomVariant::VanillaNa).has_value());
    CHECK(!ReadRngSeed(v, RomVariant::Unknown).has_value());
    CHECK(!ReadRngSeed(empty, RomVariant::VanillaNa).has_value());
    CHECK(!ReadPausingPort(v, RomVariant::Unknown).has_value());
    CHECK(!ReadPausingPort(empty, RomVariant::VanillaNa).has_value());
    CHECK(!ReadControllerDevice(v, RomVariant::Unknown, 0).has_value());
    CHECK(!ReadControllerDevice(v, RomVariant::VanillaNa, -1).has_value());
    CHECK(!ReadControllerDevice(v, RomVariant::VanillaNa, 4).has_value());
    CHECK(!ReadControllerDevice(empty, RomVariant::VanillaNa, 0).has_value());
}

void TestMatchInfoAndPortMatchInfo()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    constexpr std::uint32_t kMi = 0x80200000u;
    ram.WriteU32(0x800A50E8u, kMi);
    ram.WriteU8(kMi + 0x01u, 0x06u);         // Dream Land
    ram.WriteU8(kMi + 0x02u, 1u);            // teams
    ram.WriteU8(kMi + 0x03u, 3u);            // stock+time
    ram.WriteU8(kMi + 0x06u, 8u);            // 8 min
    ram.WriteU8(kMi + 0x07u, 3u);            // 4 stocks (0-based)
    ram.WriteU8(kMi + 0x08u, 1u);            // handicap on
    ram.WriteU8(kMi + 0x09u, 1u);            // team attack on
    ram.WriteU8(kMi + 0x0Bu, 100u);          // 100% damage ratio
    ram.WriteU32(kMi + 0x0Cu, 0x12345678u);  // item toggles
    ram.WriteU8(kMi + 0x11u, 1u);            // ongoing
    ram.WriteU8(kMi + 0x1Cu, 2u);            // item freq
    ram.WriteU8(0x800A4AE2u, 1u);            // match reset flag
    ram.WriteS32(0x8003B940u, 424242);

    const auto v = ram.View();
    const auto mi = ReadMatchInfo(v, RomVariant::VanillaNa);
    CHECK(mi.has_value());
    if (mi)
    {
        CHECK(mi->matchInfoPtr == kMi);
        CHECK(mi->stageId == 0x06u);
        CHECK(mi->teamsEnabled && mi->teamAttack && mi->matchWasReset);
        CHECK(mi->gameType == 3u && mi->timeLimitMinutes == 8u && mi->stockCountSetting == 3u);
        CHECK(mi->handicapMode == 1u && mi->damageRatio == 100u && mi->itemFrequency == 2u);
        CHECK(mi->itemToggles == 0x12345678u && mi->gameStatus == 1u && mi->rngSeed == 424242);
    }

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

    // Negative cases: bad pointer, struct spilling past 4 MiB, bad port, Unknown variant.
    CHECK(!ReadMatchInfo(v, RomVariant::Unknown).has_value());
    ram.WriteU32(0x800A50E8u, 0x00000000u);
    CHECK(!ReadMatchInfo(v, RomVariant::VanillaNa).has_value());
    ram.WriteU32(0x800A50E8u, 0x803FFFF0u); // spills past 4 MiB (+0x1C OOB)
    CHECK(!ReadMatchInfo(v, RomVariant::VanillaNa).has_value());
    CHECK(!ReadPortMatchInfo(v, kMi, -1).has_value());
    CHECK(!ReadPortMatchInfo(v, kMi, 4).has_value());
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
    CHECK(!HasValidFighter(v, kMi, 1));  // port 1 has null playerObj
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

    // 2. is_hitstun bit set -> raw hitstunCounter exposed.
    ram.WriteU32(kPs + 0x18Cu, 1u);
    ram.WriteU16(kPs + 0xB1Au, 84u);
    const auto s2 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s2.has_value() && s2->hitstunCounter == 84u);

    // 3. is_hitstun == 0 but knockback != 0 (wall-bounce hitstun) -> raw hitstunCounter exposed.
    ram.WriteU32(kPs + 0x18Cu, 0u);
    ram.WriteF32(kPs + 0x7ECu, 50.0f);
    const auto s3 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s3.has_value() && s3->hitstunCounter == 84u);

    // 4. Missing optional pointers still return valid state with 0 defaults.
    ram.WriteU32(kPs + 0x8E8u, 0u);
    ram.WriteU32(kPs + 0x78u, 0u);
    ram.WriteU32(kPs + 0x9C8u, 0u);
    const auto s4 = ReadPortPlayerState(v, kMi, 0);
    CHECK(s4.has_value() && s4->scaleX == 0.0f && s4->positionX == 0.0f && s4->jumpsRemaining == 0);

    // 5. Negative cases: OOB port, null playerObj, FTStruct near end of 4 MiB.
    CHECK(!ReadPortPlayerState(v, kMi, 1).has_value());
    CHECK(!ReadPortPlayerState(v, kMi, 4).has_value());
    ram.WriteU32(kGObj + 0x84u, 0x803FFFC0u); // +0xB1A past 4 MiB
    CHECK(!ReadPortPlayerState(v, kMi, 0).has_value());
}

void TestItemObjectsAndStageHazards()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    auto makeNode = [&](std::uint32_t gobj, std::uint32_t next, std::uint8_t linkId,
                        std::uint32_t dobj, std::uint32_t ud, std::int32_t kind,
                        float x, float y, float z, float sx, float sy) {
        ram.WriteU32(gobj + 0x04u, next);
        ram.WriteU8(gobj + 0x0Cu, linkId);
        ram.WriteU32(gobj + 0x74u, dobj);
        ram.WriteU32(gobj + 0x84u, ud);
        if (dobj != 0)
        {
            ram.WriteF32(dobj + 0x1Cu, x);
            ram.WriteF32(dobj + 0x20u, y);
            ram.WriteF32(dobj + 0x24u, z);
            ram.WriteF32(dobj + 0x40u, sx);
            ram.WriteF32(dobj + 0x44u, sy);
        }
        if (ud != 0) { ram.WriteS32(ud + 0x0Cu, kind); }
    };

    // Item list (gGCCommonLinks[4] at 0x800466F0 + 16 = 0x80046700):
    //   item1 (held near origin -> skipped) -> item2 (wrong linkId -> skipped) -> item3 (free -> kept)
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80240000u);
    makeNode(0x80240000u, 0x80240100u, 4u, 0x80250000u, 0x80260000u, 11, 2.0f, -3.0f, 1.0f, 1.0f, 1.0f);
    makeNode(0x80240100u, 0x80240200u, 3u, 0x80250100u, 0x80260100u, 99, 500.0f, 100.0f, 0.0f, 1.0f, 1.0f);
    makeNode(0x80240200u, 0x00000000u, 4u, 0x80250200u, 0x80260200u, 15, 250.0f, -40.0f, 5.0f, 1.0f, 1.0f);

    // Weapon list (gGCCommonLinks[5] at 0x800466F0 + 20 = 0x80046704):
    //   weapon1 near origin (Weapons are never held, so must NOT be skipped!).
    ram.WriteU32(0x800466F0u + 5u * 4u, 0x80240300u);
    makeNode(0x80240300u, 0x00000000u, 5u, 0x80250300u, 0x80260300u, 4, 1.0f, 2.0f, 0.0f, 2.5f, 2.5f);

    const auto v = ram.View();
    std::array<ItemObject, kMaxItemObjects> items{};
    const std::size_t n = ReadItemObjects(v, RomVariant::VanillaNa, items);
    CHECK(n == 2u);
    if (n == 2u)
    {
        CHECK(items[0].objectAddress == 0x80240200u && items[0].linkId == 4u && items[0].kind == 15);
        CHECK(items[0].positionX == 250.0f && items[0].positionY == -40.0f && items[0].positionZ == 5.0f);
        CHECK(items[1].objectAddress == 0x80240300u && items[1].linkId == 5u && items[1].kind == 4);
        CHECK(items[1].scaleX == 2.5f && items[1].scaleY == 2.5f);
    }

    // Small output buffer truncates cleanly without overrun.
    std::array<ItemObject, 1> small{};
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, small) == 1u);

    // Corrupt 2-node cycle on Weapon list terminates at the 32-node cap.
    ram.WriteU32(0x800466F0u + 4u * 4u, 0u);
    ram.WriteU32(0x800466F0u + 5u * 4u, 0x80240400u);
    makeNode(0x80240400u, 0x80240500u, 5u, 0x80250400u, 0x80260400u, 1, 50.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    makeNode(0x80240500u, 0x80240400u, 5u, 0x80250500u, 0x80260500u, 2, 60.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 32u);

    // Negative cases for ReadItemObjects.
    CHECK(ReadItemObjects(v, RomVariant::Unknown, items) == 0u);
    CHECK(ReadItemObjects(rmgk::replay::RdramView{}, RomVariant::VanillaNa, items) == 0u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, {}) == 0u);

    // Stage hazards (Dream Land Whispy on NA and JP).
    ram.WriteU8(0x80131416u, 4u); // blowing
    ram.WriteU8(0x8013141Au, 1u); // right
    auto hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x06u);
    CHECK(hz.whispyBlowing && hz.whispyBlowingRight);

    ram.WriteU8(0x8013141Au, 0u); // left
    hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x06u);
    CHECK(hz.whispyBlowing && !hz.whispyBlowingRight);

    ram.WriteU8(0x80131416u, 1u); // not blowing
    ram.WriteU8(0x8013141Au, 1u);
    hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x06u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);

    // Non-Dream-Land stage ignores Whispy union bytes even when status == 4.
    ram.WriteU8(0x80131416u, 4u);
    hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x00u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);

    // JP Dream Land addresses.
    ram.WriteU8(0x8012EFA6u, 4u);
    ram.WriteU8(0x8012EFAAu, 1u);
    hz = ReadStageHazards(v, RomVariant::VanillaJp, 0x06u);
    CHECK(hz.whispyBlowing && hz.whispyBlowingRight);

    // Unknown variant / empty RDRAM.
    hz = ReadStageHazards(v, RomVariant::Unknown, 0x06u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);
    hz = ReadStageHazards(rmgk::replay::RdramView{}, RomVariant::VanillaNa, 0x06u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);
}
} // namespace

int main()
{
    TestResolveRomVariant();
    TestWordSwapByteOrderAndGlobals();
    TestMatchInfoAndPortMatchInfo();
    TestFighterStateAndHitstunMasking();
    TestItemObjectsAndStageHazards();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_memory: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_memory: all checks passed\n");
    return EXIT_SUCCESS;
}
