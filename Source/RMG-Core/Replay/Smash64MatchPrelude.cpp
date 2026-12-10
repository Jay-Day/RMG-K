/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64MatchPrelude.hpp"

#include "Replay/Smash64Format.hpp"

#include <algorithm>
#include <cstdio>

namespace rmgk::replay::smash64
{
namespace
{
void EmitWarning(const WarningCallback& warn, std::string_view message) noexcept
{
    if (!warn) { return; }
    try { warn(message); }
    catch (...) {}
}

void ReadRemixIntoBuffer(const RdramView& rdram, RomVariant variant,
                         PendingRemixSettings& out, const WarningCallback& warn) noexcept
{
    const ToggleWalkResult walk = ReadRemixTogglesList(rdram, variant, out.toggles);
    if (walk.status == ToggleWalkStatus::Ok)
    {
        out.toggleCount = walk.count;
    }
    else
    {
        out.toggleCount = 0;
        char buf[160];
        const char* reason = (walk.status == ToggleWalkStatus::NodeLimitExceeded)
            ? "hit node limit"
            : ((walk.status == ToggleWalkStatus::BufferTooSmall) ? "buffer too small" : "invalid pointer");
        std::snprintf(buf, sizeof(buf),
            "Replay: Remix Toggles.asm walk failed (%s in list %zu); emitting empty kind 0",
            reason, walk.failedList);
        EmitWarning(warn, buf);
    }

    if (const auto css = ReadRemixCssPanelSettings(rdram, variant))
    {
        out.cssPanel = *css;
        out.hasCssPanel = true;
    }
    else
    {
        out.hasCssPanel = false;
        EmitWarning(warn, "Replay: failed reading Remix CSS panel settings; emitting empty kind 1");
    }

    if (const auto globals = ReadRemixModeGlobals(rdram, variant))
    {
        out.modeGlobals = *globals;
        out.hasModeGlobals = true;
    }
    else
    {
        out.hasModeGlobals = false;
        EmitWarning(warn, "Replay: failed reading Remix mode globals; emitting empty kind 2");
    }
}
} // namespace

std::optional<SceneSnapshot> CaptureSceneSnapshot(
    const RdramView& rdram, RomVariant variant, std::int32_t prevCallbackSeed,
    PendingRemixSettings& remixOut, const WarningCallback& warn) noexcept
{
    const auto seed = ReadRngSeed(rdram, variant);
    if (!seed) { return std::nullopt; }

    SceneSnapshot snap;
    snap.sceneSeed = *seed;
    snap.sceneSeedPrev = prevCallbackSeed;
    if (variant == RomVariant::Remix)
    {
        if (const auto fc = ReadGlobalFrameCounter(rdram, variant))
        {
            snap.sceneFrameCounter = *fc;
        }
        else
        {
            EmitWarning(warn, "Replay: failed reading Remix Global.frame_counter at screen switch");
        }
        ReadRemixIntoBuffer(rdram, variant, remixOut, warn);
        snap.hasRemixSettings = true;
    }
    return snap;
}

bool WriteMatchPrelude(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant, const MatchInfo& matchInfo,
    const std::array<PortMatchInfo, 4>& ports, const MatchOpenMetadataView& meta,
    const SceneSnapshot* scene, PendingRemixSettings& remixBuf,
    const WarningCallback& warn) noexcept
{
    if (!writer.WriteEventPayloads(kSmash64EventPayloads)) { return false; }

    MatchStartView start;
    start.playerNames = meta.playerNames;
    for (std::size_t p = 0; p < 4u; ++p)
    {
        start.slotType[p] = static_cast<SlotType>(ports[p].slotType);
    }
    if (!writer.WriteMatchStartView(start)) { return false; }
    if (!writer.WriteSessionSettings(meta.sessionSettings)) { return false; }

    for (CheatCodeData code : meta.cheats)
    {
        code.frame = 0;
        code.cheatIndex = std::min<std::uint16_t>(code.cheatIndex, kCheatIndexNone - 1u);
        if (!writer.WriteCheatCode(code)) { return false; }
    }
    for (const RawSaveView& save : meta.saveData)
    {
        if (!writer.WriteSaveDataView(save, 0)) { return false; }
    }

    MatchSettingsInput ms;
    ms.matchInfo = matchInfo;
    ms.ports = ports;
    if (scene != nullptr)
    {
        const auto draws = StepsToReachSeed(scene->sceneSeed, matchInfo.rngSeed);
        ms.sceneCapture = SceneCapture{
            scene->sceneSeed, scene->sceneSeedPrev, scene->sceneFrameCounter, draws};
        if (draws)
        {
            if (scene->sceneSeedPrev != scene->sceneSeed)
            {
                EmitWarning(warn,
                    "Replay: scene seed differs from the previous callback's seed (a draw fell between them)");
            }
        }
        else
        {
            EmitWarning(warn,
                "Replay: scene seed does not lead to the match's seed within 65535 draws, marking sceneSeedValid=0");
        }
    }
    if (variant == RomVariant::Remix)
    {
        ms.legacyRemixToggles = ReadLegacyRemixToggles(rdram, variant);
        ms.extendedItemToggles = ReadExtendedItemToggles(rdram, variant);
    }
    if (!WriteMatchSettings(writer, ms)) { return false; }

    if (variant == RomVariant::Remix)
    {
        std::uint8_t captureSource = 0u;
        if (scene == nullptr || !scene->hasRemixSettings)
        {
            captureSource = 1u;
            ReadRemixIntoBuffer(rdram, variant, remixBuf, warn);
        }
        const std::span<const std::uint32_t> toggles(remixBuf.toggles.data(), remixBuf.toggleCount);
        const std::span<const std::uint32_t> css =
            remixBuf.hasCssPanel ? std::span<const std::uint32_t>(remixBuf.cssPanel)
                                 : std::span<const std::uint32_t>{};
        const std::span<const std::uint32_t> globals =
            remixBuf.hasModeGlobals ? std::span<const std::uint32_t>(remixBuf.modeGlobals)
                                    : std::span<const std::uint32_t>{};
        if (!WriteRemixSettingsKind(writer, 0u, captureSource, toggles) ||
            !WriteRemixSettingsKind(writer, 1u, captureSource, css) ||
            !WriteRemixSettingsKind(writer, 2u, captureSource, globals))
        {
            return false;
        }
    }
    return true;
}
} // namespace rmgk::replay::smash64
