/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/RollbackRecorder.hpp"

#include "rmgk_gekko.hpp"

#include <cassert>
#include <cstdio>
#include <utility>

namespace rmgk::replay::smash64
{
static_assert(
    kMaxRollbackCheckpoints >= static_cast<std::size_t>(kGekkoMaxPredictionWindow) + 16u,
    "kMaxRollbackCheckpoints must comfortably exceed GekkoNet's maximum prediction window");

void RollbackRecorder::ClearPendingSlot() noexcept
{
    this->hasPendingFinalized_ = false;
    this->pendingOpenedGekkoFrame_ = -1;
    this->pendingFinalizedGekkoFrame_ = -1;
    this->pendingFinalized_ = {};
    this->pendingCountdownRefs_.Clear();
}

void RollbackRecorder::StartSession(
    SessionConfig config, MetadataProvider metadataProvider,
    MatchSink matchSink, WarningCallback warn) noexcept
{
    this->ClearRing();
    this->ClearPendingSlot();
    this->activeOpenedGekkoFrame_ = -1;
    this->missingCheckpointCount_ = 0;
    this->recorder_.StartSession(
        std::move(config), std::move(metadataProvider),
        std::move(matchSink), std::move(warn));
}

void RollbackRecorder::StepFrame(const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept
{
    this->recorder_.StepFrame(rdram, nowEpochMillis);
}

void RollbackRecorder::OnRollbackFrame(
    int gekkoFrame, const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept
{
    if (this->recorder_.CurrentPhase() == Smash64Recorder::Phase::Idle || gekkoFrame < 0)
    {
        return;
    }

    const bool wasRecording = this->recorder_.HasActiveRecording();
    if (this->hasPendingFinalized_)
    {
        (void)this->recorder_.StepFrameDeferred(rdram, nowEpochMillis, nullptr, nullptr);
        if (wasRecording && !this->recorder_.HasActiveRecording() &&
            this->recorder_.CurrentPhase() == Smash64Recorder::Phase::WaitingForMatch)
        {
            assert(false && "Second match finalized while a speculative match was still pending");
            this->recorder_.EmitWarning(
                "Replay: second match finalized before prior rollback match confirmed; dropping it");
            this->activeOpenedGekkoFrame_ = -1;
        }
    }
    else
    {
        const bool finalized = this->recorder_.StepFrameDeferred(
            rdram, nowEpochMillis, &this->pendingFinalized_, &this->pendingCountdownRefs_);
        if (finalized)
        {
            this->hasPendingFinalized_ = true;
            this->pendingOpenedGekkoFrame_ =
                wasRecording ? this->activeOpenedGekkoFrame_ : gekkoFrame;
            this->pendingFinalizedGekkoFrame_ = gekkoFrame;
            this->activeOpenedGekkoFrame_ = -1;
        }
    }

    const bool nowRecording = this->recorder_.HasActiveRecording();
    if (!wasRecording && nowRecording) { this->activeOpenedGekkoFrame_ = gekkoFrame; }
    else if (!nowRecording) { this->activeOpenedGekkoFrame_ = -1; }

    // Drop any tail checkpoints >= gekkoFrame before appending post-frame checkpoint.
    while (this->ringCount_ > 0u && this->RingAt(this->ringCount_ - 1u).gekkoFrame >= gekkoFrame)
    {
        --this->ringCount_;
    }
    if (this->ringCount_ == kMaxRollbackCheckpoints)
    {
        this->ringHead_ = (this->ringHead_ + 1u) % kMaxRollbackCheckpoints;
        --this->ringCount_;
    }
    Checkpoint& slot = this->RingAt(this->ringCount_++);
    slot.gekkoFrame = gekkoFrame;
    slot.state = this->recorder_.SnapshotState();
    slot.writerBytes = this->recorder_.WriterBytes();
    slot.countdownRefCount = this->recorder_.CountdownRefCount();
    slot.hasActiveRecording = nowRecording;
    slot.openedGekkoFrame = this->activeOpenedGekkoFrame_;
}

void RollbackRecorder::HandleMissingCheckpoint(
    int loadFrame, const RdramView& rdram, const char* reason) noexcept
{
    ++this->missingCheckpointCount_;
    char buf[160];
    std::snprintf(buf, sizeof(buf),
        "Replay: rollback load frame %d %s; discarding active recording to avoid corrupted frames",
        loadFrame, reason);
    this->recorder_.EmitWarning(buf);
    if (this->hasPendingFinalized_ && this->pendingFinalizedGekkoFrame_ > loadFrame)
    {
        this->ClearPendingSlot();
    }
    this->ClearRing();
    this->activeOpenedGekkoFrame_ = -1;
    this->recorder_.InvalidateCurrentMatch(rdram);
}

void RollbackRecorder::OnRollbackLoad(int loadFrame, const RdramView& rdram) noexcept
{
    if (this->recorder_.CurrentPhase() == Smash64Recorder::Phase::Idle) { return; }

    if (this->ringCount_ == 0u)
    {
        const bool hasSpecFinalized =
            this->hasPendingFinalized_ && this->pendingFinalizedGekkoFrame_ > loadFrame;
        if (this->recorder_.HasActiveRecording() || hasSpecFinalized)
        {
            this->HandleMissingCheckpoint(loadFrame, rdram, "has no checkpoint history");
        }
        return;
    }

    std::size_t matchIdx = this->ringCount_;
    for (std::size_t i = 0; i < this->ringCount_; ++i)
    {
        if (this->RingAt(i).gekkoFrame == loadFrame)
        {
            matchIdx = i;
            break;
        }
    }
    if (matchIdx == this->ringCount_)
    {
        this->HandleMissingCheckpoint(loadFrame, rdram, "has no checkpoint");
        return;
    }

    const Checkpoint cp = this->RingAt(matchIdx);

    if (this->recorder_.HasActiveRecording() && this->activeOpenedGekkoFrame_ > loadFrame)
    {
        this->recorder_.DiscardActiveRecording();
        this->activeOpenedGekkoFrame_ = -1;
    }

    if (this->hasPendingFinalized_ && this->pendingFinalizedGekkoFrame_ > loadFrame)
    {
        if (this->pendingOpenedGekkoFrame_ > loadFrame)
        {
            this->ClearPendingSlot();
        }
        else
        {
            const int restoredOpenFrame = this->pendingOpenedGekkoFrame_;
            Smash64Recorder::PendingFinalizedMatch restored = std::move(this->pendingFinalized_);
            this->hasPendingFinalized_ = false;
            this->pendingOpenedGekkoFrame_ = -1;
            this->pendingFinalizedGekkoFrame_ = -1;
            this->recorder_.RestoreSpeculativeMatch(
                std::move(restored), this->pendingCountdownRefs_);
            this->activeOpenedGekkoFrame_ = restoredOpenFrame;
        }
    }

    if (cp.hasActiveRecording)
    {
        if (!this->recorder_.HasActiveRecording() ||
            !this->recorder_.RestoreCheckpoint(cp.state, cp.writerBytes, cp.countdownRefCount))
        {
            this->HandleMissingCheckpoint(loadFrame, rdram, "checkpoint buffer mismatch");
            return;
        }
        this->activeOpenedGekkoFrame_ = cp.openedGekkoFrame;
    }
    else
    {
        if (this->recorder_.HasActiveRecording())
        {
            this->recorder_.DiscardActiveRecording();
        }
        this->recorder_.RestoreStateOnly(cp.state);
        this->activeOpenedGekkoFrame_ = -1;
    }

    // Keep loadFrame's checkpoint itself so a deeper rollback can reload it again.
    this->ringCount_ = matchIdx + 1u;
}

void RollbackRecorder::OnRollbackConfirmed(int confirmedFrame) noexcept
{
    if (confirmedFrame < 0) { return; }

    if (this->hasPendingFinalized_ && this->pendingFinalizedGekkoFrame_ <= confirmedFrame)
    {
        Smash64Recorder::PendingFinalizedMatch confirmed = std::move(this->pendingFinalized_);
        this->hasPendingFinalized_ = false;
        this->pendingOpenedGekkoFrame_ = -1;
        this->pendingFinalizedGekkoFrame_ = -1;
        this->recorder_.DeliverConfirmedMatch(std::move(confirmed), this->pendingCountdownRefs_);
    }

    // Keep confirmedFrame itself (or the newest entry if all are older): GekkoNet loads
    // sync_frame = min - 1, which can equal confirmedFrame.
    if (this->ringCount_ > 1u)
    {
        std::size_t drop = 0;
        while (drop + 1u < this->ringCount_ && this->RingAt(drop).gekkoFrame < confirmedFrame)
        {
            ++drop;
        }
        this->ringHead_ = (this->ringHead_ + drop) % kMaxRollbackCheckpoints;
        this->ringCount_ -= drop;
    }
}

void RollbackRecorder::OnRollbackSessionReset() noexcept
{
    if (this->hasPendingFinalized_)
    {
        Smash64Recorder::PendingFinalizedMatch flushed = std::move(this->pendingFinalized_);
        this->hasPendingFinalized_ = false;
        this->pendingOpenedGekkoFrame_ = -1;
        this->pendingFinalizedGekkoFrame_ = -1;
        this->recorder_.DeliverConfirmedMatch(std::move(flushed), this->pendingCountdownRefs_);
    }
    this->ClearRing();
    this->activeOpenedGekkoFrame_ = -1;
}

void RollbackRecorder::StopSession(const RdramView& rdram) noexcept
{
    this->OnRollbackSessionReset();
    this->recorder_.StopSession(rdram);
}
} // namespace rmgk::replay::smash64
