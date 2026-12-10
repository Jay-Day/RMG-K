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

namespace rmgk::replay::smash64
{
namespace
{
// Global addresses that shift between NA-layout and JP-layout builds; all
// struct-relative offsets below are identical across all five recognized builds.
struct RegionAddrs
{
    std::uint32_t currentScreen;
    std::uint32_t matchResetFlag;
    std::uint32_t matchInfoPtr;
    std::uint32_t rngSeed;
};

constexpr RegionAddrs kNaAddrs = {0x800A4AD0u, 0x800A4AE2u, 0x800A50E8u, 0x8003B940u};
constexpr RegionAddrs kJpAddrs = {0x800A2A90u, 0x800A2AA2u, 0x800A30A8u, 0x8003BD50u};

const RegionAddrs* AddrsFor(RomVariant variant) noexcept
{
    if (variant == RomVariant::Unknown) { return nullptr; }
    return (variant == RomVariant::VanillaJp || variant == RomVariant::Te16Jp) ? &kJpAddrs : &kNaAddrs;
}

// SCBattleState offsets (docs/RMGR_SPEC.md §5.1).
constexpr std::uint32_t kMiStageId = 0x01u;
constexpr std::uint32_t kMiTeamsEnabled = 0x02u;
constexpr std::uint32_t kMiGameType = 0x03u;
constexpr std::uint32_t kMiTimeLimit = 0x06u;
constexpr std::uint32_t kMiStockCount = 0x07u;
constexpr std::uint32_t kMiHandicapMode = 0x08u;
constexpr std::uint32_t kMiTeamAttack = 0x09u;
constexpr std::uint32_t kMiDamageRatio = 0x0Bu;
constexpr std::uint32_t kMiItemToggles = 0x0Cu;
constexpr std::uint32_t kMiGameStatus = 0x11u;
constexpr std::uint32_t kMiItemFrequency = 0x1Cu;
constexpr std::uint32_t kMiPortBase = 0x20u;
constexpr std::uint32_t kMiPortStride = 0x74u;

// Per-port SCPlayerData offsets (docs/RMGR_SPEC.md §5.1, §5.2).
constexpr std::uint32_t kPortCpuLevel = 0x00u;
constexpr std::uint32_t kPortHandicap = 0x01u;
constexpr std::uint32_t kPortSlotType = 0x02u;
constexpr std::uint32_t kPortCharacterId = 0x03u;
constexpr std::uint32_t kPortTeam = 0x05u;       // SCPlayerData.player (team in teams, port in FFA)
constexpr std::uint32_t kPortCostumeId = 0x06u;
constexpr std::uint32_t kPortTeamColor = 0x08u;  // SCPlayerData.color (+0x07 is duplicate-teammate shade)
constexpr std::uint32_t kPortStocksRemaining = 0x0Bu;
constexpr std::uint32_t kPortComboDamage = 0x50u;
constexpr std::uint32_t kPortComboHitCount = 0x54u;
constexpr std::uint32_t kPortPlayerObject = 0x58u;

// GObj, DObj, and FTStruct offsets (docs/RMGR_SPEC.md §5.2).
constexpr std::uint32_t kGObjUserDataPtr = 0x84u;
constexpr std::uint32_t kDObjScaleX = 0x40u;
constexpr std::uint32_t kDObjScaleY = 0x44u;
constexpr std::uint32_t kPsActionFrame = 0x1Cu;
constexpr std::uint32_t kPsActionState = 0x24u;
constexpr std::uint32_t kPsDamagePercent = 0x2Cu;
constexpr std::uint32_t kPsShieldHealth = 0x34u;
constexpr std::uint32_t kPsFacing = 0x44u;
constexpr std::uint32_t kPsVelocityX = 0x48u;
constexpr std::uint32_t kPsVelocityY = 0x4Cu;
constexpr std::uint32_t kPsPositionPtr = 0x78u;
constexpr std::uint32_t kPsJumpsUsed = 0x148u;       // u8 (not u32); resets to 0 on landing
constexpr std::uint32_t kPsKineticState = 0x14Cu;
constexpr std::uint32_t kPsStatusFlags = 0x18Cu;     // bit 0 is fp->is_hitstun
constexpr std::uint32_t kPsProcessedButtons = 0x1BCu;
constexpr std::uint32_t kPsStickX = 0x1C2u;
constexpr std::uint32_t kPsStickY = 0x1C3u;
constexpr std::uint32_t kPsSpecialHitStatus = 0x5AFu;
constexpr std::uint32_t kPsHurtboxState = 0x5BBu;
constexpr std::uint32_t kPsKnockbackResist = 0x7E8u;
// fp->damage_knockback_stack (f32 bits): non-zero on damage/wall-bounce hitstun where
// vanilla clears is_hitstun, and cleared to 0.0f on every action-state change (§5.2).
constexpr std::uint32_t kPsKnockback = 0x7ECu;
constexpr std::uint32_t kPsTopJointPtr = 0x8E8u;     // joints[0] (TopN DObj*)
constexpr std::uint32_t kPsAttributesPtr = 0x9C8u;   // FTAttributes*
constexpr std::uint32_t kFtAttrMaxJumps = 0x64u;     // s32 within FTAttributes
constexpr std::uint32_t kPsPassiveVar = 0xADCu;      // passive_vars[0] (Samus/DK/Kirby)
// Low 16 bits of fp->status_vars (+0xB18); aliases non-hitstun fields (e.g. GObj*) outside hitstun.
constexpr std::uint32_t kPsHitstunCounter = 0xB1Au;

// KSEG0 only (0x80000000..0x807FFFFF within rdram.Size()), matching the prototype and 3b.
bool IsRdramPtr(const RdramView& rdram, std::uint32_t addr) noexcept
{
    return addr >= 0x80000000u && addr < 0xA0000000u && rdram.TranslateAddress(addr).has_value();
}

// Accumulates field-read success across a struct so missing a check on one field is impossible.
struct FieldReader
{
    const RdramView& rdram;
    bool ok = true;

    std::uint8_t U8(std::uint32_t a) noexcept { return Take(rdram.ReadU8(a)); }
    std::uint16_t U16(std::uint32_t a) noexcept { return Take(rdram.ReadU16(a)); }
    std::uint32_t U32(std::uint32_t a) noexcept { return Take(rdram.ReadU32(a)); }
    std::int32_t S32(std::uint32_t a) noexcept { return Take(rdram.ReadS32(a)); }
    float F32(std::uint32_t a) noexcept { return Take(rdram.ReadF32(a)); }

private:
    template <typename T>
    T Take(std::optional<T> v) noexcept
    {
        if (!v) { ok = false; return T{}; }
        return *v;
    }
};

std::optional<std::uint32_t> ResolvePlayerStruct(
    const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept
{
    if (port < 0 || port >= 4 || !IsRdramPtr(rdram, matchInfoPtr)) { return std::nullopt; }
    const std::uint32_t portBase =
        matchInfoPtr + kMiPortBase + static_cast<std::uint32_t>(port) * kMiPortStride;
    const auto playerObj = rdram.ReadU32(portBase + kPortPlayerObject);
    if (!playerObj || !IsRdramPtr(rdram, *playerObj)) { return std::nullopt; }
    const auto playerStruct = rdram.ReadU32(*playerObj + kGObjUserDataPtr);
    if (!playerStruct || !IsRdramPtr(rdram, *playerStruct)) { return std::nullopt; }
    return playerStruct;
}
} // namespace

RomVariant ResolveRomVariant(std::string_view goodName) noexcept
{
    if (goodName == "SmashRemix2.0.1") { return RomVariant::Remix; }
    if (goodName == "Super Smash Bros. (U) [!]") { return RomVariant::VanillaNa; }
    if (goodName == "Nintendo All-Star! Dairantou Smash Brothers (J) [!]") { return RomVariant::VanillaJp; }
    if (goodName == "19XX TE 1.6") { return RomVariant::Te16Na; }
    if (goodName == "19XXTEJ 1.1") { return RomVariant::Te16Jp; }
    return RomVariant::Unknown;
}

std::optional<std::uint8_t> ReadCurrentScreen(const RdramView& rdram, RomVariant variant) noexcept
{
    const RegionAddrs* addrs = AddrsFor(variant);
    return addrs ? rdram.ReadU8(addrs->currentScreen) : std::nullopt;
}

std::optional<std::int32_t> ReadRngSeed(const RdramView& rdram, RomVariant variant) noexcept
{
    const RegionAddrs* addrs = AddrsFor(variant);
    return addrs ? rdram.ReadS32(addrs->rngSeed) : std::nullopt;
}

std::optional<MatchInfo> ReadMatchInfo(const RdramView& rdram, RomVariant variant) noexcept
{
    const RegionAddrs* addrs = AddrsFor(variant);
    if (addrs == nullptr) { return std::nullopt; }
    const auto ptr = rdram.ReadU32(addrs->matchInfoPtr);
    if (!ptr || !IsRdramPtr(rdram, *ptr)) { return std::nullopt; }

    FieldReader r{rdram};
    MatchInfo info;
    info.matchInfoPtr = *ptr;
    info.stageId = r.U8(*ptr + kMiStageId);
    info.gameType = r.U8(*ptr + kMiGameType);
    info.timeLimitMinutes = r.U8(*ptr + kMiTimeLimit);
    info.stockCountSetting = r.U8(*ptr + kMiStockCount);
    info.damageRatio = r.U8(*ptr + kMiDamageRatio);
    info.itemToggles = r.U32(*ptr + kMiItemToggles);
    info.itemFrequency = r.U8(*ptr + kMiItemFrequency);
    info.gameStatus = r.U8(*ptr + kMiGameStatus);
    info.matchWasReset = (r.U8(addrs->matchResetFlag) != 0u);
    info.teamsEnabled = (r.U8(*ptr + kMiTeamsEnabled) != 0u);
    info.teamAttack = (r.U8(*ptr + kMiTeamAttack) != 0u);
    info.handicapMode = r.U8(*ptr + kMiHandicapMode);
    info.rngSeed = r.S32(addrs->rngSeed);
    return r.ok ? std::optional<MatchInfo>{info} : std::nullopt;
}

std::optional<PortMatchInfo> ReadPortMatchInfo(
    const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept
{
    if (port < 0 || port >= 4 || !IsRdramPtr(rdram, matchInfoPtr)) { return std::nullopt; }
    const std::uint32_t base =
        matchInfoPtr + kMiPortBase + static_cast<std::uint32_t>(port) * kMiPortStride;

    FieldReader r{rdram};
    PortMatchInfo info;
    info.cpuLevel = r.U8(base + kPortCpuLevel);
    info.handicap = r.U8(base + kPortHandicap);
    info.slotType = r.U8(base + kPortSlotType);
    info.seated = (info.slotType != 2u);
    info.characterId = r.U8(base + kPortCharacterId);
    info.costumeId = r.U8(base + kPortCostumeId);
    info.team = r.U8(base + kPortTeam);
    info.teamColor = r.U8(base + kPortTeamColor);
    info.stocksRemaining = static_cast<std::int8_t>(r.U8(base + kPortStocksRemaining));
    info.comboDamage = r.U32(base + kPortComboDamage);
    info.comboHitCount = r.U32(base + kPortComboHitCount);
    return r.ok ? std::optional<PortMatchInfo>{info} : std::nullopt;
}

bool HasValidFighter(const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept
{
    const auto ps = ResolvePlayerStruct(rdram, matchInfoPtr, port);
    // +0xB1A (u16) is the highest FTStruct field read by ReadPortPlayerState; checking it
    // ensures HasValidFighter and ReadPortPlayerState cannot disagree on struct bounds.
    return ps.has_value() && rdram.ReadU16(*ps + kPsHitstunCounter).has_value();
}

std::optional<PortPlayerState> ReadPortPlayerState(
    const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept
{
    const auto ps = ResolvePlayerStruct(rdram, matchInfoPtr, port);
    if (!ps) { return std::nullopt; }

    FieldReader r{rdram};
    PortPlayerState st;
    st.actionStateId = static_cast<std::uint16_t>(r.U32(*ps + kPsActionState));
    st.actionFrameCounter = r.U32(*ps + kPsActionFrame);
    st.facingDirection = r.S32(*ps + kPsFacing);
    st.velocityX = r.F32(*ps + kPsVelocityX);
    st.velocityY = r.F32(*ps + kPsVelocityY);
    st.groundedState = static_cast<std::uint8_t>(r.U32(*ps + kPsKineticState));
    st.processedButtons = r.U16(*ps + kPsProcessedButtons);
    st.stickX = static_cast<std::int8_t>(r.U8(*ps + kPsStickX));
    st.stickY = static_cast<std::int8_t>(r.U8(*ps + kPsStickY));
    st.hurtboxState = r.U8(*ps + kPsHurtboxState);
    const std::uint32_t statusFlags = r.U32(*ps + kPsStatusFlags);
    const std::uint32_t knockback = r.U32(*ps + kPsKnockback);
    if (r.ok && ((statusFlags & 1u) != 0u || knockback != 0u))
    {
        st.hitstunCounter = r.U16(*ps + kPsHitstunCounter);
    }
    st.damagePercent = r.U32(*ps + kPsDamagePercent);
    st.characterSpecific = r.S32(*ps + kPsPassiveVar);
    st.shieldHealth = r.S32(*ps + kPsShieldHealth);
    st.specialHitStatus = r.U8(*ps + kPsSpecialHitStatus);
    st.knockbackResist = r.F32(*ps + kPsKnockbackResist);
    const std::uint8_t jumpsUsed = r.U8(*ps + kPsJumpsUsed);
    if (!r.ok) { return std::nullopt; }

    // Sub-pointers are optional: leave scale/position/jumps at 0 if unreadable.
    auto readF32Pair = [&](std::uint32_t ptrOff, std::uint32_t a, std::uint32_t b, float& x, float& y) noexcept {
        const auto p = rdram.ReadU32(*ps + ptrOff);
        if (!p || !IsRdramPtr(rdram, *p)) { return; }
        if (const auto fx = rdram.ReadF32(*p + a), fy = rdram.ReadF32(*p + b); fx && fy)
        {
            x = *fx;
            y = *fy;
        }
    };
    readF32Pair(kPsTopJointPtr, kDObjScaleX, kDObjScaleY, st.scaleX, st.scaleY);
    readF32Pair(kPsPositionPtr, 0u, 4u, st.positionX, st.positionY);
    if (const auto attr = rdram.ReadU32(*ps + kPsAttributesPtr); attr && IsRdramPtr(rdram, *attr))
    {
        if (const auto jumpsMax = rdram.ReadS32(*attr + kFtAttrMaxJumps); jumpsMax)
        {
            st.jumpsRemaining = *jumpsMax - static_cast<std::int32_t>(jumpsUsed);
        }
    }
    return st;
}
} // namespace rmgk::replay::smash64
