/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_ROLLBACKRECORDER_HPP
#define CORE_REPLAY_ROLLBACKRECORDER_HPP

#include "Replay/RdramView.hpp"
#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/Smash64Recorder.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace rmgk::replay::smash64
{
inline constexpr std::size_t kMaxRollbackCheckpoints = 64u;

// Wraps Smash64Recorder with a fixed 64-entry checkpoint ring and at-most-one unrenumbered
// speculatively finalized match slot so GekkoNet rewinds truncate cleanly and never flush
// speculative matches before confirmation. Zero heap allocation on OnRollbackFrame and
// OnRollbackLoad (besides amortized 256 KiB EventBuffer slab growth and warning callbacks).
class RollbackRecorder
{
  public:
    explicit RollbackRecorder(std::size_t countdownRefCapacity = kMaxCountdownFrameRefs)
        : recorder_(countdownRefCapacity), pendingCountdownRefs_(countdownRefCapacity) {}
    RollbackRecorder(const RollbackRecorder&) = delete;
    RollbackRecorder& operator=(const RollbackRecorder&) = delete;
    RollbackRecorder(RollbackRecorder&&) = delete;
    RollbackRecorder& operator=(RollbackRecorder&&) = delete;

    void StartSession(
        SessionConfig config,
        MetadataProvider metadataProvider,
        MatchSink matchSink,
        WarningCallback warn = {}) noexcept;

    // Non-rollback pass-through (no checkpoints saved; matches finalize immediately).
    void StepFrame(const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;

    // Advances one canonical rollback-timeline frame and checkpoints post-frame state
    // (aligned with GekkoNet's post-frame SaveEvent(gekkoFrame)).
    void OnRollbackFrame(
        int gekkoFrame, const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;

    // Rewinds recorder state, event buffer, and any speculatively finalized match to the
    // checkpoint saved after loadFrame; invalidates the current match on missing checkpoint.
    void OnRollbackLoad(int loadFrame, const RdramView& rdram) noexcept;

    // Renumbers and delivers any speculatively finalized match with frame <= confirmedFrame,
    // and prunes checkpoints strictly older than confirmedFrame (retaining confirmedFrame
    // itself because GekkoNet loads sync_frame = min - 1, which can equal confirmedFrame).
    void OnRollbackConfirmed(int confirmedFrame) noexcept;

    // Flushes any pending finalized match and resets rollback history on session boundary.
    void OnRollbackSessionReset() noexcept;

    // Flushes any pending finalized match, aborts any active match, and returns to Idle.
    void StopSession(const RdramView& rdram) noexcept;

    Smash64Recorder::Phase CurrentPhase() const noexcept { return this->recorder_.CurrentPhase(); }
    std::uint64_t MissingCheckpointCount() const noexcept { return this->missingCheckpointCount_; }

  private:
    struct Checkpoint
    {
        int gekkoFrame = -1;
        Smash64Recorder::State state;
        std::size_t writerBytes = 0;
        std::size_t countdownRefCount = 0;
        bool hasActiveRecording = false;
        int openedGekkoFrame = -1;
    };

    Checkpoint& RingAt(std::size_t logicalIdx) noexcept
    {
        return this->ring_[(this->ringHead_ + logicalIdx) % kMaxRollbackCheckpoints];
    }
    void ClearRing() noexcept { this->ringHead_ = 0; this->ringCount_ = 0; }
    void ClearPendingSlot() noexcept;
    void HandleMissingCheckpoint(int loadFrame, const RdramView& rdram, const char* reason) noexcept;

    Smash64Recorder recorder_;
    std::array<Checkpoint, kMaxRollbackCheckpoints> ring_{};
    std::size_t ringHead_ = 0;
    std::size_t ringCount_ = 0;
    int activeOpenedGekkoFrame_ = -1;

    // At most one speculatively finalized match can exist within the 10-frame prediction
    // window because a VS scene load takes far longer than 10 frames.
    bool hasPendingFinalized_ = false;
    int pendingOpenedGekkoFrame_ = -1;
    int pendingFinalizedGekkoFrame_ = -1;
    Smash64Recorder::PendingFinalizedMatch pendingFinalized_{};
    CountdownRefList pendingCountdownRefs_;

    std::uint64_t missingCheckpointCount_ = 0;
};
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_ROLLBACKRECORDER_HPP
