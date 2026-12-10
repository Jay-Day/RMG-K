/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/RmgrWriter.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstring>
#include <limits>

namespace rmgk::replay
{
namespace
{
constexpr std::uint32_t ByteSwap32(std::uint32_t v) noexcept
{
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

constexpr bool NeedsWordUnswizzle(SaveKind kind) noexcept
{
    return kind == SaveKind::Sram || kind == SaveKind::FlashRam;
}
} // namespace

bool RmgrWriter::WriteEventPayloads(std::span<const EventPayloadEntry> extensionEntries) noexcept
{
    static constexpr std::array<EventPayloadEntry, 6> kCoreEntries = {{
        {static_cast<std::uint8_t>(CoreEventCode::MatchStart), kMatchStartPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::InputFrame), kInputFramePayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::MatchEnd), kMatchEndPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::SessionSettings), kSessionSettingsPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::CheatCode), kCheatCodePayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::SaveData), kSaveDataPayloadSize},
    }};
    if (this->buffer_.Failed()) { return false; }

    // Count field is uint8_t (§5.0); refuse overflow, self-listing (0x01), or duplicate codes.
    if (extensionEntries.size() > 255u - kCoreEntries.size())
    {
        this->buffer_.MarkFailed();
        return false;
    }
    std::array<bool, 256> seen{};
    seen[static_cast<std::uint8_t>(CoreEventCode::EventPayloads)] = true;
    for (const EventPayloadEntry& e : kCoreEntries) { seen[e.code] = true; }
    for (const EventPayloadEntry& e : extensionEntries)
    {
        if (seen[e.code])
        {
            this->buffer_.MarkFailed();
            return false;
        }
        seen[e.code] = true;
    }

    const std::size_t startSize = this->buffer_.Size();
    const std::uint8_t count = static_cast<std::uint8_t>(kCoreEntries.size() + extensionEntries.size());
    const std::array<std::uint8_t, 2> head = {
        static_cast<std::uint8_t>(CoreEventCode::EventPayloads), count};
    if (!this->buffer_.Append(head.data(), head.size()))
    {
        this->buffer_.TruncateTo(startSize);
        return false;
    }

    auto appendEntries = [&](std::span<const EventPayloadEntry> entries) noexcept -> bool {
        for (const EventPayloadEntry& e : entries)
        {
            std::array<std::uint8_t, 3> raw{};
            ByteWriter w(raw.data(), raw.size());
            w.WriteU8(e.code);
            w.WriteU16(e.size);
            assert(w.Ok() && w.Written() == raw.size());
            if (!this->buffer_.Append(raw.data(), raw.size())) { return false; }
        }
        return true;
    };

    if (!appendEntries(kCoreEntries) || !appendEntries(extensionEntries))
    {
        this->buffer_.TruncateTo(startSize);
        return false;
    }
    return true;
}

bool RmgrWriter::WriteMatchStart(const MatchStartData& data) noexcept
{
    std::array<std::uint8_t, kMatchStartPayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    for (const std::string& name : data.playerNames)
    {
        w.WriteFixedUtf8Field(kPlayerNameSize, name);
    }
    for (const SlotType slot : data.slotType)
    {
        w.WriteU8(static_cast<std::uint8_t>(slot));
    }
    assert(w.Ok() && w.Written() == kMatchStartPayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::MatchStart), buf.data(), buf.size()).has_value();
}

std::optional<std::size_t> RmgrWriter::WriteInputFrame(const InputFrameData& data) noexcept
{
    std::array<std::uint8_t, kInputFramePayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    w.WriteS32(data.frame);
    w.WriteU8(data.port);
    w.WriteU16(data.buttons);
    w.WriteS8(data.stickX);
    w.WriteS8(data.stickY);
    assert(w.Ok() && w.Written() == kInputFramePayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::InputFrame), buf.data(), buf.size());
}

bool RmgrWriter::WriteMatchEnd(const MatchEndData& data) noexcept
{
    std::array<std::uint8_t, kMatchEndPayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    w.WriteS32(data.finalFrame);
    w.WriteU8(data.endReason);
    assert(w.Ok() && w.Written() == kMatchEndPayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::MatchEnd), buf.data(), buf.size()).has_value();
}

bool RmgrWriter::WriteSessionSettings(const SessionSettingsData& data) noexcept
{
    std::array<std::uint8_t, kSessionSettingsPayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    w.WriteU32(data.countPerOp);
    w.WriteU32(data.countPerOpDenomPot);
    w.WriteS32(data.siDmaDuration);
    w.WriteU8(data.expansionPak);
    w.WriteU8(data.saveType);
    w.WriteU8(data.randomizeInterrupt);
    w.WriteU8(data.saveSource);
    assert(w.Ok() && w.Written() == kSessionSettingsPayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::SessionSettings), buf.data(), buf.size()).has_value();
}

bool RmgrWriter::WriteCheatCode(const CheatCodeData& data) noexcept
{
    std::array<std::uint8_t, kCheatCodePayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    w.WriteS32(data.frame);
    w.WriteU16(data.cheatIndex);
    w.WriteU32(data.address);
    w.WriteU32(data.value);
    assert(w.Ok() && w.Written() == kCheatCodePayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::CheatCode), buf.data(), buf.size()).has_value();
}

bool RmgrWriter::WriteSaveData(const RawSaveKind& save, std::int32_t frame) noexcept
{
    if (this->buffer_.Failed()) { return false; }
    if (save.bytes.size() > std::numeric_limits<std::uint32_t>::max())
    {
        this->buffer_.MarkFailed();
        return false;
    }

    const std::size_t startSize = this->buffer_.Size();
    std::array<std::uint8_t, kSaveDataPayloadSize> payload{};
    auto writeChunk = [&](std::uint32_t totalSize, std::uint32_t offset,
                          const std::uint8_t* src, std::size_t srcLen) noexcept -> bool {
        payload.fill(0);
        ByteWriter w(payload.data(), kSaveDataHeaderSize);
        w.WriteS32(frame);
        w.WriteU8(static_cast<std::uint8_t>(save.kind));
        w.WriteZeros(3u);
        w.WriteU32(totalSize);
        w.WriteU32(offset);
        assert(w.Ok() && w.Written() == kSaveDataHeaderSize);

        std::uint8_t* dst = payload.data() + kSaveDataHeaderSize;
        if (srcLen > 0)
        {
            if (NeedsWordUnswizzle(save.kind) && std::endian::native == std::endian::little)
            {
                // mupen64plus-core keeps SRAM/FlashRAM in host 32-bit word order (`^ 3` on LE).
                std::size_t i = 0;
                for (; i + 4u <= srcLen; i += 4u)
                {
                    std::uint32_t word = 0;
                    std::memcpy(&word, src + i, 4u);
                    word = ByteSwap32(word);
                    std::memcpy(dst + i, &word, 4u);
                }
                for (; i < srcLen; ++i)
                {
                    const std::size_t srcIdx = (offset + i) ^ 3u;
                    dst[i] = (srcIdx < save.bytes.size()) ? save.bytes[srcIdx] : 0u;
                }
            }
            else
            {
                std::memcpy(dst, src, srcLen);
            }
        }
        return this->WriteRawEvent(
            static_cast<std::uint8_t>(CoreEventCode::SaveData),
            payload.data(), payload.size()).has_value();
    };

    if (save.bytes.empty())
    {
        if (!writeChunk(0u, 0u, nullptr, 0u))
        {
            this->buffer_.TruncateTo(startSize);
            return false;
        }
        return true;
    }

    const std::uint32_t totalSize = static_cast<std::uint32_t>(save.bytes.size());
    for (std::size_t offset = 0; offset < save.bytes.size(); offset += kSaveDataChunkSize)
    {
        const std::size_t chunkLen = std::min(kSaveDataChunkSize, save.bytes.size() - offset);
        if (!writeChunk(totalSize, static_cast<std::uint32_t>(offset),
                        save.bytes.data() + offset, chunkLen))
        {
            this->buffer_.TruncateTo(startSize);
            return false;
        }
    }
    return true;
}

std::optional<std::size_t> RmgrWriter::WriteRawEvent(
    std::uint8_t code, const std::uint8_t* payload, std::size_t size) noexcept
{
    if (this->buffer_.Failed()) { return std::nullopt; }
    const std::size_t startSize = this->buffer_.Size();
    if (!this->buffer_.Append(&code, 1u))
    {
        return std::nullopt;
    }
    const std::size_t payloadOffset = this->buffer_.Size();
    if (!this->buffer_.Append(payload, size))
    {
        this->buffer_.TruncateTo(startSize);
        return std::nullopt;
    }
    return payloadOffset;
}
} // namespace rmgk::replay
