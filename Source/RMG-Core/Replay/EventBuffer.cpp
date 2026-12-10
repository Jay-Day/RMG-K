/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/EventBuffer.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>

namespace rmgk::replay
{
bool EventBuffer::Append(const std::uint8_t* data, std::size_t len) noexcept
{
    assert(this->size_ <= this->slabs_.size() * kSlabSize);
    if (this->failed_) { return false; }
    if (len == 0) { return true; }
    if (data == nullptr || len > std::numeric_limits<std::size_t>::max() - this->size_)
    {
        this->failed_ = true;
        return false;
    }

    const std::size_t startSize = this->size_;
    try
    {
        while (len > 0)
        {
            const std::size_t slabIdx = this->size_ / kSlabSize;
            const std::size_t slabOff = this->size_ % kSlabSize;
            if (slabIdx >= this->slabs_.size())
            {
                std::unique_ptr<Slab> slab = this->allocator_ != nullptr
                    ? this->allocator_()
                    : std::make_unique_for_overwrite<Slab>();
                if (!slab)
                {
                    this->size_ = startSize;
                    this->failed_ = true;
                    return false;
                }
                this->slabs_.push_back(std::move(slab));
            }
            const std::size_t chunk = std::min(len, kSlabSize - slabOff);
            std::memcpy(this->slabs_[slabIdx]->data() + slabOff, data, chunk);
            this->size_ += chunk;
            data += chunk;
            len -= chunk;
        }
    }
    catch (...)
    {
        this->size_ = startSize;
        this->failed_ = true;
        return false;
    }
    assert(this->size_ <= this->slabs_.size() * kSlabSize);
    return true;
}

void EventBuffer::TruncateTo(std::size_t newSize) noexcept
{
    assert(this->size_ <= this->slabs_.size() * kSlabSize);
    if (newSize < this->size_)
    {
        this->size_ = newSize;
    }
}

void EventBuffer::Clear() noexcept
{
    assert(this->size_ <= this->slabs_.size() * kSlabSize);
    this->size_ = 0;
    this->failed_ = false;
}

void EventBuffer::PatchS32At(std::size_t byteOffset, std::int32_t value) noexcept
{
    assert(this->size_ <= this->slabs_.size() * kSlabSize);
    if (this->failed_ || byteOffset > this->size_ || this->size_ - byteOffset < 4u)
    {
        return;
    }
    const std::uint32_t raw = static_cast<std::uint32_t>(value);
    for (std::size_t i = 0; i < 4u; ++i)
    {
        const std::size_t pos = byteOffset + i;
        (*this->slabs_[pos / kSlabSize])[pos % kSlabSize] =
            static_cast<std::uint8_t>((raw >> (i * 8u)) & 0xFFu);
    }
}

std::vector<std::uint8_t> EventBuffer::CopyToVector() const
{
    assert(this->size_ <= this->slabs_.size() * kSlabSize);
    std::vector<std::uint8_t> out;
    out.reserve(this->size_);
    std::size_t pos = 0;
    while (pos < this->size_)
    {
        const std::size_t slabIdx = pos / kSlabSize;
        const std::size_t slabOff = pos % kSlabSize;
        const std::size_t chunk = std::min(this->size_ - pos, kSlabSize - slabOff);
        const std::uint8_t* ptr = this->slabs_[slabIdx]->data() + slabOff;
        out.insert(out.end(), ptr, ptr + chunk);
        pos += chunk;
    }
    return out;
}
} // namespace rmgk::replay
