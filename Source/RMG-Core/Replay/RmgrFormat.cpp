#include "Replay/RmgrFormat.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iterator>
#include <random>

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

namespace
{
void StampUuidV4(std::array<std::uint8_t, kFileIdSize>& id) noexcept
{
    id[6] = static_cast<std::uint8_t>((id[6] & 0x0Fu) | 0x40u); // version 4
    id[8] = static_cast<std::uint8_t>((id[8] & 0x3Fu) | 0x80u); // RFC 4122 variant
}
} // namespace

std::array<std::uint8_t, kFileIdSize> GenerateFileIdFallback() noexcept
{
    static std::atomic<std::uint64_t> counter{0};
    std::array<std::uint8_t, kFileIdSize> id{};
    try
    {
        const std::uint64_t sys = static_cast<std::uint64_t>(
            std::chrono::system_clock::now().time_since_epoch().count());
        const std::uint64_t steady = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const std::uint64_t count = counter.fetch_add(1, std::memory_order_relaxed);
        const std::uint64_t addr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&id));
        const std::uint64_t parts[4] = {sys, steady, count, addr};
        std::uint32_t words[8];
        for (std::size_t i = 0; i < 4; ++i)
        {
            words[2 * i] = static_cast<std::uint32_t>(parts[i]);
            words[2 * i + 1] = static_cast<std::uint32_t>(parts[i] >> 32);
        }
        std::seed_seq seq(std::begin(words), std::end(words));
        std::mt19937_64 gen(seq);
        for (std::size_t i = 0; i < id.size(); i += 8)
        {
            const std::uint64_t r = gen();
            for (std::size_t j = 0; j < 8; ++j)
            {
                id[i + j] = static_cast<std::uint8_t>(r >> (8 * j));
            }
        }
    }
    catch (...)
    {
        // Leave whatever was produced; the version/variant bits are still stamped below.
    }
    StampUuidV4(id);
    return id;
}

std::array<std::uint8_t, kFileIdSize> GenerateFileId() noexcept
{
    try
    {
        std::array<std::uint8_t, kFileIdSize> id{};
        std::random_device rd;
        for (std::size_t i = 0; i < id.size(); i += 4)
        {
            const std::uint32_t r = rd();
            for (std::size_t j = 0; j < 4; ++j)
            {
                id[i + j] = static_cast<std::uint8_t>(r >> (8 * j));
            }
        }
        StampUuidV4(id);
        return id;
    }
    catch (...)
    {
        return GenerateFileIdFallback();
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
    w.WriteBytes(info.fileId.data(), info.fileId.size());
    assert(w.Ok() && w.Written() == kHeaderSize);
    return out;
}
} // namespace rmgk::replay
