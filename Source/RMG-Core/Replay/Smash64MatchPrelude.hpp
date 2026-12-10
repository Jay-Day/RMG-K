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
// screen-switch capture and live fallback avoid steady-state heap allocation.
// Callers own two separate buffers (scene capture vs live fallback) and must not copy
// these ~16 KiB buffers into rollback checkpoints. Kinds 1 and 2 always hold fixed
// 76/22 element arrays (zero-filled on read failure to match the fv5 wire layout).
struct PendingRemixSettings
{
    std::uint64_t generation = 0;
    std::array<std::uint32_t, kRemixToggleWalkBufferSize> toggles{};
    std::size_t toggleCount = 0;
    std::array<std::uint32_t, kRemixCssPanelElementCount> cssPanel{};
    std::array<std::uint32_t, kRemixModeGlobalCount> modeGlobals{};
};

// Compact copyable POD capturing 0x16 screen-switch RNG/frame state (docs/RMGR_SPEC.md §5.1).
// Callers must clear any held SceneSnapshot on leaving the VS battle screen, on StartSession,
// and on rollback invalidation; remixGeneration guards against stale sceneRemixBuf reuse.
struct SceneSnapshot
{
    std::int32_t sceneSeed = 0;
    std::int32_t sceneSeedPrev = 0;
    std::uint32_t sceneFrameCounter = 0;
    bool hasRemixSettings = false;
    std::uint64_t remixGeneration = 0;
};

// Raw applied cheat entry with a u32 index (clamped to kCheatIndexNone - 1 on write).
struct AppliedCheatView
{
    std::uint32_t cheatIndex = 0;
    std::uint32_t address = 0;
    std::uint32_t value = 0;
};

// Non-owning view of match-open metadata that cannot be read from RDRAM. All referenced
// storage must remain valid and unmodified for the duration of the synchronous
// WriteMatchPrelude call and is never retained (netplay/UI threads must not mutate player
// name or save backing storage during the call).
// When saveDataAvailable is false, no SaveData events are written. When true, cartridge
// kinds 0, 1, 2 are always emitted in that order (empty/omitted kind emits one totalSize=0
// event), followed by any Controller Pak kinds 3-6 in ascending order (at most one per kind).
struct MatchOpenMetadataView
{
    std::array<std::string_view, 4> playerNames;
    SessionSettingsData sessionSettings;
    std::span<const AppliedCheatView> cheats;
    bool saveDataAvailable = false;
    std::span<const RawSaveView> saveData;
};

// Captures sceneSeed, Remix Global.frame_counter, and RemixSettings into caller-owned
// sceneRemixOut at the 0x16 VS battle screen switch (docs/RMGR_SPEC.md §5.1, §5.8).
// No allocation on the steady-state path besides warning callbacks.
std::optional<SceneSnapshot> CaptureSceneSnapshot(
    const RdramView& rdram, RomVariant variant, std::int32_t prevCallbackSeed,
    PendingRemixSettings& sceneRemixOut, const WarningCallback& warn = {}) noexcept;

// Writes the match opening prelude: EventPayloads, MatchStart, SessionSettings, CheatCode,
// SaveData, MatchSettings, and on Remix RemixSettings kinds 0/1/2 (captureSource 0 from
// sceneRemixBuf when generation matches, or 1 live fallback into fallbackRemixBuf).
// No allocation on the steady-state path besides amortized 256 KiB slab growth; warning
// callbacks may allocate.
bool WriteMatchPrelude(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant, const MatchInfo& matchInfo,
    const std::array<PortMatchInfo, 4>& ports, const MatchOpenMetadataView& meta,
    const SceneSnapshot* scene, const PendingRemixSettings& sceneRemixBuf,
    PendingRemixSettings& fallbackRemixBuf, const WarningCallback& warn = {}) noexcept;
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64MATCHPRELUDE_HPP
