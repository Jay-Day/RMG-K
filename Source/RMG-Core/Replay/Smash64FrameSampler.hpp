/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_SMASH64FRAMESAMPLER_HPP
#define CORE_REPLAY_SMASH64FRAMESAMPLER_HPP

#include "Replay/RdramView.hpp"
#include "Replay/RmgrWriter.hpp"
#include "Replay/Smash64Format.hpp"
#include "Replay/Smash64Memory.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace rmgk::replay::smash64
{
// Max events emitted in one countdown frame: 4*(InputFrame+StateFrame) + RngSeed +
// StageHazardUpdate + kMaxItemObjects (64) = 74. Observed max across 158 real fv5 matches
// is 393 countdown frames and 3,169 countdown events (max 9/frame); 600 frames (~10 s at
// 60 Hz) leaves >50% headroom even at full 64-item saturation.
inline constexpr std::size_t kMaxCountdownEventsPerFrame = 4u * 2u + 1u + 1u + kMaxItemObjects;
inline constexpr std::size_t kMaxCountdownFrames = 600u;
inline constexpr std::size_t kMaxCountdownFrameRefs =
    kMaxCountdownFrames * kMaxCountdownEventsPerFrame;
static_assert(kMaxCountdownEventsPerFrame == 74u);
static_assert(kMaxCountdownFrameRefs == 44400u);

using WarningCallback = std::function<void(std::string_view)>;

// Byte offset (u32, since uncompressedLength in FileHeader is u32 per §3.1) of a countdown
// event's leading int32_t frame field plus its provisional 0-based countdown index, patched
// once at finalize to (provisionalFrame - countdownCount).
struct CountdownFrameRef
{
    std::uint32_t byteOffset = 0;
    std::int32_t provisionalFrame = 0;
};
static_assert(sizeof(CountdownFrameRef) == 8u);

// Fixed-capacity countdown-offset table pre-allocated once at session start so per-frame
// sampling performs no allocation besides amortized 256 KiB slab growth. Non-copyable and
// non-movable so it is never copied into a rollback snapshot (snapshots store Count() only).
// Overflow fails the match loudly instead of growing or dropping events.
class CountdownRefList
{
  public:
    explicit CountdownRefList(std::size_t capacity = kMaxCountdownFrameRefs)
        : storage_(capacity) {}

    CountdownRefList(const CountdownRefList&) = delete;
    CountdownRefList& operator=(const CountdownRefList&) = delete;
    CountdownRefList(CountdownRefList&&) = delete;
    CountdownRefList& operator=(CountdownRefList&&) = delete;

    bool TryPush(CountdownFrameRef ref) noexcept
    {
        if (this->count_ >= this->storage_.size()) { return false; }
        this->storage_[this->count_++] = ref;
        return true;
    }

    std::size_t Count() const noexcept { return this->count_; }
    std::size_t Capacity() const noexcept { return this->storage_.size(); }
    void Clear() noexcept { this->count_ = 0; }
    void TruncateTo(std::size_t newCount) noexcept
    {
        if (newCount < this->count_) { this->count_ = newCount; }
    }
    void Swap(CountdownRefList& other) noexcept
    {
        this->storage_.swap(other.storage_);
        std::swap(this->count_, other.count_);
    }
    std::span<const CountdownFrameRef> Span() const noexcept
    {
        return {this->storage_.data(), this->count_};
    }

  private:
    std::vector<CountdownFrameRef> storage_;
    std::size_t count_ = 0;
};

// Per-match frame tracking counters updated by RecordGameplayFrame and RecordPauseFrame.
struct FrameTrackState
{
    std::int32_t frameNumber = 0;
    std::int32_t countdownCount = 0;
    bool countdownEnded = false;
    bool hasRecordedAnyFrame = false;
    std::int32_t lastRngSeed = 0;
    std::uint32_t pauseIndex = 0;
};

// Returns true once at least one seated port exists and every seated port has a live FTStruct.
bool HasAllValidSeatedFighters(const RdramView& rdram, std::uint32_t matchInfoPtr) noexcept;

// Samples one countdown (game_status 0) or ongoing (game_status 1) frame into writer with no
// allocation besides amortized 256 KiB slab growth, using raw device inputs for countdown and
// frame 0 (§4.2) and recording countdown event offsets into countdownRefs. Fails the match with
// a warning if countdownRefs fills.
bool RecordGameplayFrame(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant, const MatchInfo& matchInfo,
    bool isCountdown, FrameTrackState& track, CountdownRefList& countdownRefs,
    std::span<ItemObject, kMaxItemObjects> itemScratch, const WarningCallback& warn = {}) noexcept;

// Samples one paused frame (game_status 2 or 3) across all 4 ports (§5.7), returning true without
// emitting if track.frameNumber <= 0 (before GO) and incrementing track.pauseIndex on success.
bool RecordPauseFrame(
    RmgrWriter& writer, const RdramView& rdram, RomVariant variant,
    FrameTrackState& track) noexcept;

// Patches every recorded countdown event's frame field from provisional 0..N-1 to -N..-1 (§4.2).
// Must be called before RmgrWriter::Detach() (or via the DetachedBuffer overload on confirm).
bool ApplyCountdownRenumbering(
    RmgrWriter& writer, std::span<const CountdownFrameRef> refs,
    std::int32_t countdownCount) noexcept;
bool ApplyCountdownRenumbering(
    EventBuffer::DetachedBuffer& buffer, std::span<const CountdownFrameRef> refs,
    std::int32_t countdownCount) noexcept;
} // namespace rmgk::replay::smash64

#endif // CORE_REPLAY_SMASH64FRAMESAMPLER_HPP
