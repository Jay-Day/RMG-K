/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_SMASH64MATCHPRELUDE_HPP
#define CORE_REPLAY_SMASH64MATCHPRELUDE_HPP

#include "Replay/RdramView.hpp"
#include "Replay/RmgrWriter.hpp"
#include "Replay/Smash64FrameSampler.hpp"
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
// Caller-owned Remix settings buffer pre-allocated once at StartSession so 0x16
// screen-switch capture and live fallback perform zero heap allocations inside StepFrame.
struct PendingRemixSettings
{
    std::array<std::uint32_t, kRemixToggleWalkBufferSize> toggles{};
    std::size_t toggleCount = 0;
    std::array<std::uint32_t, kRemixCssPanelElementCount> cssPanel{};
    bool hasCssPanel = false;
    std::array<std::uint32_t, kRemixModeGlobalCount> modeGlobals{};
    bool hasModeGlobals = false;
};

// Compact copyable POD capturing 0x16 screen-switch RNG/frame state (docs/RMGR_SPEC.md §5.1).
struct SceneSnapshot
{
    std::int32_t sceneSeed = 0;
    std::int32_t sceneSeedPrev = 0;
    std::uint32_t sceneFrameCounter = 0;
    bool hasRemixSettings = false;
};

// Non-owning view of match-open metadata that cannot be read from RDRAM. Callers own any
// backing storage pre-sized outside StepFrame so match open performs zero heap allocations.
struct MatchOpenMetadataView
{
    std::array<std::string_view, 4> playerNames;
    SessionSettingsData sessionSettings;
    std::span<const CheatCodeData> cheats;
    std::span<const RawSaveView> saveData;
};

// Captures sceneSeed, Remix Global.frame_counter, and RemixSettings into caller-owned remixOut
// at the 0x16 VS battle screen switch with zero heap allocation (docs/RMGR_SPEC.md §5.1, §5.8).
std::optional<SceneSnapshot> CaptureSceneSnapshot(
    const RdramView& rdram, RomVariant variant, std::int32_t prevCallbackSeed,
    PendingRemixSettings& remixOut, const WarningCallback& warn = {}) noexcept;

// Writes the match opening prelude with zero heap allocation (given pre-reserved writer slabs):
// EventPayloads, MatchStart, SessionSettings, CheatCode, SaveData, MatchSettings, and on Remix
// RemixSettings kinds 0/1/2 (captureSource 0 from scene snapshot or 1 live fallback).
bool WriteMatchPrelude(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant, const MatchInfo& matchInfo,
    const std::array<PortMatchInfo, 4>& ports, const MatchOpenMetadataView& meta,
    const SceneSnapshot* scene, PendingRemixSettings& remixBuf,
    const WarningCallback& warn = {}) noexcept;
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64MATCHPRELUDE_HPP
