/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64FrameSampler.hpp"

#include <limits>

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
} // namespace

bool HasAllValidSeatedFighters(const RdramView& rdram, std::uint32_t matchInfoPtr) noexcept
{
    bool anySeated = false;
    for (int port = 0; port < 4; ++port)
    {
        const auto pm = ReadPortMatchInfo(rdram, matchInfoPtr, port);
        if (!pm) { return false; }
        if (!pm->seated) { continue; }
        anySeated = true;
        if (!HasValidFighter(rdram, matchInfoPtr, port)) { return false; }
    }
    return anySeated;
}

bool RecordGameplayFrame(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant, const MatchInfo& matchInfo,
    bool isCountdown, FrameTrackState& track, CountdownRefList& countdownRefs,
    std::span<ItemObject, kMaxItemObjects> itemScratch, const WarningCallback& warn) noexcept
{
    if (writer.Failed()) { return false; }
    if (!isCountdown)
    {
        track.countdownEnded = true;
        track.pauseIndex = 0;
    }

    const std::int32_t frameNumber = isCountdown ? track.countdownCount : track.frameNumber;
    const bool useRawDeviceInput = isCountdown || track.frameNumber == 0;
    auto writeFrameEvent = [&](auto&& writeFn) noexcept -> bool {
        if (isCountdown)
        {
            if (countdownRefs.Count() >= countdownRefs.Capacity() ||
                writer.Size() >= std::numeric_limits<std::uint32_t>::max())
            {
                EmitWarning(warn, "Replay: countdown event limit exceeded; aborting match recording");
                writer.MarkFailed();
                return false;
            }
        }
        // Every countdown event places int32_t frame at payload byte 0 (event start + 1).
        const std::size_t frameFieldOff = writer.Size() + 1u;
        if (!writeFn()) { return false; }
        if (isCountdown)
        {
            (void)countdownRefs.TryPush({static_cast<std::uint32_t>(frameFieldOff), frameNumber});
        }
        return true;
    };

    const auto rngSeedNow = ReadRngSeed(rdram, variant);
    if (!rngSeedNow)
    {
        writer.MarkFailed();
        return false;
    }

    for (int port = 0; port < 4; ++port)
    {
        const auto pm = ReadPortMatchInfo(rdram, matchInfo.matchInfoPtr, port);
        if (!pm || !pm->seated) { continue; }
        const auto st = ReadPortPlayerState(rdram, matchInfo.matchInfoPtr, port);
        if (!st) { continue; }

        InputFrameData input;
        input.frame = frameNumber;
        input.port = static_cast<std::uint8_t>(port);
        if (useRawDeviceInput)
        {
            const ControllerInput raw =
                ReadControllerDevice(rdram, variant, port).value_or(ControllerInput{});
            input.buttons = raw.buttons;
            input.stickX = raw.stickX;
            input.stickY = raw.stickY;
        }
        else
        {
            input.buttons = st->processedButtons;
            input.stickX = st->stickX;
            input.stickY = st->stickY;
        }
        if (!writeFrameEvent([&]() noexcept { return writer.WriteInputFrame(input); }) ||
            !writeFrameEvent([&]() noexcept {
                return WriteStateFrame(writer, frameNumber, static_cast<std::uint8_t>(port), *pm, *st);
            }))
        {
            return false;
        }
    }

    if (!track.hasRecordedAnyFrame || *rngSeedNow != track.lastRngSeed)
    {
        if (!writeFrameEvent([&]() noexcept { return WriteRngSeed(writer, frameNumber, *rngSeedNow); }))
        {
            return false;
        }
        track.lastRngSeed = *rngSeedNow;
    }

    const std::size_t itemCount = ReadItemObjects(rdram, variant, itemScratch);
    for (std::size_t i = 0; i < itemCount; ++i)
    {
        if (!writeFrameEvent([&]() noexcept {
                return WriteItemUpdate(writer, frameNumber, itemScratch[i]);
            }))
        {
            return false;
        }
    }

    const std::uint8_t hazardFlags =
        EncodeStageHazardFlags(ReadStageHazards(rdram, variant, matchInfo.stageId));
    if (hazardFlags != 0u)
    {
        if (!writeFrameEvent([&]() noexcept {
                return WriteStageHazardUpdate(writer, frameNumber, hazardFlags);
            }))
        {
            return false;
        }
    }

    track.hasRecordedAnyFrame = true;
    if (isCountdown) { ++track.countdownCount; }
    else { ++track.frameNumber; }
    return true;
}

bool RecordPauseFrame(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant,
    FrameTrackState& track) noexcept
{
    if (writer.Failed()) { return false; }
    if (track.frameNumber <= 0) { return true; }

    const std::int32_t lastOngoingFrame = track.frameNumber - 1;
    const std::uint8_t pausingPort = ReadPausingPort(rdram, variant).value_or(0u);
    for (int port = 0; port < 4; ++port)
    {
        const ControllerInput raw =
            ReadControllerDevice(rdram, variant, port).value_or(ControllerInput{});
        if (!WritePauseFrame(writer, lastOngoingFrame, track.pauseIndex,
                             static_cast<std::uint8_t>(port), raw, pausingPort))
        {
            return false;
        }
    }
    ++track.pauseIndex;
    return true;
}

bool ApplyCountdownRenumbering(
    RmgrWriter& writer, std::span<const CountdownFrameRef> refs,
    std::int32_t countdownCount) noexcept
{
    if (writer.Failed() || countdownCount < 0)
    {
        writer.MarkFailed();
        return false;
    }
    for (const CountdownFrameRef& ref : refs)
    {
        if (!writer.PatchS32At(ref.byteOffset, ref.provisionalFrame - countdownCount))
        {
            return false;
        }
    }
    return true;
}

bool ApplyCountdownRenumbering(
    EventBuffer::DetachedBuffer& buffer, std::span<const CountdownFrameRef> refs,
    std::int32_t countdownCount) noexcept
{
    if (buffer.failed || countdownCount < 0)
    {
        buffer.failed = true;
        return false;
    }
    for (const CountdownFrameRef& ref : refs)
    {
        if (!buffer.PatchS32At(ref.byteOffset, ref.provisionalFrame - countdownCount))
        {
            return false;
        }
    }
    return true;
}
} // namespace rmgk::replay::smash64
