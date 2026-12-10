/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64Recorder.hpp"

#include "Replay/Smash64Format.hpp"
#include "Replay/Smash64RemixMemory.hpp"

#include <utility>

namespace rmgk::replay::smash64
{
void Smash64Recorder::EmitWarning(std::string_view message) noexcept
{
    if (!this->warn_) { return; }
    try { this->warn_(message); }
    catch (...) {}
}

void Smash64Recorder::StartSession(
    SessionConfig config, MetadataProvider metadataProvider,
    MatchSink matchSink, WarningCallback warn) noexcept
{
    this->config_ = std::move(config);
    this->metadataProvider_ = std::move(metadataProvider);
    this->matchSink_ = std::move(matchSink);
    this->warn_ = std::move(warn);
    this->state_ = State{};
    this->writer_.Reset();
    this->countdownRefs_.Clear();
    this->variant_ = ResolveRomVariant(this->config_.goodName);

    if (!this->config_.enabled) { return; }
    if (this->variant_ == RomVariant::Unknown)
    {
        this->EmitWarning("Replay: unrecognized ROM GoodName; recording disabled for this session");
        return;
    }

    (void)this->writer_.ReserveSlabs(1u);
    this->state_.phase = Phase::WaitingForMatch;
}

void Smash64Recorder::StepFrame(const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept
{
    if (this->state_.phase == Phase::Idle) { return; }

    const auto screen = ReadCurrentScreen(rdram, this->variant_);
    if (!screen) { return; }
    const auto rngSeedNow = ReadRngSeed(rdram, this->variant_);

    // Track screen switches on every callback so 0x16 captures run before stage setup.
    if (*screen == kVsBattleScreenId &&
        this->state_.prevScreen != -1 &&
        this->state_.prevScreen != static_cast<int>(kVsBattleScreenId))
    {
        this->state_.pendingScene = CaptureSceneSnapshot(
            rdram, this->variant_, this->state_.prevCallbackSeed, this->sceneRemixBuf_, this->warn_);
    }
    else if (*screen != kVsBattleScreenId)
    {
        this->state_.pendingScene.reset();
    }
    this->state_.prevScreen = static_cast<int>(*screen);
    if (rngSeedNow) { this->state_.prevCallbackSeed = *rngSeedNow; }

    if (*screen != kVsBattleScreenId)
    {
        if (this->state_.phase == Phase::Recording)
        {
            this->FinalizeCurrentMatch(
                MatchEndReason::Aborted, ReadMatchInfo(rdram, this->variant_), rdram, true);
        }
        this->state_.phase = Phase::WaitingForMatch;
        this->state_.invalidatedSawNonCountdown = false;
        return;
    }

    const auto matchInfo = ReadMatchInfo(rdram, this->variant_);
    if (!matchInfo) { return; }

    if (this->state_.phase == Phase::WaitingForNextMatch)
    {
        const bool saltyActive = ReadSaltyRunbackActive(rdram, this->variant_).value_or(false);
        const bool saltyTriggered = saltyActive && !this->state_.prevSaltyRunbackActive;
        this->state_.prevSaltyRunbackActive = saltyActive;

        if (matchInfo->gameStatus == 5u || matchInfo->gameStatus == 6u || matchInfo->gameStatus == 7u)
        {
            this->state_.phase = Phase::WaitingForMatch;
            this->state_.invalidatedSawNonCountdown = false;
            return;
        }
        if (saltyTriggered || (this->state_.invalidatedSawNonCountdown && matchInfo->gameStatus == 0u))
        {
            this->state_.phase = Phase::WaitingForMatch;
            this->state_.invalidatedSawNonCountdown = false;
            if (matchInfo->gameStatus != 0u) { return; }
        }
        else
        {
            if (matchInfo->gameStatus != 0u) { this->state_.invalidatedSawNonCountdown = true; }
            return;
        }
    }

    if (this->state_.phase == Phase::WaitingForMatch)
    {
        if (matchInfo->gameStatus != 0u && matchInfo->gameStatus != 1u) { return; }

        std::array<PortMatchInfo, 4> ports{};
        for (int p = 0; p < 4; ++p)
        {
            ports[static_cast<std::size_t>(p)] =
                ReadPortMatchInfo(rdram, matchInfo->matchInfoPtr, p).value_or(PortMatchInfo{});
        }
        this->writer_.Reset();
        this->countdownRefs_.Clear();
        this->state_.track = FrameTrackState{};

        MatchOpenMetadataView meta{};
        if (this->metadataProvider_)
        {
            try { meta = this->metadataProvider_(); }
            catch (...) {}
        }
        const SceneSnapshot* scenePtr =
            this->state_.pendingScene ? &(*this->state_.pendingScene) : nullptr;
        const bool opened = WriteMatchPrelude(
            this->writer_, rdram, this->variant_, *matchInfo, ports, meta,
            scenePtr, this->sceneRemixBuf_, this->fallbackRemixBuf_, this->warn_);
        if (!opened) { this->writer_.Reset(); this->countdownRefs_.Clear(); return; }
        this->state_.pendingScene.reset(); // one match per 0x16 screen switch

        this->state_.matchOpenedEpochMillis = nowEpochMillis;
        this->state_.phase = Phase::Recording;
        // Re-baseline to current level, not false: a match started by a runback can begin
        // with is_salty_runback already 1, so false would misfire on frame 0 (docs/RMGR_SPEC.md §9).
        this->state_.prevSaltyRunbackActive =
            ReadSaltyRunbackActive(rdram, this->variant_).value_or(false);
    }

    // Phase::Recording. Salty Runback restarts VS directly without leaving screen 0x16 and
    // leaves its flag latched through the replacement match, so detect a 0->1 edge rather than
    // a level; back-to-back runbacks without an intervening drop cannot be separated (§9).
    const bool saltyActive = ReadSaltyRunbackActive(rdram, this->variant_).value_or(false);
    const bool saltyTriggered = saltyActive && !this->state_.prevSaltyRunbackActive;
    this->state_.prevSaltyRunbackActive = saltyActive;

    // End on normal match end (5), pause-menu A+B+R+Z reset (7 with is_reset), or Salty Runback.
    // Status 6 (BossDefeat) and trailing non-reset status 7 (Set) frames are not recorded (§8.5).
    if (matchInfo->gameStatus == 5u || (matchInfo->gameStatus == 7u && matchInfo->matchWasReset) || saltyTriggered)
    {
        const MatchEndReason reason =
            matchInfo->matchWasReset ? MatchEndReason::Aborted : MatchEndReason::Normal;
        this->FinalizeCurrentMatch(reason, matchInfo, rdram, true);
        this->state_.phase = Phase::WaitingForMatch;
        return;
    }

    // Never re-enter countdown recording once gameplay (status 1) has started (!countdownEnded).
    // On first boot, game_status starts at 0 in BSS while scVSBattleStartBattle DMA-loads
    // fighters one port at a time; gate only the first countdown frame on all seated fighters
    // being live, then latch via countdownCount > 0 so a transient drop cannot stall countdown.
    if (matchInfo->gameStatus == 0u && !this->state_.track.countdownEnded)
    {
        if (this->state_.track.countdownCount > 0 ||
            HasAllValidSeatedFighters(rdram, matchInfo->matchInfoPtr))
        {
            if (!RecordGameplayFrame(this->writer_, rdram, this->variant_, *matchInfo, true,
                                     this->state_.track, this->countdownRefs_, this->itemScratch_, this->warn_))
            {
                this->AbortFailedRecording();
                return;
            }
        }
    }
    else if (matchInfo->gameStatus == 1u)
    {
        if (!RecordGameplayFrame(this->writer_, rdram, this->variant_, *matchInfo, false,
                                 this->state_.track, this->countdownRefs_, this->itemScratch_, this->warn_))
        {
            this->AbortFailedRecording();
            return;
        }
    }
    else if (matchInfo->gameStatus == 2u || matchInfo->gameStatus == 3u)
    {
        if (!RecordPauseFrame(this->writer_, rdram, this->variant_, this->state_.track))
        {
            this->AbortFailedRecording();
            return;
        }
    }
}

void Smash64Recorder::StopSession(const RdramView& rdram) noexcept
{
    if (this->state_.phase == Phase::Recording)
    {
        this->FinalizeCurrentMatch(
            MatchEndReason::Aborted, ReadMatchInfo(rdram, this->variant_), rdram, false);
    }
    this->state_ = State{};
    this->variant_ = RomVariant::Unknown;
    this->config_ = SessionConfig{};
    this->metadataProvider_ = {};
    this->matchSink_ = {};
    this->warn_ = {};
    this->writer_.Reset();
    this->countdownRefs_.Clear();
}

void Smash64Recorder::AbortFailedRecording() noexcept
{
    this->writer_.Reset();
    this->countdownRefs_.Clear();
    this->state_.track = FrameTrackState{};
    this->state_.pendingScene.reset();
    this->state_.phase = Phase::WaitingForNextMatch;
    this->state_.invalidatedSawNonCountdown = false;
}

void Smash64Recorder::FinalizeCurrentMatch(
    MatchEndReason endReason, const std::optional<MatchInfo>& matchInfo,
    const RdramView& rdram, bool reserveNextSlab) noexcept
{
    this->state_.pendingScene.reset();

    // Last ongoing frame (>= 0), or -1 if ended/aborted before GO; endReason is
    // 0 (Aborted) or 1 (Normal) (docs/RMGR_SPEC.md §4.3).
    const std::int32_t finalFrame =
        (this->state_.track.frameNumber > 0) ? (this->state_.track.frameNumber - 1) : -1;
    // If matchInfo is invalid at finalize, all ports stay default-unseated so MatchResult
    // writes -1 for all 4 ports (intentionally differs from prototype zeros; unreachable
    // with a live static matchInfo global).
    std::array<PortMatchInfo, 4> ports{};
    if (matchInfo)
    {
        for (int p = 0; p < 4; ++p)
        {
            ports[static_cast<std::size_t>(p)] =
                ReadPortMatchInfo(rdram, matchInfo->matchInfoPtr, p).value_or(PortMatchInfo{});
        }
    }

    const bool ok =
        this->writer_.WriteMatchEnd({finalFrame, endReason}) &&
        WriteMatchResult(this->writer_, ports) &&
        ApplyCountdownRenumbering(
            this->writer_, this->countdownRefs_.Span(), this->state_.track.countdownCount);

    RmgrWriter::DetachedStream detached = this->writer_.Detach();
    const std::uint64_t openedAt = this->state_.matchOpenedEpochMillis;

    this->writer_.Reset();
    this->countdownRefs_.Clear();
    this->state_.track = FrameTrackState{};
    // Detach() emptied the writer's slabs; re-reserve one slab now (on match finalize,
    // off the match-open frame) so the next match opens without heap allocation.
    if (reserveNextSlab) { (void)this->writer_.ReserveSlabs(1u); }

    if (ok && detached.hasMatchEnd && !detached.buffer.failed && this->matchSink_)
    {
        try
        {
            HeaderInfo header;
            header.familyVersion = kSmash64FamilyVersion;
            header.gameFamily = std::string(kSmash64GameFamily);
            header.goodName = this->config_.goodName;
            header.clientName = this->config_.clientName;
            header.recordedAtEpochMillis = openedAt;
            this->matchSink_(FinishedMatch{std::move(header), std::move(detached)});
        }
        catch (...)
        {
            this->EmitWarning("Replay: failed delivering completed match to writer");
        }
    }
}
} // namespace rmgk::replay::smash64
