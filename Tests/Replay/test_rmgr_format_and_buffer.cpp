#include "Replay/EventBuffer.hpp"
#include "Replay/RmgrFormat.hpp"
#include "Replay/TestAllocFail.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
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

void TestFileHeaderAndGoodNameBounds()
{
    using namespace rmgk::replay;

    HeaderInfo info;
    info.familyVersion = 5;
    info.gameFamily = "smash64";
    info.goodName = "Super Smash Bros. (U) [!]";
    info.clientName = "RMG-K v0.9.16";
    info.recordedAtEpochMillis = 1796157856283ull;
    for (std::size_t i = 0; i < info.fileId.size(); ++i)
    {
        info.fileId[i] = static_cast<std::uint8_t>(0xA0u + i);
    }

    const auto hdr = SerializeHeader(info, 0x123456u, 0x00ABCDu);
    CHECK(hdr.size() == 152u);
    CHECK(std::memcmp(hdr.data(), "RMGR", 4) == 0);
    CHECK(hdr[0x04] == 7u);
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
    CHECK(std::memcmp(hdr.data() + 0x88, info.fileId.data(), 16) == 0);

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

void TestGenerateFileId()
{
    using namespace rmgk::replay;

    const auto a = GenerateFileId();
    const auto b = GenerateFileId();
    bool nonZero = false;
    for (const std::uint8_t byte : a) { nonZero = nonZero || byte != 0u; }
    CHECK(nonZero);
    CHECK((a[6] >> 4) == 4u);      // version 4
    CHECK((a[8] & 0xC0u) == 0x80u); // RFC 4122 variant
    CHECK((b[6] >> 4) == 4u);
    CHECK((b[8] & 0xC0u) == 0x80u);
    CHECK(a != b);

    // Fallback path (used when std::random_device throws).
    const auto c = GenerateFileIdFallback();
    const auto d = GenerateFileIdFallback();
    CHECK((c[6] >> 4) == 4u && (c[8] & 0xC0u) == 0x80u);
    CHECK((d[6] >> 4) == 4u && (d[8] & 0xC0u) == 0x80u);
    CHECK(c != d);
    bool cNonZero = false;
    for (const std::uint8_t byte : c) { cNonZero = cNonZero || byte != 0u; }
    CHECK(cNonZero);
}

void TestUtf8Sanitization()
{
    using namespace rmgk::replay;

    const std::string valid = "A\xC3\xA9\xE6\x97\xA5\xF0\x9F\x8E\xAE";
    std::array<std::uint8_t, 12> full{};
    WriteFixedUtf8(full.data(), full.size(), valid);
    CHECK(std::memcmp(full.data(), valid.data(), valid.size()) == 0);
    CHECK(full[10] == 0u && full[11] == 0u);

    std::array<std::uint8_t, 8> truncated{};
    WriteFixedUtf8(truncated.data(), truncated.size(), valid);
    CHECK(std::memcmp(truncated.data(), valid.data(), 6) == 0);
    CHECK(truncated[6] == 0u && truncated[7] == 0u);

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

    w.WriteU32(0xDEADBEEFu);
    CHECK(!w.Ok());
    CHECK(w.Written() == 2u);

    w.WriteU8(0x99u);
    CHECK(!w.Ok());
    CHECK(w.Written() == 2u);
    CHECK(buf[0] == 0x34u && buf[1] == 0x12u && buf[2] == 0xCCu && buf[3] == 0xCCu);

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
    CHECK(buf.PatchS32At(kSlab - 2u, -42));
    CHECK(!buf.Failed());

    const auto flat1 = buf.CopyToVector();
    CHECK(flat1.size() == kSlab + 4u);
    CHECK(ReadLeS32(flat1.data() + kSlab - 2u) == -42);
    CHECK(flat1[kSlab + 2u] == 0x33u && flat1[kSlab + 3u] == 0x44u);

    // 3. TruncateTo larger than Size() is a no-op; smaller truncates across slab boundary.
    buf.TruncateTo(buf.Size() + 100u);
    CHECK(buf.Size() == kSlab + 4u);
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

    // 4. PatchS32At out of range (including SIZE_MAX wraparound) marks Failed() without corrupting bytes.
    for (std::size_t badOffset : {
             std::size_t{5},
             std::size_t{8},
             std::size_t{100},
             std::numeric_limits<std::size_t>::max(),
         })
    {
        EventBuffer b;
        const std::array<std::uint8_t, 8> init = {1, 2, 3, 4, 5, 6, 7, 8};
        CHECK(b.Append(init.data(), init.size()));
        CHECK(!b.PatchS32At(badOffset, 0x11223344));
        CHECK(b.Failed());
        const auto after = b.CopyToVector();
        CHECK(after.size() == 8u && std::memcmp(after.data(), init.data(), 8u) == 0);
        // PatchS32At after a prior failure also returns false without mutating bytes.
        CHECK(!b.PatchS32At(0u, 0x55667788));
        const auto after2 = b.CopyToVector();
        CHECK(std::memcmp(after2.data(), init.data(), 8u) == 0);
    }
}

void TestEventBufferBadAllocRollback()
{
    using namespace rmgk::replay;

    constexpr std::size_t kSlab = EventBuffer::kSlabSize;
    std::vector<std::uint8_t> head(kSlab - 2u, 0x5Au);

    EventBuffer buf;
    rmgk::replay::test::SetAllocFailureCountdown(1, kSlab); // Allow slab 0, fail slab 1 with bad_alloc.
    CHECK(buf.Append(head.data(), head.size()));
    CHECK(!buf.Failed());
    CHECK(buf.Size() == kSlab - 2u);

    // Cross-slab append writes 2 bytes into slab 0, then throws allocating slab 1.
    // Must catch bad_alloc, set sticky Failed(), and roll Size() back to kSlab - 2.
    const std::array<std::uint8_t, 8> straddle = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(!buf.Append(straddle.data(), straddle.size()));
    CHECK(buf.Failed());
    CHECK(buf.Size() == kSlab - 2u);
    rmgk::replay::test::SetAllocFailureCountdown(-1);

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
    TestGenerateFileId();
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
