/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64Format.hpp"

#include <algorithm>
#include <cassert>
#include <limits>

namespace rmgk::replay::smash64
{
namespace
{
constexpr std::uint32_t kLcgMultiplier = 214013u;
constexpr std::uint32_t kLcgIncrement = 2531011u;

template <std::size_t Size, typename FillFn>
bool EmitExtension(RmgrWriter& writer, Smash64EventCode code, FillFn&& fill) noexcept
{
    std::array<std::uint8_t, Size> buf{};
    ByteWriter w(buf.data(), buf.size());
    fill(w);
    assert(w.Ok() && w.Written() == buf.size());
    return writer.WriteExtensionEvent(static_cast<std::uint8_t>(code), buf);
}
} // namespace

std::optional<std::uint16_t> StepsToReachSeed(std::int32_t from, std::int32_t to) noexcept
{
    // O(32) Brown LCG jump-ahead distance: a = 214013 == 1 (mod 4) and c = 2531011 is odd, so the
    // LCG has full period 2^32 and reaches `to` in a unique step count (docs/RMGR_SPEC.md §5.1).
    std::uint32_t cur = static_cast<std::uint32_t>(from);
    const std::uint32_t target = static_cast<std::uint32_t>(to);
    std::uint32_t a = kLcgMultiplier;
    std::uint32_t c = kLcgIncrement;
    std::uint32_t mask = 1u;
    std::uint32_t dist = 0u;
    while (cur != target)
    {
        if (((cur ^ target) & mask) != 0u)
        {
            cur = cur * a + c;
            dist |= mask;
        }
        c = (a + 1u) * c;
        a *= a;
        mask <<= 1u;
    }
    if (dist > kSceneSeedMaxDraws) { return std::nullopt; }
    return static_cast<std::uint16_t>(dist);
}

std::uint8_t EncodeStageHazardFlags(StageHazards hazards) noexcept
{
    if (!hazards.whispyBlowing) { return 0u; }
    return hazards.whispyBlowingRight
        ? static_cast<std::uint8_t>(kHazardFlagWhispyBlowing | kHazardFlagWhispyBlowingRight)
        : kHazardFlagWhispyBlowing;
}

bool WriteMatchSettings(RmgrWriter& writer, const MatchSettingsInput& input) noexcept
{
    return EmitExtension<kMatchSettingsPayloadSize>(writer, Smash64EventCode::MatchSettings,
        [&](ByteWriter& w) noexcept {
            const MatchInfo& mi = input.matchInfo;
            w.WriteU8(mi.stageId);
            w.WriteU8(mi.gameType);
            w.WriteU8(mi.stockCountSetting);
            w.WriteU8(mi.timeLimitMinutes);
            w.WriteU8(mi.damageRatio);
            w.WriteU8(mi.itemFrequency);
            w.WriteU8(mi.teamsEnabled ? 1u : 0u);
            w.WriteU8(mi.handicapMode);

            for (const PortMatchInfo& p : input.ports) { w.WriteU8(p.characterId); }
            for (const PortMatchInfo& p : input.ports) { w.WriteU8(p.costumeId); }
            for (const PortMatchInfo& p : input.ports) { w.WriteU8(p.teamColor); }
            for (const PortMatchInfo& p : input.ports) { w.WriteU8(p.team); }
            for (const PortMatchInfo& p : input.ports) { w.WriteU8(p.seated ? p.handicap : 0u); }
            for (const PortMatchInfo& p : input.ports) { w.WriteU8(p.seated ? p.cpuLevel : 0u); }

            w.WriteS32(mi.rngSeed);
            if (input.legacyRemixToggles) { w.WriteBytes(input.legacyRemixToggles->data(), input.legacyRemixToggles->size()); }
            else { w.WriteZeros(kLegacyRemixToggleCount); }
            w.WriteU8(mi.teamAttack ? 1u : 0u);

            const SceneCapture sc = input.sceneCapture.value_or(SceneCapture{});
            w.WriteS32(sc.sceneSeed);
            w.WriteU8(sc.draws.has_value() ? 1u : 0u);
            w.WriteU16(sc.draws.value_or(0u));
            w.WriteS32(sc.sceneSeedPrev);
            w.WriteU32(sc.sceneFrameCounter);

            const std::uint64_t itemToggles =
                static_cast<std::uint64_t>(mi.itemToggles) |
                (static_cast<std::uint64_t>(input.extendedItemToggles.value_or(0u)) << 32u);
            w.WriteU64(itemToggles);
        });
}

bool WriteRemixSettingsKind(RmgrWriter& writer, std::uint8_t kind, std::uint8_t captureSource,
                            std::span<const std::uint32_t> values) noexcept
{
    if (writer.Failed()) { return false; }
    if (values.size() > std::numeric_limits<std::uint32_t>::max()) { writer.MarkFailed(); return false; }

    auto writeChunk = [&](std::uint32_t totalCount, std::uint32_t offset,
                          std::span<const std::uint32_t> slice) noexcept -> bool {
        return EmitExtension<kRemixSettingsPayloadSize>(writer, Smash64EventCode::RemixSettings,
            [&](ByteWriter& w) noexcept {
                w.WriteU8(kind);
                w.WriteU8(captureSource);
                w.WriteZeros(2u);
                w.WriteU32(totalCount);
                w.WriteU32(offset);
                for (std::uint32_t v : slice) { w.WriteU32(v); }
                w.WriteZeros((kRemixSettingsChunkElements - slice.size()) * sizeof(std::uint32_t));
            });
    };

    if (values.empty()) { return writeChunk(0u, 0u, {}); }
    const std::uint32_t totalCount = static_cast<std::uint32_t>(values.size());
    for (std::size_t offset = 0; offset < values.size(); offset += kRemixSettingsChunkElements)
    {
        const std::size_t len = std::min(kRemixSettingsChunkElements, values.size() - offset);
        if (!writeChunk(totalCount, static_cast<std::uint32_t>(offset), values.subspan(offset, len))) { return false; }
    }
    return true;
}

bool WriteStateFrame(RmgrWriter& writer, std::int32_t frame, std::uint8_t port,
                     const PortMatchInfo& portInfo, const PortPlayerState& state) noexcept
{
    if (writer.Failed()) { return false; }
    if (port >= 4u) { writer.MarkFailed(); return false; }
    return EmitExtension<kStateFramePayloadSize>(writer, Smash64EventCode::StateFrame,
        [&](ByteWriter& w) noexcept {
            w.WriteS32(frame);
            w.WriteU8(port);
            w.WriteU8(portInfo.characterId);
            w.WriteU16(state.actionStateId);
            w.WriteF32(state.positionX);
            w.WriteF32(state.positionY);
            w.WriteS32(state.facingDirection);
            w.WriteF32(state.velocityX);
            w.WriteF32(state.velocityY);
            w.WriteU32(state.damagePercent);
            w.WriteS8(portInfo.stocksRemaining);
            // Clamp signed jumpsRemaining at 0 so a transient negative value never wraps to ~255.
            w.WriteU8(static_cast<std::uint8_t>(std::max<std::int32_t>(0, state.jumpsRemaining)));
            w.WriteU8(state.groundedState);
            w.WriteU8(state.hurtboxState);
            w.WriteU16(state.hitstunCounter);
            w.WriteU32(state.actionFrameCounter);
            w.WriteU32(portInfo.comboHitCount);
            w.WriteU32(portInfo.comboDamage);
            w.WriteF32(state.scaleX);
            w.WriteF32(state.scaleY);
            w.WriteS32(state.characterSpecific);
            w.WriteS32(state.shieldHealth);
            w.WriteU8(state.specialHitStatus);
            w.WriteF32(state.knockbackResist);
        });
}

bool WriteItemUpdate(RmgrWriter& writer, std::int32_t frame, const ItemObject& item) noexcept
{
    return EmitExtension<kItemUpdatePayloadSize>(writer, Smash64EventCode::ItemUpdate,
        [&](ByteWriter& w) noexcept {
            w.WriteS32(frame);
            w.WriteU32(item.objectAddress);
            w.WriteU8(item.linkId);
            w.WriteS32(item.kind);
            w.WriteF32(item.positionX);
            w.WriteF32(item.positionY);
            w.WriteF32(item.positionZ);
            w.WriteF32(item.scaleX);
            w.WriteF32(item.scaleY);
        });
}

bool WriteStageHazardUpdate(RmgrWriter& writer, std::int32_t frame, std::uint8_t hazardFlags) noexcept
{
    return EmitExtension<kStageHazardUpdatePayloadSize>(writer, Smash64EventCode::StageHazardUpdate,
        [&](ByteWriter& w) noexcept {
            w.WriteS32(frame);
            w.WriteU8(hazardFlags);
        });
}

bool WriteRngSeed(RmgrWriter& writer, std::int32_t frame, std::int32_t seed) noexcept
{
    return EmitExtension<kRngSeedPayloadSize>(writer, Smash64EventCode::RngSeed,
        [&](ByteWriter& w) noexcept {
            w.WriteS32(frame);
            w.WriteS32(seed);
        });
}

bool WritePauseFrame(RmgrWriter& writer, std::int32_t frame, std::uint32_t pauseIndex,
                     std::uint8_t port, ControllerInput input, std::uint8_t pausingPort) noexcept
{
    if (writer.Failed()) { return false; }
    if (port >= 4u) { writer.MarkFailed(); return false; }
    return EmitExtension<kPauseFramePayloadSize>(writer, Smash64EventCode::PauseFrame,
        [&](ByteWriter& w) noexcept {
            w.WriteS32(frame);
            w.WriteU32(pauseIndex);
            w.WriteU8(port);
            w.WriteU16(input.buttons);
            w.WriteS8(input.stickX);
            w.WriteS8(input.stickY);
            w.WriteU8(pausingPort);
        });
}

bool WriteMatchResult(RmgrWriter& writer, const std::array<PortMatchInfo, 4>& ports) noexcept
{
    return EmitExtension<kMatchResultPayloadSize>(writer, Smash64EventCode::MatchResult,
        [&](ByteWriter& w) noexcept {
            for (const PortMatchInfo& p : ports)
            {
                w.WriteS8(p.seated ? p.stocksRemaining : static_cast<std::int8_t>(-1));
            }
        });
}
} // namespace rmgk::replay::smash64
