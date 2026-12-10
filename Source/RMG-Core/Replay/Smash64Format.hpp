/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_SMASH64FORMAT_HPP
#define CORE_REPLAY_SMASH64FORMAT_HPP

#include "Replay/RmgrWriter.hpp"
#include "Replay/Smash64Memory.hpp"
#include "Replay/Smash64RemixMemory.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace rmgk::replay::smash64
{
// Game-family identity and wire sizes for smash64 familyVersion 5 (docs/RMGR_SPEC.md §5).
inline constexpr std::string_view kSmash64GameFamily = "smash64";
inline constexpr std::uint16_t kSmash64FamilyVersion = 5;

inline constexpr std::uint16_t kStateFramePayloadSize = 71;
inline constexpr std::uint16_t kItemUpdatePayloadSize = 33;
inline constexpr std::uint16_t kStageHazardUpdatePayloadSize = 5;
inline constexpr std::uint16_t kMatchSettingsPayloadSize = 99;
inline constexpr std::uint16_t kMatchResultPayloadSize = 4;
inline constexpr std::uint16_t kRngSeedPayloadSize = 8;
inline constexpr std::uint16_t kPauseFramePayloadSize = 14;
inline constexpr std::uint16_t kRemixSettingsPayloadSize = 268;
inline constexpr std::size_t kRemixSettingsChunkElements = 64;

// Maximum verified LCG draws between 0x16 screen switch and file open (docs/RMGR_SPEC.md §5.1).
inline constexpr std::uint16_t kSceneSeedMaxDraws = 0xFFFFu;

// StageHazardUpdate bitmask flags (docs/RMGR_SPEC.md §5.4).
inline constexpr std::uint8_t kHazardFlagWhispyBlowing = 0x01u;
inline constexpr std::uint8_t kHazardFlagWhispyBlowingRight = 0x02u;

// smash64 familyVersion 5 extension event codes (docs/RMGR_SPEC.md §5.0).
enum class Smash64EventCode : std::uint8_t
{
    StateFrame        = 0x04,
    ItemUpdate        = 0x06,
    StageHazardUpdate = 0x07,
    MatchSettings     = 0x08,
    MatchResult       = 0x09,
    RngSeed           = 0x0C,
    PauseFrame        = 0x0D,
    RemixSettings     = 0x0F,
};

// Extension table passed to RmgrWriter::WriteEventPayloads for every smash64 fv5 file (§5.0).
inline constexpr std::array<EventPayloadEntry, 8> kSmash64EventPayloads = {{
    {static_cast<std::uint8_t>(Smash64EventCode::StateFrame), kStateFramePayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::ItemUpdate), kItemUpdatePayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::StageHazardUpdate), kStageHazardUpdatePayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::MatchSettings), kMatchSettingsPayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::MatchResult), kMatchResultPayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::RngSeed), kRngSeedPayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::PauseFrame), kPauseFramePayloadSize},
    {static_cast<std::uint8_t>(Smash64EventCode::RemixSettings), kRemixSettingsPayloadSize},
}};

// Screen-switch RNG/frame capture written into MatchSettings (docs/RMGR_SPEC.md §5.1).
// When draws is std::nullopt, WriteMatchSettings keeps sceneSeed/sceneSeedPrev/sceneFrameCounter
// as captured and writes sceneSeedValid=0, sceneSeedDraws=0 per §5.1.
struct SceneCapture
{
    std::int32_t sceneSeed = 0;
    std::int32_t sceneSeedPrev = 0;
    std::uint32_t sceneFrameCounter = 0;
    std::optional<std::uint16_t> draws;
};

struct MatchSettingsInput
{
    MatchInfo matchInfo;
    std::array<PortMatchInfo, 4> ports;
    std::optional<SceneCapture> sceneCapture;
    std::optional<std::array<std::uint8_t, kLegacyRemixToggleCount>> legacyRemixToggles;
    std::optional<std::uint32_t> extendedItemToggles;
};

// Computes exact LCG step count from `from` to `to` under s' = s*214013 + 2531011 (mod 2^32)
// in O(32) time (docs/RMGR_SPEC.md §5.1, §5.6). Returns std::nullopt if distance > 65535;
// callers pass the optional into SceneCapture::draws so WriteMatchSettings maps nullopt to
// sceneSeedValid=0 and sceneSeedDraws=0 in one place.
std::optional<std::uint16_t> StepsToReachSeed(std::int32_t from, std::int32_t to) noexcept;

// Encodes live stage hazards into StageHazardUpdate flags (§5.4); bit 1 requires bit 0.
std::uint8_t EncodeStageHazardFlags(StageHazards hazards) noexcept;

// Writes MatchSettings (0x08, 99 B, §5.1); unseated ports leave handicap/cpuLevel at 0.
bool WriteMatchSettings(RmgrWriter& writer, const MatchSettingsInput& input) noexcept;

// Writes one RemixSettings (0x0F, 268 B/chunk, §5.8) kind group in 64-element chunks;
// an empty span writes one all-zero chunk with totalCount=0 and offset=0.
bool WriteRemixSettingsKind(RmgrWriter& writer, std::uint8_t kind, std::uint8_t captureSource,
                            std::span<const std::uint32_t> values) noexcept;

// Writes StateFrame (0x04, 71 B, §5.2); fails if port >= 4.
bool WriteStateFrame(RmgrWriter& writer, std::int32_t frame, std::uint8_t port,
                     const PortMatchInfo& portInfo, const PortPlayerState& state) noexcept;

// Writes ItemUpdate (0x06, 33 B, §5.3).
bool WriteItemUpdate(RmgrWriter& writer, std::int32_t frame, const ItemObject& item) noexcept;

// Writes StageHazardUpdate (0x07, 5 B, §5.4) unconditionally; caller gates sparse emission.
bool WriteStageHazardUpdate(RmgrWriter& writer, std::int32_t frame, std::uint8_t hazardFlags) noexcept;

// Writes RngSeed (0x0C, 8 B, §5.6).
bool WriteRngSeed(RmgrWriter& writer, std::int32_t frame, std::int32_t seed) noexcept;

// Writes PauseFrame (0x0D, 14 B, §5.7); fails if port >= 4.
bool WritePauseFrame(RmgrWriter& writer, std::int32_t frame, std::uint32_t pauseIndex,
                     std::uint8_t port, ControllerInput input, std::uint8_t pausingPort) noexcept;

// Writes MatchResult (0x09, 4 B, §5.5); maps unseated ports to -1 so stale stocks are never written.
bool WriteMatchResult(RmgrWriter& writer, const std::array<PortMatchInfo, 4>& ports) noexcept;
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64FORMAT_HPP
