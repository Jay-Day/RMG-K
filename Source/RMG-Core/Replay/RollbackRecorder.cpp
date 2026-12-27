#include "Replay/RollbackRecorder.hpp"

#include "rmgk_gekko_limits.hpp"

#include <cstdio>
#include <utility>

namespace rmgk::replay::smash64
{
static_assert(
    kMaxRollbackCheckpoints >= static_cast<std::size_t>(kGekkoMaxPredictionWindow) + 16u,
    "kMaxRollbackCheckpoints must comfortably exceed GekkoNet's maximum prediction window");

namespace
{
std::uint64_t HashWarningMessage(std::string_view message) noexcept
{
    std::uint64_t h = 14695981039346656037ull;
    for (unsigned char c : message)
    {
        h ^= static_cast<std::uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}
} // namespace

bool RollbackRecorder::ShouldEmitRollbackWarning(int gekkoFrame, std::string_view message) noexcept
{
    const std::uint64_t hash = HashWarningMessage(message);
    for (const WarnDedupEntry& entry : this->warnDedup_)
    {
        if (entry.gekkoFrame == gekkoFrame && entry.msgHash == hash) { return false; }
    }
    this->warnDedup_[this->warnDedupNext_] = {gekkoFrame, hash};
    this->warnDedupNext_ = (this->warnDedupNext_ + 1u) % kWarnDedupCapacity;
    return true;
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
    this->ClearWarnDedup();
    this->pendingQueue_.Release();
    this->activeOpenedGekkoFrame_ = -1;
    this->inRollbackFrame_ = false;
    this->warnedLazyRollbackInit_ = false;
    this->currentRollbackFrame_ = -1;
    this->missingCheckpointCount_ = 0;
    this->userWarn_ = std::move(warn);

    WarningCallback filteredWarn;
    if (this->userWarn_)
    {
        // Deduplicate by (gekkoFrame, message hash) so rollback re-simulation does not spam
        // the same warning twice while still surfacing distinct warnings in a corrected timeline.
        filteredWarn = [this](std::string_view msg) {
            if (this->inRollbackFrame_ &&
                !this->ShouldEmitRollbackWarning(this->currentRollbackFrame_, msg))
            {
                return;
            }
            this->EmitDirectWarning(msg);
        };
    }

    this->recorder_.StartSession(
        std::move(config), std::move(metadataProvider),
        std::move(matchSink), std::move(filteredWarn));
}

void RollbackRecorder::BeginRollbackMode() noexcept
{
    if (this->recorder_.CurrentPhase() == Smash64Recorder::Phase::Idle) { return; }
    this->warnedLazyRollbackInit_ = false;
    this->pendingQueue_.Initialize();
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
    if (!this->pendingQueue_.IsInitialized())
    {
        // Callers should invoke BeginRollbackMode() before rollback frames so spare slabs
        // are not allocated on the emulation thread; warn once if this fallback is ever hit.
        if (!this->warnedLazyRollbackInit_)
        {
            this->warnedLazyRollbackInit_ = true;
            this->EmitDirectWarning(
                "Replay: BeginRollbackMode() was not called before rollback frame; "
                "allocating rollback buffers lazily");
        }
        this->pendingQueue_.Initialize();
    }

    const bool wasRecording = this->recorder_.HasActiveRecording();
    struct AcquireCtx
    {
        RollbackRecorder* self = nullptr;
        bool acquired = false;
    };
    AcquireCtx ctx{this, false};
    const Smash64Recorder::DeferredSlotAcquirer acquirer{
        &ctx,
        [](void* rawCtx,
           Smash64Recorder::PendingFinalizedMatch*& pendingOut,
           CountdownRefList*& pendingRefsOut,
           std::vector<std::unique_ptr<EventBuffer::Slab>>*& spareSlabsOut) noexcept {
            auto* c = static_cast<AcquireCtx*>(rawCtx);
            RollbackRecorder* self = c->self;
            if (!self->pendingQueue_.AcquireSlot(pendingOut, pendingRefsOut, spareSlabsOut))
            {
                constexpr std::string_view kOverflowMsg =
                    "Replay: rollback pending-match queue full; dropping newest unconfirmed match";
                if (self->ShouldEmitRollbackWarning(self->currentRollbackFrame_, kOverflowMsg))
                {
                    self->EmitDirectWarning(kOverflowMsg);
                }
                return;
            }
            c->acquired = true;
        },
    };

    this->inRollbackFrame_ = true;
    this->currentRollbackFrame_ = gekkoFrame;

    const bool finalized =
        this->recorder_.StepFrameDeferred(rdram, nowEpochMillis, acquirer);

    this->inRollbackFrame_ = false;

    if (finalized && ctx.acquired)
    {
        this->pendingQueue_.CommitAcquired(
            wasRecording ? this->activeOpenedGekkoFrame_ : gekkoFrame, gekkoFrame);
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
    this->pendingQueue_.DiscardAfter(loadFrame);
    this->ClearRing();
    this->activeOpenedGekkoFrame_ = -1;
    this->recorder_.InvalidateCurrentMatch(rdram);
}

void RollbackRecorder::OnRollbackLoad(int loadFrame, const RdramView& rdram) noexcept
{
    if (this->recorder_.CurrentPhase() == Smash64Recorder::Phase::Idle) { return; }

    if (this->ringCount_ == 0u)
    {
        if (this->recorder_.HasActiveRecording() || this->pendingQueue_.HasFinalizedAfter(loadFrame))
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

    this->pendingQueue_.RewindAfter(loadFrame, this->recorder_, this->activeOpenedGekkoFrame_);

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
    this->pendingQueue_.DeliverConfirmed(confirmedFrame, this->recorder_);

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

void RollbackRecorder::OnStateLoaded(const RdramView& rdram) noexcept
{
    if (this->recorder_.CurrentPhase() == Smash64Recorder::Phase::Idle) { return; }

    // Matches that ended before the load are complete; checkpoints of the old timeline aren't
    // usable after it.
    const bool rollback = this->IsRollbackModeActive();
    this->OnRollbackSessionReset();
    this->recorder_.InvalidateCurrentMatch(rdram);

    // The next frame must not read as a switch from the old timeline's screen, or a match that
    // was already running would get a scene seed from the middle of it.
    Smash64Recorder::State state = this->recorder_.SnapshotState();
    state.prevScreen = -1;
    this->recorder_.RestoreStateOnly(state);

    if (rollback) { this->BeginRollbackMode(); }
}

void RollbackRecorder::OnRollbackSessionReset() noexcept
{
    // Deliver all unconfirmed pending matches as-is in finalize (A-then-B) order without
    // refilling spare slabs (callers starting another rollback session call BeginRollbackMode).
    this->pendingQueue_.DeliverAll(this->recorder_, false);
    this->ClearRing();
    this->ClearWarnDedup();
    this->warnedLazyRollbackInit_ = false;
    this->activeOpenedGekkoFrame_ = -1;
}

void RollbackRecorder::StopSession(const RdramView& rdram) noexcept
{
    this->OnRollbackSessionReset();
    this->pendingQueue_.Release();
    this->recorder_.StopSession(rdram);
    this->userWarn_ = {};
}
} // namespace rmgk::replay::smash64
