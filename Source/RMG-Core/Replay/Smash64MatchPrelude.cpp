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
    }
    else
    {
        out.cssPanel.fill(0u);
        EmitWarning(warn, "Replay: failed reading Remix CSS panel settings; emitting zero-filled kind 1");
    }

    if (const auto globals = ReadRemixModeGlobals(rdram, variant))
    {
        out.modeGlobals = *globals;
    }
    else
    {
        out.modeGlobals.fill(0u);
        EmitWarning(warn, "Replay: failed reading Remix mode globals; emitting zero-filled kind 2");
    }
}

const RawSaveView* FindSaveKind(std::span<const RawSaveView> saves, SaveKind kind) noexcept
{
    for (const RawSaveView& s : saves)
    {
        if (s.kind == kind) { return &s; }
    }
    return nullptr;
}
} // namespace

std::optional<SceneSnapshot> CaptureSceneSnapshot(
    const RdramView& rdram, RomVariant variant, std::int32_t prevCallbackSeed,
    PendingRemixSettings& sceneRemixOut, const WarningCallback& warn) noexcept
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
        ReadRemixIntoBuffer(rdram, variant, sceneRemixOut, warn);
        if (++sceneRemixOut.generation == 0u) { ++sceneRemixOut.generation; }
        snap.hasRemixSettings = true;
        snap.remixGeneration = sceneRemixOut.generation;
    }
    return snap;
}

bool WriteMatchPrelude(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant, const MatchInfo& matchInfo,
    const std::array<PortMatchInfo, 4>& ports, const MatchOpenMetadataView& meta,
    const SceneSnapshot* scene, const PendingRemixSettings& sceneRemixBuf,
    PendingRemixSettings& fallbackRemixBuf, const WarningCallback& warn) noexcept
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

    // Match-open cheats carry frame = 0; cheatIndex 0xFFFF (kCheatIndexNone) is reserved for
    // mid-match disable, so u32 indices >= 0xFFFF clamp to kCheatIndexNone - 1 (docs/RMGR_SPEC.md §4.5).
    for (const AppliedCheatView& raw : meta.cheats)
    {
        CheatCodeData code{};
        code.frame = 0;
        code.cheatIndex = static_cast<std::uint16_t>(
            std::min<std::uint32_t>(raw.cheatIndex, kCheatIndexNone - 1u));
        code.address = raw.address;
        code.value = raw.value;
        if (!writer.WriteCheatCode(code)) { return false; }
    }

    if (meta.saveDataAvailable)
    {
        // Always emit cartridge save kinds 0, 1, 2 in canonical order regardless of caller order;
        // omitted/empty kinds emit one totalSize=0 event (docs/RMGR_SPEC.md §4.6).
        constexpr std::array<SaveKind, 3> kCartridgeKinds = {
            SaveKind::Eeprom, SaveKind::Sram, SaveKind::FlashRam};
        for (SaveKind kind : kCartridgeKinds)
        {
            const RawSaveView* found = FindSaveKind(meta.saveData, kind);
            const RawSaveView view = found ? *found : RawSaveView{kind, {}};
            if (!writer.WriteSaveDataView(view, 0)) { return false; }
        }
        constexpr std::array<SaveKind, 4> kPakKinds = {
            SaveKind::ControllerPak0, SaveKind::ControllerPak1,
            SaveKind::ControllerPak2, SaveKind::ControllerPak3};
        for (SaveKind kind : kPakKinds)
        {
            if (const RawSaveView* found = FindSaveKind(meta.saveData, kind))
            {
                if (!writer.WriteSaveDataView(*found, 0)) { return false; }
            }
        }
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
        // Prefer the 0x16 screen-switch snapshot (captureSource=0) when present and its
        // generation still matches sceneRemixBuf (docs/RMGR_SPEC.md §5.8). If no scene was
        // captured, the scene lacked Remix settings (keep its verified sceneSeed in MatchSettings
        // above rather than discarding it), or a rollback left sceneRemixBuf on a newer
        // generation, fall back to live match-open reads (captureSource=1) in fallbackRemixBuf.
        std::uint8_t captureSource = 0u;
        const PendingRemixSettings* source = &sceneRemixBuf;
        if (scene == nullptr || !scene->hasRemixSettings)
        {
            captureSource = 1u;
            ReadRemixIntoBuffer(rdram, variant, fallbackRemixBuf, warn);
            source = &fallbackRemixBuf;
        }
        else if (scene->remixGeneration == 0u || scene->remixGeneration != sceneRemixBuf.generation)
        {
            EmitWarning(warn,
                "Replay: scene Remix settings buffer generation mismatch; falling back to live capture");
            captureSource = 1u;
            ReadRemixIntoBuffer(rdram, variant, fallbackRemixBuf, warn);
            source = &fallbackRemixBuf;
        }

        const std::span<const std::uint32_t> toggles(source->toggles.data(), source->toggleCount);
        if (!WriteRemixSettingsKind(writer, 0u, captureSource, toggles) ||
            !WriteRemixSettingsKind(writer, 1u, captureSource, source->cssPanel) ||
            !WriteRemixSettingsKind(writer, 2u, captureSource, source->modeGlobals))
        {
            return false;
        }
    }
    return true;
}
} // namespace rmgk::replay::smash64
