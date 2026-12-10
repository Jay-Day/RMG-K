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
#include "Replay/RmgrFormat.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

namespace
{
int g_Failures = 0;

void Check(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

std::uint16_t ReadLe16(const std::uint8_t* p)
{
    return static_cast<std::uint16_t>(p[0]) | (static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t ReadLe32(const std::uint8_t* p)
{
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::int32_t ReadLeS32(const std::uint8_t* p)
{
    return static_cast<std::int32_t>(ReadLe32(p));
}

std::uint64_t ReadLe64(const std::uint8_t* p)
{
    return static_cast<std::uint64_t>(ReadLe32(p)) |
           (static_cast<std::uint64_t>(ReadLe32(p + 4)) << 32);
}

int g_SlabsRemainingBeforeFail = 0;

std::unique_ptr<rmgk::replay::EventBuffer::Slab> FailingSlabAllocator()
{
    if (g_SlabsRemainingBeforeFail <= 0)
    {
        throw std::bad_alloc();
    }
    --g_SlabsRemainingBeforeFail;
    return std::make_unique_for_overwrite<rmgk::replay::EventBuffer::Slab>();
}

void TestFileHeaderAndGoodNameBounds()
{
    using namespace rmgk::replay;

    HeaderInfo info;
    info.familyVersion = 5;
    info.gameFamily = "smash64";
    info.goodName = "Super Smash Bros. (U) [!]";
    info.clientName = "RMG-K v0.9.16";
    info.recordedAtEpochMillis = 1796157856283ull;

    const auto hdr = SerializeHeader(info, 0x123456u, 0x00ABCDu);
    CHECK(hdr.size() == 136u);
    CHECK(std::memcmp(hdr.data(), "RMGR", 4) == 0);
    CHECK(hdr[0x04] == 6u);
    CHECK(ReadLe16(hdr.data() + 0x05) == 5u);
    CHECK(hdr[0x07] == 0u);
    CHECK(std::memcmp(hdr.data() + 0x08, "smash64\0\0\0\0\0\0\0\0\0", 16) == 0);
    CHECK(std::memcmp(hdr.data() + 0x18, "Super Smash Bros. (U) [!]", 25) == 0);
    CHECK(hdr[0x18 + 25] == 0u);
    CHECK(std::memcmp(hdr.data() + 0x58, "RMG-K v0.9.16", 13) == 0);
    CHECK(hdr[0x58 + 13] == 0u);
    CHECK(ReadLe64(hdr.data() + 0x78) == 1796157856283ull);
    CHECK(ReadLe32(hdr.data() + 0x80) == 0x123456u);
    CHECK(ReadLe32(hdr.data() + 0x84) == 0x00ABCDu);

    // Core-only recording: empty gameFamily forces familyVersion to 0 (§3.1/§3.2).
    HeaderInfo coreOnly;
    coreOnly.familyVersion = 5;
    coreOnly.gameFamily = "";
    const auto coreHdr = SerializeHeader(coreOnly, 100u, 50u);
    CHECK(ReadLe16(coreHdr.data() + 0x05) == 0u);
    for (std::size_t i = 0x08; i < 0x18; ++i)
    {
        CHECK(coreHdr[i] == 0u);
    }

    // 64-byte goodName exactly full (not NUL-terminated when filling the field).
    HeaderInfo exact64;
    exact64.goodName = std::string(64, 'G');
    const auto exactHdr = SerializeHeader(exact64, 0u, 0u);
    CHECK(std::memcmp(exactHdr.data() + 0x18, exact64.goodName.data(), 64) == 0);

    // 64-byte goodName truncated mid-character: 62 ASCII bytes + 3-byte UTF-8 char '日'
    // must stop at 62 and NUL-pad bytes 62..63 instead of splitting the character.
    HeaderInfo midChar;
    midChar.goodName = std::string(62, 'X') + "\xE6\x97\xA5";
    const auto midHdr = SerializeHeader(midChar, 0u, 0u);
    CHECK(std::memcmp(midHdr.data() + 0x18, midChar.goodName.data(), 62) == 0);
    CHECK(midHdr[0x18 + 62] == 0u);
    CHECK(midHdr[0x18 + 63] == 0u);
}

void TestUtf8Sanitization()
{
    using namespace rmgk::replay;

    // 1-byte, 2-byte (é), 3-byte (日), 4-byte (🎮)
    const std::string valid = "A\xC3\xA9\xE6\x97\xA5\xF0\x9F\x8E\xAE";
    std::array<std::uint8_t, 12> full{};
    WriteFixedUtf8(full.data(), full.size(), valid);
    CHECK(std::memcmp(full.data(), valid.data(), valid.size()) == 0);
    CHECK(full[10] == 0u && full[11] == 0u);

    // Truncating at 8 bytes must stop before the 4-byte emoji at offset 6.
    std::array<std::uint8_t, 8> truncated{};
    WriteFixedUtf8(truncated.data(), truncated.size(), valid);
    CHECK(std::memcmp(truncated.data(), valid.data(), 6) == 0);
    CHECK(truncated[6] == 0u && truncated[7] == 0u);

    // Invalid sequences: bare continuation, overlong 2-byte, overlong 3-byte,
    // UTF-16 surrogate, >U+10FFFF, truncated multi-byte tail.
    const std::string bad("\x80\xC0\xAF\xE0\x80\xAF\xED\xA0\x80\xF4\x90\x80\x80\xC3", 14);
    std::array<std::uint8_t, 16> sanitized{};
    WriteFixedUtf8(sanitized.data(), sanitized.size(), bad);
    for (std::size_t i = 0; i < 14; ++i)
    {
        CHECK(sanitized[i] == static_cast<std::uint8_t>('_'));
    }
    CHECK(sanitized[14] == 0u && sanitized[15] == 0u);
}

void TestByteWriterStickyOverflow()
{
    using namespace rmgk::replay;

    std::array<std::uint8_t, 4> buf = {0xCC, 0xCC, 0xCC, 0xCC};
    ByteWriter w(buf.data(), buf.size());
    w.WriteU16(0x1234u);
    CHECK(w.Ok() && w.Written() == 2u);

    // Writing 4 bytes when only 2 remain must fail and stay sticky.
    w.WriteU32(0xDEADBEEFu);
    CHECK(!w.Ok());
    CHECK(w.Written() == 2u);

    // A later 1-byte write that would have fit must still be rejected.
    w.WriteU8(0x99u);
    CHECK(!w.Ok());
    CHECK(w.Written() == 2u);
    CHECK(buf[0] == 0x34u && buf[1] == 0x12u && buf[2] == 0xCCu && buf[3] == 0xCCu);

    // Wraparound length check (SIZE_MAX must not wrap pos_ + len).
    std::array<std::uint8_t, 4> buf2{};
    ByteWriter w2(buf2.data(), buf2.size());
    w2.WriteU8(0xAAu);
    w2.WriteZeros(std::numeric_limits<std::size_t>::max());
    CHECK(!w2.Ok());
    CHECK(w2.Written() == 1u);
}

void TestEventBufferBoundariesAndPatch()
{
    using namespace rmgk::replay;

    EventBuffer buf;
    constexpr std::size_t kSlab = EventBuffer::kSlabSize;

    // 1. Append ending exactly on a slab boundary.
    std::vector<std::uint8_t> exactSlab(kSlab, 0x33u);
    CHECK(buf.Append(exactSlab.data(), exactSlab.size()));
    CHECK(!buf.Failed());
    CHECK(buf.Size() == kSlab);

    // Follow-up append starts cleanly at slab 1 offset 0.
    const std::array<std::uint8_t, 4> nextFour = {0x11, 0x22, 0x33, 0x44};
    CHECK(buf.Append(nextFour.data(), nextFour.size()));
    CHECK(buf.Size() == kSlab + 4u);

    // 2. PatchS32At straddling slab 0 -> slab 1 boundary (offset kSlab - 2).
    buf.PatchS32At(kSlab - 2u, -42);

    // 3. PatchS32At out of range (including SIZE_MAX wraparound) is a no-op.
    buf.PatchS32At(buf.Size() - 3u, 0x11111111);
    buf.PatchS32At(buf.Size(), 0x22222222);
    buf.PatchS32At(buf.Size() + 10u, 0x33333333);
    buf.PatchS32At(std::numeric_limits<std::size_t>::max(), 0x44444444);

    const auto flat1 = buf.CopyToVector();
    CHECK(flat1.size() == kSlab + 4u);
    CHECK(ReadLeS32(flat1.data() + kSlab - 2u) == -42);
    CHECK(flat1[kSlab + 2u] == 0x33u && flat1[kSlab + 3u] == 0x44u);

    // 4. TruncateTo larger than Size() is a no-op.
    buf.TruncateTo(buf.Size() + 100u);
    CHECK(buf.Size() == kSlab + 4u);

    // 5. TruncateTo back across slab boundary and reuse slabs cleanly.
    buf.TruncateTo(kSlab - 6u);
    CHECK(buf.Size() == kSlab - 6u);
    const std::array<std::uint8_t, 10> fresh = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    CHECK(buf.Append(fresh.data(), fresh.size()));
    const auto flat2 = buf.CopyToVector();
    CHECK(flat2.size() == kSlab + 4u);
    CHECK(flat2[kSlab - 7u] == 0x33u);
    for (std::size_t i = 0; i < fresh.size(); ++i)
    {
        CHECK(flat2[kSlab - 6u + i] == fresh[i]);
    }
}

void TestEventBufferBadAllocRollback()
{
    using namespace rmgk::replay;

    constexpr std::size_t kSlab = EventBuffer::kSlabSize;
    g_SlabsRemainingBeforeFail = 1; // Allow slab 0, fail slab 1 with bad_alloc.
    EventBuffer buf(&FailingSlabAllocator);

    std::vector<std::uint8_t> head(kSlab - 2u, 0x5Au);
    CHECK(buf.Append(head.data(), head.size()));
    CHECK(!buf.Failed());
    CHECK(buf.Size() == kSlab - 2u);

    // Cross-slab append partially writes 2 bytes into slab 0, then throws allocating slab 1.
    // Must catch bad_alloc, set sticky Failed(), and roll Size() back to kSlab - 2.
    const std::array<std::uint8_t, 8> straddle = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(!buf.Append(straddle.data(), straddle.size()));
    CHECK(buf.Failed());
    CHECK(buf.Size() == kSlab - 2u);

    // Subsequent appends stay rejected while Failed().
    const std::uint8_t oneByte = 0xFFu;
    CHECK(!buf.Append(&oneByte, 1u));
    CHECK(buf.Size() == kSlab - 2u);

    // Clear() resets Failed() and retains slab 0 for reuse.
    buf.Clear();
    CHECK(!buf.Failed());
    CHECK(buf.Size() == 0u);
    CHECK(buf.Append(&oneByte, 1u));
    CHECK(buf.Size() == 1u);
}
} // namespace

int main()
{
    TestFileHeaderAndGoodNameBounds();
    TestUtf8Sanitization();
    TestByteWriterStickyOverflow();
    TestEventBufferBoundariesAndPatch();
    TestEventBufferBadAllocRollback();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_rmgr_format_and_buffer: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_rmgr_format_and_buffer: all checks passed\n");
    return EXIT_SUCCESS;
}
