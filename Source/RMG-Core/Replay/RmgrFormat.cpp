/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/RmgrFormat.hpp"

#include <cassert>
#include <cstring>

namespace rmgk::replay
{
namespace
{
// Returns the byte length of the valid UTF-8 code point at text[index], or 0 if malformed.
std::size_t ValidUtf8CharLength(std::string_view text, std::size_t index) noexcept
{
    if (index >= text.size()) { return 0; }
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80u) { return 1; }

    std::size_t length = 0;
    if (lead >= 0xC2u && lead <= 0xDFu) { length = 2; }
    else if (lead >= 0xE0u && lead <= 0xEFu) { length = 3; }
    else if (lead >= 0xF0u && lead <= 0xF4u) { length = 4; }
    else { return 0; }

    if (length > text.size() - index) { return 0; }
    for (std::size_t j = 1; j < length; ++j)
    {
        if ((static_cast<unsigned char>(text[index + j]) & 0xC0u) != 0x80u) { return 0; }
    }
    if (length >= 3)
    {
        const unsigned char second = static_cast<unsigned char>(text[index + 1]);
        if ((lead == 0xE0u && second < 0xA0u) || (lead == 0xEDu && second > 0x9Fu) ||
            (lead == 0xF0u && second < 0x90u) || (lead == 0xF4u && second > 0x8Fu))
        {
            return 0;
        }
    }
    return length;
}
} // namespace

void WriteFixedUtf8(std::uint8_t* dest, std::size_t destSize, std::string_view text) noexcept
{
    if (dest == nullptr || destSize == 0) { return; }
    std::memset(dest, 0, destSize);
    std::size_t written = 0;
    for (std::size_t i = 0; i < text.size();)
    {
        const std::size_t len = ValidUtf8CharLength(text, i);
        const std::size_t outLen = (len == 0) ? 1u : len;
        if (outLen > destSize - written) { break; }
        if (len == 0)
        {
            dest[written] = static_cast<std::uint8_t>('_');
            ++i;
        }
        else
        {
            std::memcpy(dest + written, text.data() + i, len);
            i += len;
        }
        written += outLen;
    }
}

std::array<std::uint8_t, kHeaderSize> SerializeHeader(
    const HeaderInfo& info,
    std::uint32_t uncompressedLength,
    std::uint32_t compressedLength) noexcept
{
    std::array<std::uint8_t, kHeaderSize> out{};
    ByteWriter w(out.data(), out.size());
    w.WriteBytes("RMGR", 4u);
    w.WriteU8(kContainerVersion);
    w.WriteU16(info.gameFamily.empty() ? std::uint16_t{0} : info.familyVersion);
    w.WriteU8(0u); // reserved
    w.WriteFixedUtf8Field(kGameFamilySize, info.gameFamily);
    w.WriteFixedUtf8Field(kGoodNameSize, info.goodName);
    w.WriteFixedUtf8Field(kClientNameSize, info.clientName);
    w.WriteU64(info.recordedAtEpochMillis);
    w.WriteU32(uncompressedLength);
    w.WriteU32(compressedLength);
    assert(w.Ok() && w.Written() == kHeaderSize);
    return out;
}
} // namespace rmgk::replay
