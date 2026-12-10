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

#include "Replay/EventBuffer.hpp"
#include "Replay/RdramView.hpp"
#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/Smash64Recorder.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace rmgk::replay::smash64
{
inline constexpr std::size_t kMaxRollbackCheckpoints = 64u;
// Fixed queue of unconfirmed speculatively finalized matches. A Smash Remix Salty Runback
// restarts without reloading the VS scene, so match B can open and finalize before match A
// is confirmed within the 10-frame prediction window; the real bound is countdown/match
// duration vs the prediction window, comfortably covered by 3 pending slots plus the active
// match. Pre-allocated at StartSession (~2.36 MiB total: 4x355 KiB refs + 4x256 KiB slabs).
inline constexpr std::size_t kMaxPendingFinalizedMatches = 3u;

// Wraps Smash64Recorder with a fixed 64-entry checkpoint ring and a 3-slot unrenumbered
// speculatively finalized match queue so GekkoNet rewinds truncate cleanly and never flush
// speculative matches before confirmation. Zero heap allocation on OnRollbackFrame (including
// Salty Runback reopen via pre-reserved spare slabs) and OnRollbackLoad (besides amortized
// 256 KiB slab growth past 1 slab and warning callbacks).
//
// Deliberate deviation from the prototype: PendingRemixSettings (~16 KiB) is not copied into
// the 64-entry checkpoint ring, so rolling back across a second 0x16 screen switch (leaving
// and re-entering 0x16 within the 10-frame window, unrealistic in normal play) detects a
// generation mismatch and falls back to captureSource=1 live reads.
class RollbackRecorder
{
  public:
    explicit RollbackRecorder(std::size_t countdownRefCapacity = kMaxCountdownFrameRefs)
        : recorder_(countdownRefCapacity)
        , pendingSlots_{
              PendingSlot(countdownRefCapacity),
              PendingSlot(countdownRefCapacity),
              PendingSlot(countdownRefCapacity),
          } {}
    RollbackRecorder(const RollbackRecorder&) = delete;
    RollbackRecorder& operator=(const RollbackRecorder&) = delete;
    RollbackRecorder(RollbackRecorder&&) = delete;
    RollbackRecorder& operator=(RollbackRecorder&&) = delete;

    void StartSession(
        SessionConfig config,
        MetadataProvider metadataProvider,
        MatchSink matchSink,
        WarningCallback warn = {}) noexcept;

    // Non-rollback pass-through used by ReplaySession for offline/Kaillera sessions
    // (no checkpoints saved; matches finalize immediately).
    void StepFrame(const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;

    // Advances one canonical rollback-timeline frame and checkpoints post-frame state
    // (aligned with GekkoNet's post-frame SaveEvent(gekkoFrame)).
    void OnRollbackFrame(
        int gekkoFrame, const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;

    // Rewinds recorder state, event buffer, and any speculatively finalized matches to the
    // checkpoint saved after loadFrame; invalidates the current match on missing checkpoint.
    void OnRollbackLoad(int loadFrame, const RdramView& rdram) noexcept;

    // Renumbers and delivers speculatively finalized matches with frame <= confirmedFrame
    // in finalize order, and prunes checkpoints strictly older than confirmedFrame (retaining
    // confirmedFrame itself because GekkoNet loads sync_frame = min - 1).
    void OnRollbackConfirmed(int confirmedFrame) noexcept;

    // Delivers all unconfirmed pending matches as-is in finalize (A-then-B) order and resets
    // rollback history on session boundary, matching the prototype.
    void OnRollbackSessionReset() noexcept;

    // Delivers all unconfirmed pending matches as-is in finalize order, aborts any active
    // match, clears session callbacks, and returns to Idle.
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

    struct PendingSlot
    {
        explicit PendingSlot(std::size_t cap) : countdownRefs(cap) {}
        int openedGekkoFrame = -1;
        int finalizedGekkoFrame = -1;
        Smash64Recorder::PendingFinalizedMatch match{};
        CountdownRefList countdownRefs;
        std::vector<std::unique_ptr<EventBuffer::Slab>> spareSlabs;
    };

    Checkpoint& RingAt(std::size_t logicalIdx) noexcept
    {
        return this->ring_[(this->ringHead_ + logicalIdx) % kMaxRollbackCheckpoints];
    }
    PendingSlot& PendingAt(std::size_t logicalIdx) noexcept
    {
        return this->pendingSlots_[(this->pendingHead_ + logicalIdx) % kMaxPendingFinalizedMatches];
    }
    void ClearRing() noexcept { this->ringHead_ = 0; this->ringCount_ = 0; }
    static void RecycleOneSlab(PendingSlot& slot) noexcept;
    static void EnsureSpareSlab(PendingSlot& slot) noexcept;
    void ResetPendingSlots(bool reserveSpares) noexcept;
    void EmitDirectWarning(std::string_view message) noexcept;
    void HandleMissingCheckpoint(int loadFrame, const RdramView& rdram, const char* reason) noexcept;

    Smash64Recorder recorder_;
    WarningCallback userWarn_;
    std::array<Checkpoint, kMaxRollbackCheckpoints> ring_{};
    std::size_t ringHead_ = 0;
    std::size_t ringCount_ = 0;
    int activeOpenedGekkoFrame_ = -1;

    std::array<PendingSlot, kMaxPendingFinalizedMatches> pendingSlots_;
    std::size_t pendingHead_ = 0;
    std::size_t pendingCount_ = 0;

    bool inRollbackFrame_ = false;
    int currentRollbackFrame_ = -1;
    bool warnedThisRollbackFrame_ = false;
    int lastWarnedGekkoFrame_ = -1;
    std::uint64_t missingCheckpointCount_ = 0;
};
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_ROLLBACKRECORDER_HPP
