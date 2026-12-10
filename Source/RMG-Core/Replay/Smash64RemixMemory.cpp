/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64RemixMemory.hpp"

namespace rmgk::replay::smash64
{
namespace
{
// Smash Remix 2.0.1 global addresses (docs/RMGR_SPEC.md §5.1, §5.8).
constexpr std::uint32_t kAddrSaltyRunback = 0x8048B174u;
constexpr std::uint32_t kAddrGlobalFrameCounter = 0x8003CB30u;
constexpr std::uint32_t kAddrExtendedItemToggles = 0x8044571Cu;

// Toggles.block_head_table[0..4]: block_remix, block_gameplay, block_music, block_stage, block_pokemon.
constexpr std::uint32_t kAddrBlockHeadTable = 0x80469DECu;
constexpr std::size_t kBlockHeadCount = 5u;
constexpr std::uint32_t kMenuEntryType = 0x00u;
constexpr std::uint32_t kMenuEntryValue = 0x04u;
constexpr std::uint32_t kMenuEntryNext = 0x1Cu;
constexpr std::uint32_t kMenuEntryEndByte = 0x1Fu;
constexpr std::uint32_t kMenuTypeTitle = 0u;
constexpr std::uint32_t kMenuTypeInput = 11u;
constexpr std::uint32_t kKseg0Base = 0x80000000u;
constexpr std::uint32_t kKseg0End = 0xA0000000u;

// 31 gameplay + 8 stage Toggles.asm entry+0x04 live value addresses in MatchSettings wire order (§5.1).
constexpr std::array<std::uint32_t, kLegacyRemixToggleCount> kLegacyToggleAddrs = {
    0x804623F8u, // hitstun
    0x80462428u, // hitlag
    0x80462458u, // di
    0x80462484u, // japaneseSounds
    0x804624BCu, // japaneseStunSleep
    0x804624F8u, // momentumSlide
    0x80462530u, // shieldStun
    0x80462564u, // zCancel
    0x80462598u, // punishFailedZCancel
    0x804625D8u, // improvedAI
    0x8046260Cu, // tripping
    0x80462640u, // rage
    0x80462670u, // footstoolJumping
    0x804626ACu, // airDodging
    0x804626E0u, // jabLocking
    0x80462714u, // edgeCJumping
    0x8046274Cu, // perfectShielding
    0x80462788u, // parrying
    0x804627C0u, // spotDodging
    0x804627F8u, // fastFallAerials
    0x80462834u, // ledgeTrumping
    0x8046286Cu, // wallTeching
    0x804628A4u, // chargeSmashes
    0x804628DCu, // itemContainers
    0x80462914u, // gameSpeed
    0x80462948u, // specialZoom
    0x80462984u, // blastzoneWarp
    0x804629C4u, // singleButtonMode
    0x80462A00u, // allItemsRDropAerial
    0x80462A44u, // moveStaling
    0x80462A7Cu, // stopwatchItem
    0x80466ED4u, // stageSelectLayout
    0x80466F10u, // hazardMode
    0x80466F44u, // whispyMode
    0x80466F78u, // saffronPokemonRate
    0x80466FB8u, // pokemonAnnouncer
    0x80466FF4u, // dragonKingHUD
    0x8046702Cu, // cameraMode
    0x80467060u, // yoshiIslandCloudAnims
};

// 19 VS CSS debug menu per-port u32[4] arrays in RemixSettings kind 1 wire order (§5.8).
constexpr std::array<std::uint32_t, 19> kCssPanelAddrs = {
    0x804E0808u, // 0: Shield
    0x8050ECCCu, // 1: PlayerTag
    0x80506904u, // 2: Visibility
    0x804EA154u, // 3: Skeleton
    0x80528334u, // 4: ModelDisplay
    0x8050BEACu, // 5: InputDisplay
    0x80504F74u, // 6: Size
    0x8050CD40u, // 7: StockMode
    0x8050AB20u, // 8: Knockback
    0x8050BE9Cu, // 9: InputDelay
    0x8048B178u, // 10: Handicap
    0x80453A48u, // 11: StartWith
    0x80453CA8u, // 12: TauntItem
    0x80443424u, // 13: TauntButton
    0x8058EF10u, // 14: KirbyHat
    0x80526D0Cu, // 15: DpadFunctions
    0x80527410u, // 16: DpadControl
    0x80527438u, // 17: Damage
    0x805275D4u, // 18: PoisonDmg
};

// Mode/match globals in RemixSettings kind 2 wire order (§5.8).
constexpr std::uint32_t kAddrStockModeCount = 0x8050CD50u;     // u8[4]
constexpr std::uint32_t kAddrStockModePrevCount = 0x8050CD54u; // u8[4]
constexpr std::array<std::uint32_t, 6> kModeGlobalHeadAddrs = {
    0x80444970u, // 0: sramRevision (SRAM.REVISION)
    0x804F7568u, // 1: vsModeFlag
    0x804F7F58u, // 2: twelveCbFlag
    0x80502304u, // 3: kothTime
    0x80502308u, // 4: kothTeams
    0x8050CE6Cu, // 5: staminaTotalHp
};
constexpr std::array<std::uint32_t, 8> kModeGlobalTailAddrs = {
    0x804FD228u, // 14: tagTeamStocks
    0x80503804u, // 15: smashketballType
    0x80503808u, // 16: smashketballSpawnGolden
    0x8050380Cu, // 17: smashketballWinningScore
    0x80504760u, // 18: tugOfWarStocks
    0x80504764u, // 19: tugOfWarTeams
    0x80504788u, // 20: tugOfWarIs1v1
    kAddrSaltyRunback, // 21: isSaltyRunback
};

// Valid 4-byte-aligned KSEG0 RDRAM address with room for the 0x20-byte Menu.entry header (§5.8).
bool IsValidAlignedMenuNode(const RdramView& rdram, std::uint32_t ptr) noexcept
{
    return ptr >= kKseg0Base && ptr < kKseg0End && (ptr & 3u) == 0u &&
           rdram.TranslateAddress(ptr).has_value() &&
           rdram.TranslateAddress(ptr + kMenuEntryEndByte).has_value();
}
} // namespace

std::optional<bool> ReadSaltyRunbackActive(const RdramView& rdram, RomVariant variant) noexcept
{
    if (variant != RomVariant::Remix) { return std::nullopt; }
    const auto v = rdram.ReadU32(kAddrSaltyRunback);
    return v ? std::optional<bool>{*v != 0u} : std::nullopt;
}

std::optional<std::uint32_t> ReadGlobalFrameCounter(
    const RdramView& rdram, RomVariant variant) noexcept
{
    if (variant != RomVariant::Remix) { return std::nullopt; }
    return rdram.ReadU32(kAddrGlobalFrameCounter);
}

std::optional<std::uint32_t> ReadExtendedItemToggles(
    const RdramView& rdram, RomVariant variant) noexcept
{
    if (variant != RomVariant::Remix) { return std::nullopt; }
    return rdram.ReadU32(kAddrExtendedItemToggles);
}

std::optional<std::array<std::uint8_t, kLegacyRemixToggleCount>> ReadLegacyRemixToggles(
    const RdramView& rdram, RomVariant variant) noexcept
{
    if (variant != RomVariant::Remix) { return std::nullopt; }

    std::array<std::uint8_t, kLegacyRemixToggleCount> out{};
    for (std::size_t i = 0; i < kLegacyToggleAddrs.size(); ++i)
    {
        const auto v = rdram.ReadU32(kLegacyToggleAddrs[i]);
        if (!v) { return std::nullopt; }
        out[i] = static_cast<std::uint8_t>(*v);
    }
    return out;
}

ToggleWalkResult ReadRemixTogglesList(
    const RdramView& rdram, RomVariant variant, std::span<std::uint32_t> out) noexcept
{
    if (variant != RomVariant::Remix)
    {
        return {0u, ToggleWalkStatus::NotRemix, 0u};
    }

    std::size_t walkedNodes = 0;
    std::size_t written = 0;
    for (std::size_t listIdx = 0; listIdx < kBlockHeadCount; ++listIdx)
    {
        const auto head = rdram.ReadU32(kAddrBlockHeadTable + static_cast<std::uint32_t>(listIdx) * 4u);
        if (!head)
        {
            return {0u, ToggleWalkStatus::InvalidPointer, listIdx};
        }

        std::uint32_t node = *head;
        while (node != 0u)
        {
            if (!IsValidAlignedMenuNode(rdram, node))
            {
                return {0u, ToggleWalkStatus::InvalidPointer, listIdx};
            }
            // Hard node cap guarantees termination; a corrupt cycle shows up as NodeLimitExceeded.
            if (walkedNodes >= kMaxRemixToggleNodes)
            {
                return {0u, ToggleWalkStatus::NodeLimitExceeded, listIdx};
            }
            ++walkedNodes;

            const auto type = rdram.ReadU32(node + kMenuEntryType);
            const auto val = rdram.ReadU32(node + kMenuEntryValue);
            const auto next = rdram.ReadU32(node + kMenuEntryNext);
            if (!type || !val || !next)
            {
                return {0u, ToggleWalkStatus::InvalidPointer, listIdx};
            }
            if (*type != kMenuTypeTitle && *type != kMenuTypeInput)
            {
                if (written >= out.size())
                {
                    return {0u, ToggleWalkStatus::BufferTooSmall, listIdx};
                }
                out[written++] = *val;
            }
            node = *next;
        }
    }
    return {written, ToggleWalkStatus::Ok, 0u};
}

std::optional<std::array<std::uint32_t, kRemixCssPanelElementCount>> ReadRemixCssPanelSettings(
    const RdramView& rdram, RomVariant variant) noexcept
{
    if (variant != RomVariant::Remix) { return std::nullopt; }

    std::array<std::uint32_t, kRemixCssPanelElementCount> out{};
    std::size_t idx = 0;
    for (std::uint32_t baseAddr : kCssPanelAddrs)
    {
        for (std::uint32_t port = 0; port < 4u; ++port)
        {
            const auto v = rdram.ReadU32(baseAddr + port * 4u);
            if (!v) { return std::nullopt; }
            out[idx++] = *v;
        }
    }
    return out;
}

std::optional<std::array<std::uint32_t, kRemixModeGlobalCount>> ReadRemixModeGlobals(
    const RdramView& rdram, RomVariant variant) noexcept
{
    if (variant != RomVariant::Remix) { return std::nullopt; }

    std::array<std::uint32_t, kRemixModeGlobalCount> out{};
    for (std::size_t i = 0; i < kModeGlobalHeadAddrs.size(); ++i)
    {
        const auto v = rdram.ReadU32(kModeGlobalHeadAddrs[i]);
        if (!v) { return std::nullopt; }
        out[i] = *v;
    }
    for (std::uint32_t port = 0; port < 4u; ++port)
    {
        const auto cur = rdram.ReadU8(kAddrStockModeCount + port);
        const auto prev = rdram.ReadU8(kAddrStockModePrevCount + port);
        if (!cur || !prev) { return std::nullopt; }
        out[6u + port] = static_cast<std::uint32_t>(*cur);
        out[10u + port] = static_cast<std::uint32_t>(*prev);
    }
    for (std::size_t i = 0; i < kModeGlobalTailAddrs.size(); ++i)
    {
        const auto v = rdram.ReadU32(kModeGlobalTailAddrs[i]);
        if (!v) { return std::nullopt; }
        out[14u + i] = *v;
    }
    return out;
}
} // namespace rmgk::replay::smash64
