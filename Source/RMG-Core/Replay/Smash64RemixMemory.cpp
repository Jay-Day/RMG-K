#include "Replay/Smash64RemixMemory.hpp"

namespace rmgk::replay::smash64
{
namespace
{
// The same in every supported Smash Remix version (docs/RMGR_SPEC.md §5.1).
constexpr std::uint32_t kAddrGlobalFrameCounter = 0x8003CB30u;

// Toggles.block_head_table[0..4]: block_remix, block_gameplay, block_music, block_stage, block_pokemon.
constexpr std::size_t kBlockHeadCount = 5u;
constexpr std::uint32_t kMenuEntryType = 0x00u;
constexpr std::uint32_t kMenuEntryValue = 0x04u;
constexpr std::uint32_t kMenuEntryNext = 0x1Cu;
constexpr std::uint32_t kMenuEntryEndByte = 0x1Fu;
constexpr std::uint32_t kMenuTypeTitle = 0u;
constexpr std::uint32_t kMenuTypeInput = 11u;
constexpr std::uint32_t kKseg0Base = 0x80000000u;
constexpr std::uint32_t kKseg0End = 0xA0000000u;

// Addresses that differ between Smash Remix versions (docs/RMGR_SPEC.md §5.1, §5.8), from the
// symbols of each version's assembled source. 0 marks something a version doesn't have; it is
// recorded as 0.
struct RemixLayout
{
    std::uint32_t extendedItemToggles;
    std::uint32_t blockHeadTable;
    // 31 gameplay + 8 stage Toggles.asm entry+0x04 live values in MatchSettings wire order (§5.1).
    std::array<std::uint32_t, kLegacyRemixToggleCount> legacyToggles;
    // 19 VS CSS debug menu per-port u32[4] arrays in RemixSettings kind 1 wire order (§5.8).
    std::array<std::uint32_t, 19> cssPanels;
    std::uint32_t stockModeCount;     // u8[4], kind 2 indices 6..9
    std::uint32_t stockModePrevCount; // u8[4], kind 2 indices 10..13
    std::array<std::uint32_t, 6> modeGlobalsHead; // kind 2 indices 0..5
    std::array<std::uint32_t, 8> modeGlobalsTail; // kind 2 indices 14..21
};
constexpr std::size_t kTailSaltyRunback = 7u;

constexpr RemixLayout kRemix201 = {
    .extendedItemToggles = 0x8044571Cu,
    .blockHeadTable = 0x80469DECu,
    .legacyToggles = {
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
    },
    .cssPanels = {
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
    },
    .stockModeCount = 0x8050CD50u,
    .stockModePrevCount = 0x8050CD54u,
    .modeGlobalsHead = {
        0x80444970u, // 0: sramRevision (SRAM.REVISION)
        0x804F7568u, // 1: vsModeFlag
        0x804F7F58u, // 2: twelveCbFlag
        0x80502304u, // 3: kothTime
        0x80502308u, // 4: kothTeams
        0x8050CE6Cu, // 5: staminaTotalHp
    },
    .modeGlobalsTail = {
        0x804FD228u, // 14: tagTeamStocks
        0x80503804u, // 15: smashketballType
        0x80503808u, // 16: smashketballSpawnGolden
        0x8050380Cu, // 17: smashketballWinningScore
        0x80504760u, // 18: tugOfWarStocks
        0x80504764u, // 19: tugOfWarTeams
        0x80504788u, // 20: tugOfWarIs1v1
        0x8048B174u, // 21: isSaltyRunback
    },
};

// The same settings in the same order; see kRemix201 for their names.
constexpr RemixLayout kRemix200 = {
    .extendedItemToggles = 0x80445424u,
    .blockHeadTable = 0x804697DCu,
    .legacyToggles = {
        0x80461EF8u, 0x80461F28u, 0x80461F58u, 0x80461F84u, 0u,
        0x80461FBCu, 0x80461FF4u, 0x80462028u, 0x8046205Cu, 0x8046209Cu,
        0x804620D0u, 0x80462104u, 0x80462134u, 0x80462170u, 0x804621A4u,
        0x804621D8u, 0x80462210u, 0x8046224Cu, 0x80462284u, 0x804622BCu,
        0x804622F8u, 0x80462330u, 0x80462368u, 0x804623A0u, 0x804623D8u,
        0x8046240Cu, 0x80462448u, 0x80462488u, 0x804624C4u, 0x80462508u,
        0x80462540u, 0x80466900u, 0x8046693Cu, 0x80466970u, 0x804669A4u,
        0x804669E4u, 0x80466A20u, 0x80466A58u, 0x80466A8Cu,
    },
    .cssPanels = {
        0x804E0658u, 0x8050CC3Cu, 0x8050490Cu, 0x804E957Cu, 0x80522D2Cu,
        0x80509E6Cu, 0x80502FACu, 0x8050AD00u, 0x80508AE0u, 0x80509E5Cu,
        0x804891A0u, 0x80453748u, 0x804539A8u, 0x80443150u, 0x80584160u,
        0x80521704u, 0x80521E08u, 0x80521E30u, 0x80521FCCu,
    },
    .stockModeCount = 0x8050AD10u,
    .stockModePrevCount = 0x8050AD14u,
    .modeGlobalsHead = {
        0x8044469Cu, 0x804F6318u, 0x804F6D00u, 0x80500C28u, 0x80500C2Cu,
        0x8050AE00u,
    },
    .modeGlobalsTail = {
        0x804FBB60u, 0x80502128u, 0x8050212Cu, 0x80502130u, 0u,
        0u, 0u, 0x8048919Cu,
    },
};

constexpr RemixLayout kRemix152 = {
    .extendedItemToggles = 0u,
    .blockHeadTable = 0x80459B1Cu,
    .legacyToggles = {
        0x80452FECu, 0x8045301Cu, 0x8045304Cu, 0x80453080u, 0u,
        0x804530B8u, 0x804530F0u, 0x80453130u, 0x80453164u, 0x804531A4u,
        0x804531D8u, 0u, 0x8045320Cu, 0x80453248u, 0x8045327Cu,
        0x804532B0u, 0x804532E4u, 0u, 0x80453320u, 0x80453358u,
        0x80453394u, 0x804533CCu, 0x80453404u, 0x80453444u, 0u,
        0u, 0x8045347Cu, 0u, 0u, 0u,
        0u, 0x80456E3Cu, 0x80456E78u, 0x80456EACu, 0x80456EE0u,
        0x80456F20u, 0x80456F5Cu, 0x80456F94u, 0x80456FC8u,
    },
    .cssPanels = {
        0x804C32B8u, 0x804E4248u, 0x804DDB4Cu, 0x804CB724u, 0x804F4AC0u,
        0x804E16FCu, 0x804DC204u, 0x804E2590u, 0x804E0370u, 0x804E16ECu,
        0x80477E38u, 0x804462C8u, 0x80446524u, 0x80438D38u, 0x80546178u,
        0x804F353Cu, 0x804F3C40u, 0x804F3C68u, 0x804F3E04u,
    },
    .stockModeCount = 0x804E25A0u,
    .stockModePrevCount = 0x804E25A4u,
    .modeGlobalsHead = {
        0x8043A25Cu, 0u, 0x804D7608u, 0u, 0u,
        0x804E2670u,
    },
    .modeGlobalsTail = {
        0u, 0u, 0u, 0u, 0u,
        0u, 0u, 0x80477E34u,
    },
};

const RemixLayout* LayoutFor(RomVariant variant) noexcept
{
    switch (variant)
    {
        case RomVariant::Remix201: return &kRemix201;
        case RomVariant::Remix200: return &kRemix200;
        case RomVariant::Remix152: return &kRemix152;
        default: return nullptr;
    }
}

// Reads a word, or 0 for an address this version doesn't have.
std::optional<std::uint32_t> ReadIfPresent(const RdramView& rdram, std::uint32_t addr) noexcept
{
    return addr == 0u ? std::optional<std::uint32_t>{0u} : rdram.ReadU32(addr);
}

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
    const RemixLayout* layout = LayoutFor(variant);
    if (layout == nullptr) { return std::nullopt; }
    const auto v = rdram.ReadU32(layout->modeGlobalsTail[kTailSaltyRunback]);
    return v ? std::optional<bool>{*v != 0u} : std::nullopt;
}

std::optional<std::uint32_t> ReadGlobalFrameCounter(
    const RdramView& rdram, RomVariant variant) noexcept
{
    if (!IsRemix(variant)) { return std::nullopt; }
    return rdram.ReadU32(kAddrGlobalFrameCounter);
}

std::optional<std::uint32_t> ReadExtendedItemToggles(
    const RdramView& rdram, RomVariant variant) noexcept
{
    const RemixLayout* layout = LayoutFor(variant);
    if (layout == nullptr) { return std::nullopt; }
    return ReadIfPresent(rdram, layout->extendedItemToggles);
}

std::optional<std::array<std::uint8_t, kLegacyRemixToggleCount>> ReadLegacyRemixToggles(
    const RdramView& rdram, RomVariant variant) noexcept
{
    const RemixLayout* layout = LayoutFor(variant);
    if (layout == nullptr) { return std::nullopt; }

    std::array<std::uint8_t, kLegacyRemixToggleCount> out{};
    for (std::size_t i = 0; i < layout->legacyToggles.size(); ++i)
    {
        const auto v = ReadIfPresent(rdram, layout->legacyToggles[i]);
        if (!v) { return std::nullopt; }
        out[i] = static_cast<std::uint8_t>(*v);
    }
    return out;
}

ToggleWalkResult ReadRemixTogglesList(
    const RdramView& rdram, RomVariant variant, std::span<std::uint32_t> out) noexcept
{
    const RemixLayout* layout = LayoutFor(variant);
    if (layout == nullptr)
    {
        return {0u, ToggleWalkStatus::NotRemix, 0u};
    }

    std::size_t walkedNodes = 0;
    std::size_t written = 0;
    for (std::size_t listIdx = 0; listIdx < kBlockHeadCount; ++listIdx)
    {
        const auto head = rdram.ReadU32(layout->blockHeadTable + static_cast<std::uint32_t>(listIdx) * 4u);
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
    const RemixLayout* layout = LayoutFor(variant);
    if (layout == nullptr) { return std::nullopt; }

    std::array<std::uint32_t, kRemixCssPanelElementCount> out{};
    std::size_t idx = 0;
    for (std::uint32_t baseAddr : layout->cssPanels)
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
    const RemixLayout* layout = LayoutFor(variant);
    if (layout == nullptr) { return std::nullopt; }

    std::array<std::uint32_t, kRemixModeGlobalCount> out{};
    for (std::size_t i = 0; i < layout->modeGlobalsHead.size(); ++i)
    {
        const auto v = ReadIfPresent(rdram, layout->modeGlobalsHead[i]);
        if (!v) { return std::nullopt; }
        out[i] = *v;
    }
    for (std::uint32_t port = 0; port < 4u; ++port)
    {
        const auto cur = rdram.ReadU8(layout->stockModeCount + port);
        const auto prev = rdram.ReadU8(layout->stockModePrevCount + port);
        if (!cur || !prev) { return std::nullopt; }
        out[6u + port] = static_cast<std::uint32_t>(*cur);
        out[10u + port] = static_cast<std::uint32_t>(*prev);
    }
    for (std::size_t i = 0; i < layout->modeGlobalsTail.size(); ++i)
    {
        const auto v = ReadIfPresent(rdram, layout->modeGlobalsTail[i]);
        if (!v) { return std::nullopt; }
        out[14u + i] = *v;
    }
    return out;
}
} // namespace rmgk::replay::smash64
