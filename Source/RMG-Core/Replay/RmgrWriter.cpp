#include "Replay/RmgrWriter.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstring>
#include <limits>
#include <utility>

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

void RmgrWriter::Reset() noexcept
{
    this->buffer_.Clear();
    this->extensionDeclared_.fill(false);
    this->extensionSizes_.fill(0u);
    this->eventPayloadsWritten_ = false;
    this->eventPayloadsEndOffset_ = 0;
    this->matchEndWritten_ = false;
    this->matchEndEndOffset_ = 0;
}

bool RmgrWriter::WriteEventPayloads(std::span<const EventPayloadEntry> extensionEntries) noexcept
{
    static constexpr std::array<EventPayloadEntry, 7> kCoreEntries = {{
        {static_cast<std::uint8_t>(CoreEventCode::MatchStart), kMatchStartPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::InputFrame), kInputFramePayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::MatchEnd), kMatchEndPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::SessionSettings), kSessionSettingsPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::CheatCode), kCheatCodePayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::SaveData), kSaveDataPayloadSize},
        {static_cast<std::uint8_t>(CoreEventCode::RomPatch), kRomPatchPayloadSize},
    }};
    if (this->buffer_.Failed()) { return false; }
    if (this->eventPayloadsWritten_)
    {
        this->buffer_.MarkFailed();
        return false;
    }

    // Because 0x01 (EventPayloads) plus the 7 core codes are pre-marked in seen[256],
    // at most 256 - 8 = 248 unique extension codes can pass this loop, guaranteeing
    // 7 + extensionEntries.size() <= 255 fits in the uint8_t count field (§5.0).
    static_assert(kCoreEntries.size() + (256u - 1u - kCoreEntries.size()) == 255u);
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
    this->extensionDeclared_.fill(false);
    this->extensionSizes_.fill(0u);
    for (const EventPayloadEntry& e : extensionEntries)
    {
        this->extensionDeclared_[e.code] = true;
        this->extensionSizes_[e.code] = e.size;
    }
    this->eventPayloadsWritten_ = true;
    this->eventPayloadsEndOffset_ = this->buffer_.Size();
    return true;
}

bool RmgrWriter::WriteMatchStart(const MatchStartData& data) noexcept
{
    MatchStartView view;
    for (std::size_t i = 0; i < 4u; ++i) { view.playerNames[i] = data.playerNames[i]; }
    view.slotType = data.slotType;
    return this->WriteMatchStartView(view);
}

bool RmgrWriter::WriteMatchStartView(const MatchStartView& data) noexcept
{
    std::array<std::uint8_t, kMatchStartPayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    for (std::string_view name : data.playerNames)
    {
        w.WriteFixedUtf8Field(kPlayerNameSize, name);
    }
    for (const SlotType slot : data.slotType)
    {
        w.WriteU8(static_cast<std::uint8_t>(slot));
    }
    assert(w.Ok() && w.Written() == kMatchStartPayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::MatchStart), buf.data(), buf.size());
}

bool RmgrWriter::WriteInputFrame(const InputFrameData& data) noexcept
{
    if (this->buffer_.Failed()) { return false; }
    if (data.port > 3u)
    {
        this->buffer_.MarkFailed();
        return false;
    }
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
    w.WriteU8(static_cast<std::uint8_t>(data.endReason));
    assert(w.Ok() && w.Written() == kMatchEndPayloadSize);
    if (!this->WriteRawEvent(
            static_cast<std::uint8_t>(CoreEventCode::MatchEnd), buf.data(), buf.size()))
    {
        return false;
    }
    if (!this->matchEndWritten_)
    {
        this->matchEndWritten_ = true;
        this->matchEndEndOffset_ = this->buffer_.Size();
    }
    return true;
}

std::array<std::uint8_t, kPluginIdSize> MakePluginId(std::string_view pluginFile) noexcept
{
    const std::size_t slash = pluginFile.find_last_of("/\\");
    std::string_view name = (slash == std::string_view::npos) ? pluginFile : pluginFile.substr(slash + 1);
    for (const std::string_view ext : {std::string_view(".dll"), std::string_view(".so"), std::string_view(".dylib")})
    {
        if (name.size() <= ext.size()) { continue; }
        const std::string_view tail = name.substr(name.size() - ext.size());
        bool same = true;
        for (std::size_t i = 0; i < ext.size() && same; ++i)
        {
            char c = tail[i];
            if (c >= 'A' && c <= 'Z') { c = static_cast<char>(c + ('a' - 'A')); }
            same = (c == ext[i]);
        }
        if (same)
        {
            name.remove_suffix(ext.size());
            break;
        }
    }
    std::array<std::uint8_t, kPluginIdSize> id{};
    WriteFixedUtf8(id.data(), id.size(), name);
    return id;
}

std::uint8_t FrameBufferEmulationByte(int pluginValue) noexcept
{
    if (pluginValue < 0) { return kFbEmulationUnknown; }
    return pluginValue > 0 ? kFbEmulationOn : kFbEmulationOff;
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
    w.WriteBytes(data.gfxPlugin.data(), data.gfxPlugin.size());
    w.WriteBytes(data.rspPlugin.data(), data.rspPlugin.size());
    w.WriteU8(data.frameBufferEmulation);
    assert(w.Ok() && w.Written() == kSessionSettingsPayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::SessionSettings), buf.data(), buf.size());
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
        static_cast<std::uint8_t>(CoreEventCode::CheatCode), buf.data(), buf.size());
}

bool RmgrWriter::WriteRomPatch(const RomPatchView& patch) noexcept
{
    if (this->buffer_.Failed()) { return false; }
    if (patch.id.size() > kRomPatchIdSize || patch.param.size() > kRomPatchParamSize)
    {
        this->buffer_.MarkFailed();
        return false;
    }
    std::array<std::uint8_t, kRomPatchPayloadSize> buf{};
    ByteWriter w(buf.data(), buf.size());
    w.WriteU8(static_cast<std::uint8_t>(patch.kind));
    w.WriteU8(patch.fixNumber);
    for (int i = 0; i < 2; ++i) { w.WriteU8(0u); }
    w.WriteU64(patch.hash);
    w.WriteFixedUtf8Field(kRomPatchIdSize, patch.id);
    w.WriteFixedUtf8Field(kRomPatchParamSize, patch.param);
    assert(w.Ok() && w.Written() == kRomPatchPayloadSize);
    return this->WriteRawEvent(
        static_cast<std::uint8_t>(CoreEventCode::RomPatch), buf.data(), buf.size());
}

bool RmgrWriter::WriteSaveData(const RawSaveKind& save, std::int32_t frame) noexcept
{
    return this->WriteSaveDataView(RawSaveView{save.kind, save.bytes}, frame);
}

bool RmgrWriter::WriteSaveDataView(RawSaveView save, std::int32_t frame) noexcept
{
    if (this->buffer_.Failed()) { return false; }
    const bool unswizzle = NeedsWordUnswizzle(save.kind);
    if (save.bytes.size() > std::numeric_limits<std::uint32_t>::max() ||
        (unswizzle && (save.bytes.size() & 3u) != 0))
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
            if (unswizzle && std::endian::native == std::endian::little)
            {
                // mupen64plus-core stores SRAM/FlashRAM in host 32-bit word order;
                // byte-swap each 32-bit word to cartridge byte order (docs/RMGR_SPEC.md §4.6).
                assert((srcLen & 3u) == 0);
                for (std::size_t i = 0; i < srcLen; i += 4u)
                {
                    std::uint32_t word = 0;
                    std::memcpy(&word, src + i, 4u);
                    word = ByteSwap32(word);
                    std::memcpy(dst + i, &word, 4u);
                }
            }
            else
            {
                std::memcpy(dst, src, srcLen);
            }
        }
        return this->WriteRawEvent(
            static_cast<std::uint8_t>(CoreEventCode::SaveData),
            payload.data(), payload.size());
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

bool RmgrWriter::WriteExtensionEvent(
    std::uint8_t code, std::span<const std::uint8_t> payload) noexcept
{
    if (this->buffer_.Failed()) { return false; }
    if (!this->eventPayloadsWritten_ || !this->extensionDeclared_[code] ||
        payload.size() != this->extensionSizes_[code])
    {
        this->buffer_.MarkFailed();
        return false;
    }
    return this->WriteRawEvent(code, payload.data(), payload.size());
}

bool RmgrWriter::WriteRawEvent(
    std::uint8_t code, const std::uint8_t* payload, std::size_t size) noexcept
{
    if (this->buffer_.Failed()) { return false; }
    const std::size_t startSize = this->buffer_.Size();
    if (!this->buffer_.Append(&code, 1u) || !this->buffer_.Append(payload, size))
    {
        this->buffer_.TruncateTo(startSize);
        return false;
    }
    return true;
}

void RmgrWriter::TruncateTo(std::size_t newSize) noexcept
{
    if (newSize >= this->buffer_.Size()) { return; }
    this->buffer_.TruncateTo(newSize);
    if (this->matchEndWritten_ && newSize < this->matchEndEndOffset_)
    {
        this->matchEndWritten_ = false;
        this->matchEndEndOffset_ = 0;
    }
    if (this->eventPayloadsWritten_ && newSize < this->eventPayloadsEndOffset_)
    {
        this->eventPayloadsWritten_ = false;
        this->eventPayloadsEndOffset_ = 0;
        this->extensionDeclared_.fill(false);
        this->extensionSizes_.fill(0u);
    }
}

RmgrWriter::DetachedStream RmgrWriter::Detach() noexcept
{
    if (this->buffer_.Failed())
    {
        return {this->buffer_.Detach(), false, 0u, 0u};
    }
    const bool hasMatchEnd = this->matchEndWritten_;
    const std::size_t epEnd = this->eventPayloadsEndOffset_;
    const std::size_t meEnd = this->matchEndEndOffset_;
    this->extensionDeclared_.fill(false);
    this->extensionSizes_.fill(0u);
    this->eventPayloadsWritten_ = false;
    this->eventPayloadsEndOffset_ = 0;
    this->matchEndWritten_ = false;
    this->matchEndEndOffset_ = 0;
    return {this->buffer_.Detach(), hasMatchEnd, epEnd, meEnd};
}

void RmgrWriter::RestoreDetached(
    DetachedStream&& detached, std::span<const EventPayloadEntry> extensionEntries) noexcept
{
    this->buffer_.Restore(std::move(detached.buffer));
    this->extensionDeclared_.fill(false);
    this->extensionSizes_.fill(0u);
    this->eventPayloadsEndOffset_ = std::exchange(detached.eventPayloadsEndOffset, 0u);
    this->eventPayloadsWritten_ =
        (this->eventPayloadsEndOffset_ > 0u && this->eventPayloadsEndOffset_ <= this->buffer_.Size());
    if (this->eventPayloadsWritten_)
    {
        for (const EventPayloadEntry& e : extensionEntries)
        {
            this->extensionDeclared_[e.code] = true;
            this->extensionSizes_[e.code] = e.size;
        }
    }
    this->matchEndWritten_ = std::exchange(detached.hasMatchEnd, false);
    this->matchEndEndOffset_ = std::exchange(detached.matchEndEndOffset, 0u);
}

void RmgrWriter::SwapSlabsAndReset(
    std::vector<std::unique_ptr<EventBuffer::Slab>>& spareSlabs) noexcept
{
    this->buffer_.SwapSlabs(spareSlabs);
    this->extensionDeclared_.fill(false);
    this->extensionSizes_.fill(0u);
    this->eventPayloadsWritten_ = false;
    this->eventPayloadsEndOffset_ = 0;
    this->matchEndWritten_ = false;
    this->matchEndEndOffset_ = 0;
}
} // namespace rmgk::replay
