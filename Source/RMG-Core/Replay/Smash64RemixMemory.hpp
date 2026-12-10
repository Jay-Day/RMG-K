/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_SMASH64REMIXMEMORY_HPP
#define CORE_REPLAY_SMASH64REMIXMEMORY_HPP

#include "Replay/RdramView.hpp"
#include "Replay/Smash64Memory.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace rmgk::replay::smash64
{
// Legacy MatchSettings toggle subset: 31 gameplay + 8 stage toggles (docs/RMGR_SPEC.md §5.1).
constexpr std::size_t kLegacyRemixToggleCount = 39;

// Hard node cap across all five Toggles.asm linked lists (docs/RMGR_SPEC.md §5.8, kind 0).
constexpr std::size_t kMaxRemixToggleNodes = 4096;

// Recommended caller buffer capacity (16 KiB, allocated once off the hot path) so
// ReadRemixTogglesList never fails with BufferTooSmall on any list within the node cap.
constexpr std::size_t kRemixToggleWalkBufferSize = kMaxRemixToggleNodes;

// 19 VS character-select debug menu per-port u32[4] arrays, item-major (docs/RMGR_SPEC.md §5.8, kind 1).
constexpr std::size_t kRemixCssPanelElementCount = 76;

// 22 scalar Remix mode/match globals (docs/RMGR_SPEC.md §5.8, kind 2).
constexpr std::size_t kRemixModeGlobalCount = 22;

enum class ToggleWalkStatus : std::uint8_t
{
    Ok,
    NotRemix,
    InvalidPointer,
    NodeLimitExceeded,
    BufferTooSmall,
};

struct ToggleWalkResult
{
    std::size_t count = 0;
    ToggleWalkStatus status = ToggleWalkStatus::Ok;
    std::size_t failedList = 0; // meaningful only when status != ToggleWalkStatus::Ok
};

// Reads Smash Remix's GameEnd.is_salty_runback flag (0x8048B174, docs/RMGR_SPEC.md §9).
// Treat this as a level and edge-detect 0->1 transitions: its hold duration is unconfirmed
// (it is zeroed in update_screen_'s _end branch), and back-to-back runbacks without a normal
// match end in between are a known gap. Returns nullopt if variant is not Remix or OOB.
std::optional<bool> ReadSaltyRunbackActive(const RdramView& rdram, RomVariant variant) noexcept;

// Reads Smash Remix Global.frame_counter (0x8003CB30, docs/RMGR_SPEC.md §5.1 sceneFrameCounter).
// Returns nullopt if variant is not Remix or the address is out of range.
std::optional<std::uint32_t> ReadGlobalFrameCounter(
    const RdramView& rdram, RomVariant variant) noexcept;

// Reads Smash Remix Item.EXTENDED_ENABLED_BITMASK (0x8044571C, high 32 bits of itemToggles).
// Returns nullopt if variant is not Remix or the address is out of range.
std::optional<std::uint32_t> ReadExtendedItemToggles(
    const RdramView& rdram, RomVariant variant) noexcept;

// Reads the 39 legacy MatchSettings toggle values (31 gameplay + 8 stage) in wire order (§5.1).
// Returns nullopt if variant is not Remix or any address is out of range.
std::optional<std::array<std::uint8_t, kLegacyRemixToggleCount>> ReadLegacyRemixToggles(
    const RdramView& rdram, RomVariant variant) noexcept;

// Walks Toggles.block_head_table[0..4] (docs/RMGR_SPEC.md §5.8, kind 0) into caller-supplied out
// with zero heap allocation. The kMaxRemixToggleNodes cap terminates corrupt cyclic lists (a cycle
// reports NodeLimitExceeded). On any non-Ok status, count is 0.
ToggleWalkResult ReadRemixTogglesList(
    const RdramView& rdram, RomVariant variant, std::span<std::uint32_t> out) noexcept;

// Reads the 19 VS CSS debug menu per-port u32[4] override arrays in item-major order (§5.8, kind 1).
// Returns nullopt if variant is not Remix or any address is out of range.
std::optional<std::array<std::uint32_t, kRemixCssPanelElementCount>> ReadRemixCssPanelSettings(
    const RdramView& rdram, RomVariant variant) noexcept;

// Reads the 22 scalar Remix mode/match globals in kind 2 wire order (§5.8, kind 2).
// StockMode byte tables (indices 6..13) are read as u8 and zero-extended to u32.
// Returns nullopt if variant is not Remix or any address is out of range.
std::optional<std::array<std::uint32_t, kRemixModeGlobalCount>> ReadRemixModeGlobals(
    const RdramView& rdram, RomVariant variant) noexcept;
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64REMIXMEMORY_HPP
