/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/PendingMatchQueue.hpp"

#include <utility>

namespace rmgk::replay::smash64
{
void PendingMatchQueue::RecycleOneSlab(Slot& slot) noexcept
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

void PendingMatchQueue::EnsureSpareSlab(Slot& slot) noexcept
{
    if (!slot.spareSlabs.empty()) { return; }
    try
    {
        slot.spareSlabs.reserve(1u);
        slot.spareSlabs.push_back(std::make_unique_for_overwrite<EventBuffer::Slab>());
    }
    catch (...) {}
}

void PendingMatchQueue::Initialize() noexcept
{
    if (!this->IsInitialized())
    {
        try
        {
            for (std::size_t i = 0; i < kMaxPendingFinalizedMatches; ++i)
            {
                this->slots_[i] = std::make_unique<Slot>(this->countdownRefCapacity_);
            }
        }
        catch (...)
        {
            this->Release();
            return;
        }
        this->head_ = 0;
        this->count_ = 0;
    }

    for (std::size_t i = this->count_; i < kMaxPendingFinalizedMatches; ++i)
    {
        EnsureSpareSlab(this->SlotAt(i));
    }
}

void PendingMatchQueue::Release() noexcept
{
    for (auto& slot : this->slots_) { slot.reset(); }
    this->head_ = 0;
    this->count_ = 0;
}

bool PendingMatchQueue::HasFinalizedAfter(int loadFrame) const noexcept
{
    return this->count_ > 0u &&
        this->SlotAt(this->count_ - 1u).finalizedGekkoFrame > loadFrame;
}

bool PendingMatchQueue::AcquireSlot(
    Smash64Recorder::PendingFinalizedMatch*& pendingOut,
    CountdownRefList*& pendingRefsOut,
    std::vector<std::unique_ptr<EventBuffer::Slab>>*& spareSlabsOut) noexcept
{
    if (!this->IsInitialized() || this->count_ >= kMaxPendingFinalizedMatches)
    {
        pendingOut = nullptr;
        pendingRefsOut = nullptr;
        spareSlabsOut = nullptr;
        return false;
    }
    Slot& slot = this->SlotAt(this->count_);
    pendingOut = &slot.match;
    pendingRefsOut = &slot.countdownRefs;
    spareSlabsOut = &slot.spareSlabs;
    return true;
}

void PendingMatchQueue::CommitAcquired(int openedGekkoFrame, int finalizedGekkoFrame) noexcept
{
    if (!this->IsInitialized() || this->count_ >= kMaxPendingFinalizedMatches) { return; }
    Slot& slot = this->SlotAt(this->count_);
    slot.openedGekkoFrame = openedGekkoFrame;
    slot.finalizedGekkoFrame = finalizedGekkoFrame;
    ++this->count_;
}

void PendingMatchQueue::DiscardAfter(int loadFrame) noexcept
{
    while (this->count_ > 0u &&
           this->SlotAt(this->count_ - 1u).finalizedGekkoFrame > loadFrame)
    {
        RecycleOneSlab(this->SlotAt(--this->count_));
    }
}

void PendingMatchQueue::RewindAfter(
    int loadFrame, Smash64Recorder& recorder, int& activeOpenedGekkoFrame) noexcept
{
    while (this->count_ > 0u &&
           this->SlotAt(this->count_ - 1u).finalizedGekkoFrame > loadFrame)
    {
        Slot& slot = this->SlotAt(--this->count_);
        if (slot.openedGekkoFrame > loadFrame)
        {
            RecycleOneSlab(slot);
        }
        else
        {
            const int restoredOpenFrame = slot.openedGekkoFrame;
            slot.openedGekkoFrame = -1;
            slot.finalizedGekkoFrame = -1;
            recorder.RestoreSpeculativeMatch(
                std::move(slot.match), slot.countdownRefs, slot.spareSlabs);
            activeOpenedGekkoFrame = restoredOpenFrame;
        }
    }
}

void PendingMatchQueue::DeliverFront(Smash64Recorder& recorder, bool refillSpareSlab) noexcept
{
    Slot& slot = this->SlotAt(0u);
    slot.openedGekkoFrame = -1;
    slot.finalizedGekkoFrame = -1;
    recorder.DeliverConfirmedMatch(std::move(slot.match), slot.countdownRefs);
    if (refillSpareSlab) { EnsureSpareSlab(slot); }
    this->head_ = (this->head_ + 1u) % kMaxPendingFinalizedMatches;
    --this->count_;
}

void PendingMatchQueue::DeliverConfirmed(int confirmedFrame, Smash64Recorder& recorder) noexcept
{
    while (this->count_ > 0u &&
           this->SlotAt(0u).finalizedGekkoFrame <= confirmedFrame)
    {
        this->DeliverFront(recorder, true);
    }
}

void PendingMatchQueue::DeliverAll(Smash64Recorder& recorder, bool refillSpareSlabs) noexcept
{
    while (this->count_ > 0u)
    {
        this->DeliverFront(recorder, refillSpareSlabs);
    }
}
} // namespace rmgk::replay::smash64
