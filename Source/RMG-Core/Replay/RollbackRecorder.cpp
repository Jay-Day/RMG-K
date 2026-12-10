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

#include "rmgk_gekko_limits.hpp"

#include <cstdio>
#include <utility>

namespace rmgk::replay::smash64
{
static_assert(
    kMaxRollbackCheckpoints >= static_cast<std::size_t>(kGekkoMaxPredictionWindow) + 16u,
    "kMaxRollbackCheckpoints must comfortably exceed GekkoNet's maximum prediction window");

void RollbackRecorder::RecycleOneSlab(PendingSlot& slot) noexcept
{
    if (slot.spareSlabs.empty() && !slot.match.events.buffer.slabs.empty())
    {
        slot.spareSlabs.swap(slot.match.events.buffer.slabs);
        if (slot.spareSlabs.size() > 1u) { slot.spareSlabs.resize(1u); }
    }
    slot.openedGekkoFrame = -1;
    slot.finalizedGekkoFrame = -1;
    slot.match = {};
    slot.countdownRefs.Clear();
}

void RollbackRecorder::EnsureSpareSlab(PendingSlot& slot) noexcept
{
    if (!slot.spareSlabs.empty()) { return; }
    try
    {
        slot.spareSlabs.reserve(1u);
        slot.spareSlabs.push_back(std::make_unique_for_overwrite<EventBuffer::Slab>());
    }
    catch (...) {}
}

void RollbackRecorder::ResetPendingSlots(bool reserveSpares) noexcept
{
    for (PendingSlot& slot : this->pendingSlots_)
    {
        RecycleOneSlab(slot);
        if (reserveSpares) { EnsureSpareSlab(slot); }
        else { slot.spareSlabs.clear(); }
    }
    this->pendingHead_ = 0;
    this->pendingCount_ = 0;
}

void RollbackRecorder::EmitDirectWarning(std::string_view message) noexcept
{
    if (!this->userWarn_) { return; }
    try { this->userWarn_(message); }
    catch (...) {}
}

void RollbackRecorder::StartSession(
    SessionConfig config, MetadataProvider metadataProvider,
    MatchSink matchSink, WarningCallback warn) noexcept
{
    this->ClearRing();
    this->activeOpenedGekkoFrame_ = -1;
    this->inRollbackFrame_ = false;
    this->currentRollbackFrame_ = -1;
    this->warnedThisRollbackFrame_ = false;
    this->lastWarnedGekkoFrame_ = -1;
    this->missingCheckpointCount_ = 0;
    this->userWarn_ = std::move(warn);

    const bool enabled = config.enabled;
    WarningCallback filteredWarn;
    if (this->userWarn_)
    {
        // Suppress per-frame warnings re-emitted during rollback re-simulation of a frame
        // that already warned once, while allowing all warnings on the first visit.
        filteredWarn = [this](std::string_view msg) {
            if (this->inRollbackFrame_)
            {
                if (this->currentRollbackFrame_ <= this->lastWarnedGekkoFrame_) { return; }
                this->warnedThisRollbackFrame_ = true;
            }
            this->EmitDirectWarning(msg);
        };
    }

    this->recorder_.StartSession(
        std::move(config), std::move(metadataProvider),
        std::move(matchSink), std::move(filteredWarn));
    const bool active = enabled && (this->recorder_.CurrentPhase() != Smash64Recorder::Phase::Idle);
    this->ResetPendingSlots(active);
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
    struct AcquireCtx
    {
        RollbackRecorder* self = nullptr;
        PendingSlot* acquired = nullptr;
    };
    AcquireCtx ctx{this, nullptr};
    const Smash64Recorder::DeferredSlotAcquirer acquirer{
        &ctx,
        [](void* rawCtx,
           Smash64Recorder::PendingFinalizedMatch*& pendingOut,
           CountdownRefList*& pendingRefsOut,
           std::vector<std::unique_ptr<EventBuffer::Slab>>*& spareSlabsOut) noexcept {
            auto* c = static_cast<AcquireCtx*>(rawCtx);
            RollbackRecorder* self = c->self;
            if (self->pendingCount_ == kMaxPendingFinalizedMatches)
            {
                self->EmitDirectWarning(
                    "Replay: rollback pending-match queue full; dropping oldest unconfirmed match");
                RecycleOneSlab(self->PendingAt(0u));
                self->pendingHead_ = (self->pendingHead_ + 1u) % kMaxPendingFinalizedMatches;
                --self->pendingCount_;
            }
            PendingSlot& slot = self->PendingAt(self->pendingCount_);
            c->acquired = &slot;
            pendingOut = &slot.match;
            pendingRefsOut = &slot.countdownRefs;
            spareSlabsOut = &slot.spareSlabs;
        },
    };

    this->inRollbackFrame_ = true;
    this->currentRollbackFrame_ = gekkoFrame;
    this->warnedThisRollbackFrame_ = false;

    const bool finalized =
        this->recorder_.StepFrameDeferred(rdram, nowEpochMillis, acquirer);

    this->inRollbackFrame_ = false;
    if (this->warnedThisRollbackFrame_) { this->lastWarnedGekkoFrame_ = gekkoFrame; }

    if (finalized && ctx.acquired != nullptr)
    {
        ctx.acquired->openedGekkoFrame = wasRecording ? this->activeOpenedGekkoFrame_ : gekkoFrame;
        ctx.acquired->finalizedGekkoFrame = gekkoFrame;
        ++this->pendingCount_;
        this->activeOpenedGekkoFrame_ = -1;
    }

    const bool nowRecording = this->recorder_.HasActiveRecording();
    if (!wasRecording && nowRecording) { this->activeOpenedGekkoFrame_ = gekkoFrame; }
    else if (!nowRecording) { this->activeOpenedGekkoFrame_ = -1; }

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
    this->EmitDirectWarning(buf);
    while (this->pendingCount_ > 0u &&
           this->PendingAt(this->pendingCount_ - 1u).finalizedGekkoFrame > loadFrame)
    {
        RecycleOneSlab(this->PendingAt(--this->pendingCount_));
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
            this->pendingCount_ > 0u &&
            this->PendingAt(this->pendingCount_ - 1u).finalizedGekkoFrame > loadFrame;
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

    while (this->pendingCount_ > 0u &&
           this->PendingAt(this->pendingCount_ - 1u).finalizedGekkoFrame > loadFrame)
    {
        PendingSlot& slot = this->PendingAt(--this->pendingCount_);
        if (slot.openedGekkoFrame > loadFrame)
        {
            RecycleOneSlab(slot);
        }
        else
        {
            const int restoredOpenFrame = slot.openedGekkoFrame;
            slot.openedGekkoFrame = -1;
            slot.finalizedGekkoFrame = -1;
            this->recorder_.RestoreSpeculativeMatch(
                std::move(slot.match), slot.countdownRefs, slot.spareSlabs);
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

    while (this->pendingCount_ > 0u &&
           this->PendingAt(0u).finalizedGekkoFrame <= confirmedFrame)
    {
        PendingSlot& slot = this->PendingAt(0u);
        slot.openedGekkoFrame = -1;
        slot.finalizedGekkoFrame = -1;
        this->recorder_.DeliverConfirmedMatch(std::move(slot.match), slot.countdownRefs);
        EnsureSpareSlab(slot);
        this->pendingHead_ = (this->pendingHead_ + 1u) % kMaxPendingFinalizedMatches;
        --this->pendingCount_;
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
    // Deliver all unconfirmed pending matches as-is in finalize (A-then-B) order,
    // matching the prototype (Replay.cpp:2306, 2538).
    while (this->pendingCount_ > 0u)
    {
        PendingSlot& slot = this->PendingAt(0u);
        slot.openedGekkoFrame = -1;
        slot.finalizedGekkoFrame = -1;
        this->recorder_.DeliverConfirmedMatch(std::move(slot.match), slot.countdownRefs);
        EnsureSpareSlab(slot);
        this->pendingHead_ = (this->pendingHead_ + 1u) % kMaxPendingFinalizedMatches;
        --this->pendingCount_;
    }
    this->ClearRing();
    this->activeOpenedGekkoFrame_ = -1;
    this->lastWarnedGekkoFrame_ = -1;
}

void RollbackRecorder::StopSession(const RdramView& rdram) noexcept
{
    // Deliver unconfirmed matches as-is in finalize order before stopping, matching prototype.
    this->OnRollbackSessionReset();
    this->ResetPendingSlots(false);
    this->userWarn_ = {};
    this->recorder_.StopSession(rdram);
}
} // namespace rmgk::replay::smash64
