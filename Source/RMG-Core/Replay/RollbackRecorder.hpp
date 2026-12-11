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

#include "Replay/PendingMatchQueue.hpp"
#include "Replay/RdramView.hpp"
#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/Smash64Recorder.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace rmgk::replay::smash64
{
inline constexpr std::size_t kMaxRollbackCheckpoints = 64u;

// Wraps Smash64Recorder with a 64-entry checkpoint ring and a lazily allocated
// PendingMatchQueue. Offline sessions stay on StepFrame() with zero pending-queue memory;
// BeginRollbackMode() allocates the 3 slots and spare slabs up front so OnRollbackFrame()
// and OnRollbackLoad() stay allocation-free (besides slab growth past 1 slab and warnings).
//
// Deliberate deviation from the prototype: PendingRemixSettings (~16 KiB) is not copied into
// the checkpoint ring, so rolling back across a second 0x16 screen switch detects a
// generation mismatch and falls back to captureSource=1 live reads.
class RollbackRecorder
{
  public:
    explicit RollbackRecorder(std::size_t countdownRefCapacity = kMaxCountdownFrameRefs)
        : recorder_(countdownRefCapacity)
        , pendingQueue_(countdownRefCapacity) {}
    RollbackRecorder(const RollbackRecorder&) = delete;
    RollbackRecorder& operator=(const RollbackRecorder&) = delete;
    RollbackRecorder(RollbackRecorder&&) = delete;
    RollbackRecorder& operator=(RollbackRecorder&&) = delete;

    void StartSession(
        SessionConfig config,
        MetadataProvider metadataProvider,
        MatchSink matchSink,
        WarningCallback warn = {}) noexcept;
    void BeginRollbackMode() noexcept;
    void StepFrame(const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;
    void OnRollbackFrame(
        int gekkoFrame, const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;
    void OnRollbackLoad(int loadFrame, const RdramView& rdram) noexcept;
    void OnRollbackConfirmed(int confirmedFrame) noexcept;
    void OnRollbackSessionReset() noexcept;
    void StopSession(const RdramView& rdram) noexcept;

    Smash64Recorder::Phase CurrentPhase() const noexcept { return this->recorder_.CurrentPhase(); }
    bool IsRollbackModeActive() const noexcept { return this->pendingQueue_.IsInitialized(); }
    std::uint64_t MissingCheckpointCount() const noexcept { return this->missingCheckpointCount_; }

  private:
    static constexpr std::size_t kWarnDedupCapacity = 32u;

    struct Checkpoint
    {
        int gekkoFrame = -1;
        Smash64Recorder::State state;
        std::size_t writerBytes = 0;
        std::size_t countdownRefCount = 0;
        bool hasActiveRecording = false;
        int openedGekkoFrame = -1;
    };

    struct WarnDedupEntry
    {
        int gekkoFrame = -1;
        std::uint64_t msgHash = 0;
    };

    Checkpoint& RingAt(std::size_t logicalIdx) noexcept
    {
        return this->ring_[(this->ringHead_ + logicalIdx) % kMaxRollbackCheckpoints];
    }
    void ClearRing() noexcept { this->ringHead_ = 0; this->ringCount_ = 0; }
    void ClearWarnDedup() noexcept
    {
        this->warnDedup_.fill(WarnDedupEntry{});
        this->warnDedupNext_ = 0;
    }
    bool ShouldEmitRollbackWarning(int gekkoFrame, std::string_view message) noexcept;
    void EmitDirectWarning(std::string_view message) noexcept;
    void HandleMissingCheckpoint(int loadFrame, const RdramView& rdram, const char* reason) noexcept;

    Smash64Recorder recorder_;
    PendingMatchQueue pendingQueue_;
    WarningCallback userWarn_;
    std::array<Checkpoint, kMaxRollbackCheckpoints> ring_{};
    std::size_t ringHead_ = 0;
    std::size_t ringCount_ = 0;
    int activeOpenedGekkoFrame_ = -1;

    bool inRollbackFrame_ = false;
    bool warnedLazyRollbackInit_ = false;
    int currentRollbackFrame_ = -1;
    std::array<WarnDedupEntry, kWarnDedupCapacity> warnDedup_{};
    std::size_t warnDedupNext_ = 0;
    std::uint64_t missingCheckpointCount_ = 0;
};
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_ROLLBACKRECORDER_HPP
