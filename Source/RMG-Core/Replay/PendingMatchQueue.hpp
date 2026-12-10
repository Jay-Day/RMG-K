/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_PENDINGMATCHQUEUE_HPP
#define CORE_REPLAY_PENDINGMATCHQUEUE_HPP

#include "Replay/EventBuffer.hpp"
#include "Replay/Smash64FrameSampler.hpp"
#include "Replay/Smash64Recorder.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace rmgk::replay::smash64
{
// Fixed queue of unconfirmed speculatively finalized matches. A Smash Remix Salty Runback
// restarts without reloading the VS scene, so match B can open and finalize before match A
// is confirmed within the 10-frame prediction window; the real bound is countdown/match
// duration vs the prediction window, comfortably covered by 3 pending slots plus the active
// match. Allocated lazily on Initialize() (~1.81 MiB for 3 ref lists + 3 spare slabs) so
// offline/Kaillera sessions never pay for rollback buffers.
inline constexpr std::size_t kMaxPendingFinalizedMatches = 3u;

class PendingMatchQueue
{
  public:
    explicit PendingMatchQueue(std::size_t countdownRefCapacity = kMaxCountdownFrameRefs) noexcept
        : countdownRefCapacity_(countdownRefCapacity) {}
    PendingMatchQueue(const PendingMatchQueue&) = delete;
    PendingMatchQueue& operator=(const PendingMatchQueue&) = delete;
    PendingMatchQueue(PendingMatchQueue&&) = delete;
    PendingMatchQueue& operator=(PendingMatchQueue&&) = delete;

    // Allocates the fixed slot ring and pre-reserves one 256 KiB spare slab per idle slot.
    // Idempotent; call when entering rollback mode so hot frames never allocate.
    void Initialize() noexcept;

    // Releases all slot storage and spare slabs (e.g., on StopSession).
    void Release() noexcept;

    bool IsInitialized() const noexcept { return this->slots_[0] != nullptr; }
    std::size_t Count() const noexcept { return this->count_; }
    bool HasFinalizedAfter(int loadFrame) const noexcept;

    // Acquires the tail slot for a newly finalized speculative match. Returns false when
    // uninitialized or full so callers preserve the oldest (most likely to confirm) matches
    // and drop the newest (most speculative) match on overflow.
    bool AcquireSlot(
        Smash64Recorder::PendingFinalizedMatch*& pendingOut,
        CountdownRefList*& pendingRefsOut,
        std::vector<std::unique_ptr<EventBuffer::Slab>>*& spareSlabsOut) noexcept;

    // Marks the previously acquired tail slot as occupied with its open/finalize frames.
    void CommitAcquired(int openedGekkoFrame, int finalizedGekkoFrame) noexcept;

    // Discards pending matches finalized strictly after loadFrame, recycling one slab per
    // discarded match back into its slot's spare slab without heap allocation.
    void DiscardAfter(int loadFrame) noexcept;

    // Unwinds pending matches finalized strictly after loadFrame: discards matches that also
    // opened after loadFrame and restores the one that straddles loadFrame back into recorder.
    void RewindAfter(
        int loadFrame, Smash64Recorder& recorder, int& activeOpenedGekkoFrame) noexcept;

    // Delivers pending matches finalized at or before confirmedFrame in finalize (oldest-first)
    // order and refills each delivered slot's spare slab for subsequent rollback frames.
    void DeliverConfirmed(int confirmedFrame, Smash64Recorder& recorder) noexcept;

    // Delivers all pending matches as-is in finalize order. Pass refillSpareSlabs=false on
    // stop/reset paths to avoid allocating 256 KiB slabs right before Release().
    void DeliverAll(Smash64Recorder& recorder, bool refillSpareSlabs) noexcept;

  private:
    struct Slot
    {
        explicit Slot(std::size_t cap) : countdownRefs(cap) {}
        int openedGekkoFrame = -1;
        int finalizedGekkoFrame = -1;
        Smash64Recorder::PendingFinalizedMatch match{};
        CountdownRefList countdownRefs;
        std::vector<std::unique_ptr<EventBuffer::Slab>> spareSlabs;
    };

    Slot& SlotAt(std::size_t logicalIdx) noexcept
    {
        return *this->slots_[(this->head_ + logicalIdx) % kMaxPendingFinalizedMatches];
    }
    const Slot& SlotAt(std::size_t logicalIdx) const noexcept
    {
        return *this->slots_[(this->head_ + logicalIdx) % kMaxPendingFinalizedMatches];
    }

    static void RecycleOneSlab(Slot& slot) noexcept;
    static void EnsureSpareSlab(Slot& slot) noexcept;
    void DeliverFront(Smash64Recorder& recorder, bool refillSpareSlab) noexcept;

    std::size_t countdownRefCapacity_ = kMaxCountdownFrameRefs;
    std::array<std::unique_ptr<Slot>, kMaxPendingFinalizedMatches> slots_{};
    std::size_t head_ = 0;
    std::size_t count_ = 0;
};
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_PENDINGMATCHQUEUE_HPP
