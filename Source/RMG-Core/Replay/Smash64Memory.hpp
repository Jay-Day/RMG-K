#ifndef CORE_REPLAY_SMASH64MEMORY_HPP
#define CORE_REPLAY_SMASH64MEMORY_HPP

#include "Replay/RdramView.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace rmgk::replay::smash64
{
// Recognized smash64-family builds whose exact RDRAM layouts are mapped here
// (docs/RMGR_SPEC.md §5). NA-layout builds share one set of global addresses;
// JP-layout builds shift those globals while keeping struct offsets identical.
enum class RomVariant : std::uint8_t
{
    Unknown,
    Remix201,   // Smash Remix 2.0.1 ("SmashRemix2.0.1")
    Remix200,   // Smash Remix 2.0.0 ("SmashRemix2.0.0")
    Remix152,   // Smash Remix 1.5.2 ("SmashRemix1.5.2")
    VanillaNa,  // Vanilla NTSC-U v1.0 ("Super Smash Bros. (U) [!]")
    Te16Na,     // 19XXTE 1.6 NA ("19XX TE 1.6")
    VanillaJp,  // Vanilla NTSC-J ("Nintendo All-Star! Dairantou Smash Brothers (J) [!]")
    Te16Jp,     // 19XXTE JP ("19XXTEJ 1.1"; 19XXTEJ 1.6 shares its CRC in mupen64plus.ini)
};

constexpr bool IsRemix(RomVariant variant) noexcept
{
    return variant == RomVariant::Remix201 || variant == RomVariant::Remix200 ||
           variant == RomVariant::Remix152;
}

// SCKind id for VS battle (nSCKindVSBattle / Global.screen.VS_BATTLE, docs/RMGR_SPEC.md §5.1).
constexpr std::uint8_t kVsBattleScreenId = 0x16;

// Upper bound on items + weapons collected in one frame (32 per GObj list x 2 lists).
constexpr std::size_t kMaxItemObjects = 64;

// Top-level SCBattleState fields read from *gSCManagerBattleState (docs/RMGR_SPEC.md §5.1).
struct MatchInfo
{
    std::uint32_t matchInfoPtr = 0;
    std::uint8_t stageId = 0;
    std::uint8_t gameType = 0;          // 1 time, 2 stock, 3 both
    std::uint8_t timeLimitMinutes = 0;  // 100 = infinite
    std::uint8_t stockCountSetting = 0; // 0-based (2 means 3 stocks)
    std::uint8_t damageRatio = 0;       // 50 = 50%, 200 = 200%
    std::uint32_t itemToggles = 0;      // low 32 bits of item switch bitmask (+0x0C)
    std::uint8_t itemFrequency = 0;
    std::uint8_t gameStatus = 0;        // 0 countdown, 1 ongoing, 2/3 paused, 5 ended, 7 set
    bool matchWasReset = false;
    bool teamsEnabled = false;
    bool teamAttack = false;            // only applies when teamsEnabled is true
    std::uint8_t handicapMode = 0;      // 0 off, 1 on, 2 auto
    std::int32_t rngSeed = 0;           // live sSYUtilsRandomSeed at read time
    std::uint8_t backupErrorFlags = 0;  // gSCManagerBackupData.error_flags (bit 1 = half stick range), 0 if unmapped
};

// Per-port SCPlayerData fields populated on CSS and live throughout the match (§5.1, §5.2).
struct PortMatchInfo
{
    std::uint8_t cpuLevel = 0;          // 1-9 vanilla / 1-10 Remix; meaningless for humans
    std::uint8_t handicap = 0;          // 1-9 (default 9); meaningful when handicapMode != 0
    std::uint8_t slotType = 2;          // 0 human, 1 CPU, 2 empty
    bool seated = false;                // slotType != 2
    std::uint8_t characterId = 0;
    std::uint8_t costumeId = 0;
    std::uint8_t team = 0;              // team ID in teams, port index in free-for-all
    std::uint8_t teamColor = 0;         // 0 red, 1 blue, 2 yellow, 3 green, 4 CPU grey
    std::int8_t stocksRemaining = 0;
    std::uint32_t comboHitCount = 0;    // hits this victim port has taken in current chain
    std::uint32_t comboDamage = 0;
};

// Per-frame fighter state chased from SCPlayerData -> GObj -> FTStruct (§5.2).
struct PortPlayerState
{
    std::uint16_t actionStateId = 0;
    std::uint32_t actionFrameCounter = 0;
    std::int32_t facingDirection = 0;   // 1 right, -1 left
    float velocityX = 0.0f;
    float velocityY = 0.0f;
    float positionX = 0.0f;
    float positionY = 0.0f;
    std::int32_t jumpsRemaining = 0;    // FTAttributes::jumps_max - FTStruct::jumps_used
    std::uint8_t groundedState = 0;     // 0 grounded, 1 airborne
    std::uint8_t hurtboxState = 0;
    std::uint16_t hitstunCounter = 0;   // masked to 0 outside hitstun (§5.2)
    std::uint32_t damagePercent = 0;
    float scaleX = 0.0f;                // root joint (TopN) DObj scale; 0 if unreadable
    float scaleY = 0.0f;
    std::int32_t characterSpecific = 0; // FTStruct::passive_vars[0] (Samus/DK/Kirby)
    std::int32_t shieldHealth = 0;
    std::uint8_t specialHitStatus = 0;
    float knockbackResist = 0.0f;
};

// Raw controller state from gSYControllerDevices[port], updated even when control-locked
// during countdown/frame 0 or paused (docs/RMGR_SPEC.md §4.2, §5.7).
struct ControllerInput
{
    std::uint16_t buttons = 0;
    std::int8_t stickX = 0;
    std::int8_t stickY = 0;
};

// ItemObject::holderPort value for an item that no fighter is holding (and for all Weapons).
constexpr std::uint8_t kItemNotHeld = 0xFFu;

// One live Item (linkId 4) or Weapon (linkId 5) GObj (docs/RMGR_SPEC.md §5.3).
struct ItemObject
{
    std::uint32_t objectAddress = 0;
    std::uint8_t linkId = 0;            // 4 = Item (ITKind), 5 = Weapon (WPKind)
    std::int32_t kind = 0;
    float positionX = 0.0f;
    float positionY = 0.0f;
    float positionZ = 0.0f;
    float scaleX = 0.0f;
    float scaleY = 0.0f;
    // Port (0-3) of the fighter holding this Item (ITStruct.is_hold set), else kItemNotHeld.
    // While held the position fields are not world coordinates.
    std::uint8_t holderPort = kItemNotHeld;
};

// Live stage-hazard flags; currently Dream Land's Whispy Woods wind (docs/RMGR_SPEC.md §5.4).
struct StageHazards
{
    bool whispyBlowing = false;
    bool whispyBlowingRight = false;    // meaningful only when whispyBlowing is true
};

// Maps an exact mupen64plus.ini GoodName to a recognized RomVariant, or Unknown.
// Exact matching is intentional so unmapped regional dumps or newer mod releases
// never chase shifted RDRAM addresses.
RomVariant ResolveRomVariant(std::string_view goodName) noexcept;

// Reads gSCManagerSceneData.scene_curr, or nullopt if variant is Unknown or read fails.
std::optional<std::uint8_t> ReadCurrentScreen(const RdramView& rdram, RomVariant variant) noexcept;

// Reads live sSYUtilsRandomSeed (§5.1, §5.6), or nullopt if variant is Unknown or read fails.
std::optional<std::int32_t> ReadRngSeed(const RdramView& rdram, RomVariant variant) noexcept;

// Reads *gSCManagerBattleState, or nullopt if variant is Unknown or any pointer/read fails.
std::optional<MatchInfo> ReadMatchInfo(const RdramView& rdram, RomVariant variant) noexcept;

// Reads SCPlayerData for port 0..3 from a valid matchInfoPtr, or nullopt if out of range.
std::optional<PortMatchInfo> ReadPortMatchInfo(
    const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept;

// Lightweight 2-hop check for whether port 0..3 has a live FTStruct (avoids reading all
// fighter fields while waiting for battle-load DMA to finish before countdown starts).
bool HasValidFighter(const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept;

// Chases SCPlayerData -> GObj -> FTStruct for port 0..3, returning nullopt if not live.
std::optional<PortPlayerState> ReadPortPlayerState(
    const RdramView& rdram, std::uint32_t matchInfoPtr, int port) noexcept;

// Reads raw gSYControllerDevices[port] for port 0..3 (§4.2, §5.7), or nullopt on failure.
std::optional<ControllerInput> ReadControllerDevice(
    const RdramView& rdram, RomVariant variant, int port) noexcept;

// Reads sIFCommonBattlePausePlayer (0..3, §5.7), or nullopt if variant is Unknown or read fails.
std::optional<std::uint8_t> ReadPausingPort(const RdramView& rdram, RomVariant variant) noexcept;

// Walks gGCCommonLinks[4] (Items) and gGCCommonLinks[5] (Weapons) into caller-supplied out,
// reporting held Items via holderPort and capping each list at 32 nodes so corrupt cycles terminate cleanly.
// Returns a count (not std::optional) because unreadable lists and empty lists both emit zero
// sparse ItemUpdate events.
std::size_t ReadItemObjects(
    const RdramView& rdram, RomVariant variant, std::span<ItemObject> out) noexcept;

// Reads stage-specific live hazards for stageId (all false for unrecognized stages or variants).
// Returns StageHazards by value (not std::optional) because unreadable and inactive hazards
// both emit no sparse StageHazardUpdate event.
StageHazards ReadStageHazards(
    const RdramView& rdram, RomVariant variant, std::uint8_t stageId) noexcept;
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64MEMORY_HPP
