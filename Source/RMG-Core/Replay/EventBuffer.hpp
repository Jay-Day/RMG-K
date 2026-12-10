/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_EVENTBUFFER_HPP
#define CORE_REPLAY_EVENTBUFFER_HPP

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace rmgk::replay
{
// Append-only slab buffer avoiding multi-megabyte reallocations during matches,
// while supporting O(1) rollback truncation and cross-slab int32 patching.
// All mutating operations are noexcept: an allocation or bounds failure rolls
// back the current operation and sets a sticky Failed() state until Clear().
class EventBuffer
{
  public:
    static constexpr std::size_t kSlabSize = 256u * 1024u;
    using Slab = std::array<std::uint8_t, kSlabSize>;

    // Ownership handle returned by Detach() so a background writer can compress
    // recorded slabs directly without copying or blocking the emulation thread.
    struct DetachedBuffer
    {
        std::vector<std::unique_ptr<Slab>> slabs;
        std::size_t size = 0;
        bool failed = false;

        // Invokes fn(ptr, len) across each contiguous slab slice covering [0, size)
        // so streaming compressors can feed slabs without flattening into one allocation.
        template <typename Fn>
        void ForEachSlice(Fn&& fn) const
        {
            assert(this->size <= this->slabs.size() * kSlabSize);
            std::size_t pos = 0;
            while (pos < this->size)
            {
                const std::size_t slabIdx = pos / kSlabSize;
                const std::size_t slabOff = pos % kSlabSize;
                const std::size_t chunk = std::min(this->size - pos, kSlabSize - slabOff);
                fn(this->slabs[slabIdx]->data() + slabOff, chunk);
                pos += chunk;
            }
        }
        // Overwrites a little-endian int32_t at byteOffset in place (for confirmed renumbering).
        bool PatchS32At(std::size_t byteOffset, std::int32_t value) noexcept;
    };

    // Constructs an empty buffer.
    EventBuffer() noexcept = default;

    EventBuffer(const EventBuffer&) = delete;
    EventBuffer& operator=(const EventBuffer&) = delete;
    EventBuffer(EventBuffer&&) = delete;
    EventBuffer& operator=(EventBuffer&&) = delete;

    // Returns the number of bytes currently stored.
    std::size_t Size() const noexcept { return this->size_; }

    // Returns true if a prior operation failed or the buffer was explicitly marked failed.
    bool Failed() const noexcept { return this->failed_; }

    // Marks the buffer failed so subsequent writes are rejected until Clear().
    void MarkFailed() noexcept { this->failed_ = true; }

    // Appends raw bytes across slab boundaries; rolls back and sets Failed() on allocation error.
    bool Append(const std::uint8_t* data, std::size_t len) noexcept;

    // Pre-allocates at least slabCount slabs off the hot path without changing Size() or Failed().
    bool ReserveSlabs(std::size_t slabCount) noexcept;

    // Rewinds the logical length to newSize in O(1) when smaller, keeping slabs allocated for reuse.
    void TruncateTo(std::size_t newSize) noexcept;

    // Resets logical length to 0 and clears Failed() while retaining allocated slab storage.
    void Clear() noexcept;

    // Overwrites a little-endian int32_t at byteOffset; marks Failed() and returns false if out of range or failed.
    bool PatchS32At(std::size_t byteOffset, std::int32_t value) noexcept;

    // Copies the full buffer into a flat vector (off-thread / test-only; never call on the emulation thread).
    std::vector<std::uint8_t> CopyToVector() const;

    // Moves slab storage out in O(1) (noexcept) so off-thread compression never copies on the
    // emulation thread; leaves Failed() sticky so callers must Clear() explicitly after an error.
    DetachedBuffer Detach() noexcept;

    // Moves a previously detached buffer back in O(1) without allocating (frees any previously held slabs).
    void Restore(DetachedBuffer&& detached) noexcept;

    // Swaps internal slab storage with a caller-owned spare slab vector in O(1) (no allocation),
    // resetting Size() to 0 and clearing Failed().
    void SwapSlabs(std::vector<std::unique_ptr<Slab>>& spareSlabs) noexcept;

  private:
    std::vector<std::unique_ptr<Slab>> slabs_;
    std::size_t size_ = 0;
    bool failed_ = false;
};
} // namespace rmgk::replay

#endif // CORE_REPLAY_EVENTBUFFER_HPP
