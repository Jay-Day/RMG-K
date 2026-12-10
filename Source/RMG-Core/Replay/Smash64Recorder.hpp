/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_SMASH64RECORDER_HPP
#define CORE_REPLAY_SMASH64RECORDER_HPP

#include "Replay/RdramView.hpp"
#include "Replay/RmgrFormat.hpp"
#include "Replay/RmgrWriter.hpp"
#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/Smash64MatchPrelude.hpp"
#include "Replay/Smash64Memory.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace rmgk::replay::smash64
{
// Per-session immutable configuration supplied at StartSession.
struct SessionConfig
{
    bool enabled = false;
    std::string goodName;
    std::string clientName;
};

// Completed, renumbered match handed to MatchSink on finalize (target path is resolved
// on the background writer thread from recordedAtEpochMillis and playerNames).
struct FinishedMatch
{
    HeaderInfo header;
    std::array<std::array<char, 32>, 4> playerNames{};
    RmgrWriter::DetachedStream events;
};

using MetadataProvider = std::function<MatchOpenMetadataView()>;
using MatchSink = std::function<void(FinishedMatch)>;

// Smash 64 match lifecycle state machine driving .rmgr v6 / smash64 fv5 recording.
// Pure over RdramView: zero m64p, filesystem, or thread calls.
class Smash64Recorder
{
  public:
    enum class Phase : std::uint8_t
    {
        Idle,                // Recording disabled, unrecognized ROM, or session stopped.
        WaitingForMatch,     // Watching for VS battle (screen 0x16) game_status 0 or 1 to open a match.
        Recording,           // Actively buffering one match until end, reset, runback, or abort.
        WaitingForNextMatch, // Current match aborted/invalidated; ignore it until it ends or restarts.
    };

    // All mutable per-session lifecycle and frame-tracking state in one compact copyable POD
    // for whole-struct rollback checkpointing (never copies the ~16 KiB Remix buffers).
    struct State
    {
        Phase phase = Phase::Idle;
        FrameTrackState track;
        std::uint64_t matchOpenedEpochMillis = 0;
        std::array<std::array<char, 32>, 4> matchOpenedPlayerNames{};
        bool prevSaltyRunbackActive = false;
        // Set once a non-countdown status is seen in WaitingForNextMatch, so a later
        // game_status == 0 is known to be a fresh match rather than the invalidated countdown.
        bool invalidatedSawNonCountdown = false;
        int prevScreen = -1;
        std::int32_t prevCallbackSeed = 0;
        std::optional<SceneSnapshot> pendingScene;
    };

    // Unrenumbered speculatively finalized match held in memory until rollback confirmation
    // (zero heap allocation; countdown refs are swapped via a pre-allocated spare CountdownRefList).
    struct PendingFinalizedMatch
    {
        std::uint64_t recordedAtEpochMillis = 0;
        std::array<std::array<char, 32>, 4> playerNames{};
        RmgrWriter::DetachedStream events;
        std::int32_t countdownCount = 0;
    };

    explicit Smash64Recorder(std::size_t countdownRefCapacity = kMaxCountdownFrameRefs)
        : countdownRefs_(countdownRefCapacity) {}
    Smash64Recorder(const Smash64Recorder&) = delete;
    Smash64Recorder& operator=(const Smash64Recorder&) = delete;
    Smash64Recorder(Smash64Recorder&&) = delete;
    Smash64Recorder& operator=(Smash64Recorder&&) = delete;

    // Begins a recording session for one ROM (resets any leftover prior session state).
    // Emits one warning and stays Idle if enabled is true but goodName is unrecognized.
    // metadataProvider must be allocation-free and idempotent when rollback re-simulates
    // across a match open.
    void StartSession(
        SessionConfig config,
        MetadataProvider metadataProvider,
        MatchSink matchSink,
        WarningCallback warn = {}) noexcept;

    // Advances the state machine by one emulated frame. Active recording and match-open
    // frames perform no steady-state heap allocation besides amortized 256 KiB slab growth
    // (one slab is pre-reserved at StartSession and re-reserved right after Detach on
    // match finalize, never on match open; warning callbacks may allocate).
    void StepFrame(const RdramView& rdram, std::uint64_t nowEpochMillis) noexcept;

    // Ends the session, finalizing any in-progress match as Aborted, clearing session
    // callbacks/config, and returning to Idle.
    void StopSession(const RdramView& rdram) noexcept;

    Phase CurrentPhase() const noexcept { return this->state_.phase; }

    // Rollback checkpointing & speculative finalize primitives (all noexcept, zero heap alloc).
    State SnapshotState() const noexcept { return this->state_; }
    std::size_t WriterBytes() const noexcept { return this->writer_.Size(); }
    std::size_t CountdownRefCount() const noexcept { return this->countdownRefs_.Count(); }
    bool HasActiveRecording() const noexcept { return this->state_.phase == Phase::Recording; }

    // Callback invoked only when StepFrameDeferred actually finalizes a match, returning the
    // destination pending slot, spare CountdownRefList, and spare slab vector (zero alloc).
    struct DeferredSlotAcquirer
    {
        void* context = nullptr;
        void (*acquire)(
            void* context,
            PendingFinalizedMatch*& pendingOut,
            CountdownRefList*& pendingRefsOut,
            std::vector<std::unique_ptr<EventBuffer::Slab>>*& spareSlabsOut) noexcept = nullptr;
    };

    // Steps one frame holding any match finalization unrenumbered via slotAcquirer,
    // swapping spareSlabs into the writer so the next match (e.g. Salty Runback) opens with zero
    // heap allocation. Returns true if a match finalized.
    bool StepFrameDeferred(
        const RdramView& rdram, std::uint64_t nowEpochMillis,
        DeferredSlotAcquirer slotAcquirer) noexcept;

    // Restores a prior checkpoint state and truncates writer/countdown buffers; returns false
    // if buffer lengths are smaller than recorded (caller must invalidate).
    bool RestoreCheckpoint(
        const State& state, std::size_t writerBytes, std::size_t countdownRefCount) noexcept;
    void RestoreStateOnly(const State& state) noexcept { this->state_ = state; }
    // Moves writer's empty slabs out into spareSlabsOut before re-attaching pending.events (0 alloc).
    void RestoreSpeculativeMatch(
        PendingFinalizedMatch&& pending, CountdownRefList& pendingRefs,
        std::vector<std::unique_ptr<EventBuffer::Slab>>& spareSlabsOut) noexcept;
    void DiscardActiveRecording() noexcept;
    void InvalidateCurrentMatch(const RdramView& rdram) noexcept;
    void DeliverConfirmedMatch(
        PendingFinalizedMatch&& pending, CountdownRefList& pendingRefs) noexcept;
    void EmitWarning(std::string_view message) noexcept;

  private:
    bool StepFrameImpl(
        const RdramView& rdram, std::uint64_t nowEpochMillis,
        bool deferFinalize, DeferredSlotAcquirer slotAcquirer) noexcept;
    bool FinalizeCurrentMatch(
        MatchEndReason endReason, const std::optional<MatchInfo>& matchInfo,
        const RdramView& rdram, bool reserveNextSlab,
        bool deferFinalize, DeferredSlotAcquirer slotAcquirer) noexcept;
    void DeliverFinishedStream(
        RmgrWriter::DetachedStream&& detached,
        std::uint64_t openedAt,
        const std::array<std::array<char, 32>, 4>& playerNames) noexcept;
    void AbortFailedRecording() noexcept;

    SessionConfig config_;
    MetadataProvider metadataProvider_;
    MatchSink matchSink_;
    WarningCallback warn_;
    RomVariant variant_ = RomVariant::Unknown;
    State state_;
    RmgrWriter writer_;
    CountdownRefList countdownRefs_;
    PendingRemixSettings sceneRemixBuf_;
    PendingRemixSettings fallbackRemixBuf_;
    std::array<ItemObject, kMaxItemObjects> itemScratch_{};
};
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64RECORDER_HPP
