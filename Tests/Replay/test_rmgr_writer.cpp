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

#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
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

void TestCoreEventsAndPayloads()
{
    using namespace rmgk::replay;

    RmgrWriter writer;
    const std::array<EventPayloadEntry, 2> ext = {{
        {0x04, 62},
        {0x08, 99},
    }};
    CHECK(writer.WriteEventPayloads(ext));

    MatchStartData start;
    start.playerNames = {"P1", "P2", "", "CPU"};
    start.slotType = {SlotType::Human, SlotType::Human, SlotType::Empty, SlotType::Cpu};
    CHECK(writer.WriteMatchStart(start));

    SessionSettingsData sess;
    sess.countPerOp = 1;
    sess.countPerOpDenomPot = 2;
    sess.siDmaDuration = -1;
    sess.expansionPak = 1;
    sess.saveType = 2;
    sess.randomizeInterrupt = 0;
    sess.saveSource = 1;
    CHECK(writer.WriteSessionSettings(sess));

    CheatCodeData cheat;
    cheat.frame = 0;
    cheat.cheatIndex = kCheatIndexNone;
    cheat.address = 0x80123456u;
    cheat.value = 0x0000ABCDu;
    CHECK(writer.WriteCheatCode(cheat));

    InputFrameData input;
    input.frame = 0;
    input.port = 1;
    input.buttons = 0xA010u;
    input.stickX = -80;
    input.stickY = 79;
    const auto inputOff = writer.WriteInputFrame(input);
    CHECK(inputOff.has_value());
    writer.PatchS32At(*inputOff, -392);

    MatchEndData end;
    end.finalFrame = -1;
    end.endReason = 0;
    CHECK(writer.WriteMatchEnd(end));
    CHECK(!writer.Failed());

    const std::vector<std::uint8_t> stream = writer.CopyBytes();

    // EventPayloads: 1 (code) + 1 (count=8) + 8*3 = 26 bytes.
    std::size_t off = 0;
    CHECK(stream[off] == static_cast<std::uint8_t>(CoreEventCode::EventPayloads));
    CHECK(stream[off + 1] == 8u);
    CHECK(stream[off + 2] == 0x02u && ReadLe16(stream.data() + off + 3) == 132u);
    CHECK(stream[off + 5] == 0x03u && ReadLe16(stream.data() + off + 6) == 9u);
    CHECK(stream[off + 8] == 0x05u && ReadLe16(stream.data() + off + 9) == 5u);
    CHECK(stream[off + 11] == 0x0Au && ReadLe16(stream.data() + off + 12) == 16u);
    CHECK(stream[off + 14] == 0x0Bu && ReadLe16(stream.data() + off + 15) == 14u);
    CHECK(stream[off + 17] == 0x0Eu && ReadLe16(stream.data() + off + 18) == 272u);
    CHECK(stream[off + 20] == 0x04u && ReadLe16(stream.data() + off + 21) == 62u);
    CHECK(stream[off + 23] == 0x08u && ReadLe16(stream.data() + off + 24) == 99u);
    off += 26u;

    // MatchStart (1 + 132)
    CHECK(stream[off] == 0x02u);
    const std::size_t startOff = off + 1u;
    CHECK(std::memcmp(stream.data() + startOff, "P1\0", 3) == 0);
    CHECK(std::memcmp(stream.data() + startOff + 32, "P2\0", 3) == 0);
    CHECK(stream[startOff + 64] == 0u);
    CHECK(std::memcmp(stream.data() + startOff + 96, "CPU\0", 4) == 0);
    CHECK(stream[startOff + 0x80] == 0u);
    CHECK(stream[startOff + 0x81] == 0u);
    CHECK(stream[startOff + 0x82] == 2u);
    CHECK(stream[startOff + 0x83] == 1u);
    off += 1u + kMatchStartPayloadSize;

    // SessionSettings (1 + 16)
    CHECK(stream[off] == 0x0Au);
    const std::size_t sessOff = off + 1u;
    CHECK(ReadLe32(stream.data() + sessOff + 0x00) == 1u);
    CHECK(ReadLe32(stream.data() + sessOff + 0x04) == 2u);
    CHECK(ReadLeS32(stream.data() + sessOff + 0x08) == -1);
    CHECK(stream[sessOff + 0x0C] == 1u);
    CHECK(stream[sessOff + 0x0D] == 2u);
    CHECK(stream[sessOff + 0x0E] == 0u);
    CHECK(stream[sessOff + 0x0F] == 1u);
    off += 1u + kSessionSettingsPayloadSize;

    // CheatCode (1 + 14)
    CHECK(stream[off] == 0x0Bu);
    const std::size_t cheatOff = off + 1u;
    CHECK(ReadLeS32(stream.data() + cheatOff + 0x00) == 0);
    CHECK(ReadLe16(stream.data() + cheatOff + 0x04) == 0xFFFFu);
    CHECK(ReadLe32(stream.data() + cheatOff + 0x06) == 0x80123456u);
    CHECK(ReadLe32(stream.data() + cheatOff + 0x0A) == 0x0000ABCDu);
    off += 1u + kCheatCodePayloadSize;

    // InputFrame (1 + 9, patched to -392)
    CHECK(stream[off] == 0x03u);
    CHECK(*inputOff == off + 1u);
    CHECK(ReadLeS32(stream.data() + *inputOff + 0x00) == -392);
    CHECK(stream[*inputOff + 0x04] == 1u);
    CHECK(ReadLe16(stream.data() + *inputOff + 0x05) == 0xA010u);
    CHECK(static_cast<std::int8_t>(stream[*inputOff + 0x07]) == -80);
    CHECK(static_cast<std::int8_t>(stream[*inputOff + 0x08]) == 79);
    off += 1u + kInputFramePayloadSize;

    // MatchEnd (1 + 5)
    CHECK(stream[off] == 0x05u);
    CHECK(ReadLeS32(stream.data() + off + 1u + 0x00) == -1);
    CHECK(stream[off + 1u + 0x04] == 0u);
    off += 1u + kMatchEndPayloadSize;
    CHECK(off == stream.size());
}

void TestEventPayloadsValidation()
{
    using namespace rmgk::replay;

    // 1. More than 249 extension entries (6 + 250 = 256 > uint8_t max 255) must fail.
    std::vector<EventPayloadEntry> tooMany;
    for (int i = 0; i < 250; ++i)
    {
        tooMany.push_back({static_cast<std::uint8_t>(0x10 + (i % 200)), 4u});
    }
    RmgrWriter w1;
    CHECK(!w1.WriteEventPayloads(tooMany));
    CHECK(w1.Failed());
    CHECK(w1.BufferSize() == 0u);

    // 2. Self-listing code 0x01 must fail.
    RmgrWriter w2;
    const std::array<EventPayloadEntry, 1> selfCode = {{{0x01, 4u}}};
    CHECK(!w2.WriteEventPayloads(selfCode));
    CHECK(w2.Failed());
    CHECK(w2.BufferSize() == 0u);

    // 3. Duplicate core code (0x02 MatchStart) must fail.
    RmgrWriter w3;
    const std::array<EventPayloadEntry, 1> dupCore = {{{0x02, 132u}}};
    CHECK(!w3.WriteEventPayloads(dupCore));
    CHECK(w3.Failed());
    CHECK(w3.BufferSize() == 0u);

    // 4. Duplicate extension code must fail.
    RmgrWriter w4;
    const std::array<EventPayloadEntry, 2> dupExt = {{{0x42, 8u}, {0x42, 12u}}};
    CHECK(!w4.WriteEventPayloads(dupExt));
    CHECK(w4.Failed());
    CHECK(w4.BufferSize() == 0u);
}

void TestWriteRawEvent()
{
    using namespace rmgk::replay;

    RmgrWriter w;
    const std::array<std::uint8_t, 6> payload = {0x00, 0x00, 0x00, 0x00, 0xBE, 0xEF};
    const auto off = w.WriteRawEvent(0x0Cu, payload.data(), payload.size());
    CHECK(off.has_value());
    CHECK(*off == 1u);
    w.PatchS32At(*off, -7);

    const auto bytes = w.CopyBytes();
    CHECK(bytes.size() == 7u);
    CHECK(bytes[0] == 0x0Cu);
    CHECK(ReadLeS32(bytes.data() + 1u) == -7);
    CHECK(bytes[5] == 0xBEu && bytes[6] == 0xEFu);
}

void TestSaveDataLiteralUnswizzleAndTail()
{
    using namespace rmgk::replay;

    // 1. Empty save -> one 273-byte event, totalSize=0, offset=0, all-zero data.
    RmgrWriter w;
    CHECK(w.WriteSaveData({SaveKind::Eeprom, {}}, 0));
    const auto emptyStream = w.CopyBytes();
    CHECK(emptyStream.size() == 1u + kSaveDataPayloadSize);
    CHECK(emptyStream[0] == 0x0Eu);
    CHECK(ReadLeS32(emptyStream.data() + 1u) == 0);
    CHECK(emptyStream[5] == static_cast<std::uint8_t>(SaveKind::Eeprom));
    CHECK(ReadLe32(emptyStream.data() + 9u) == 0u);
    CHECK(ReadLe32(emptyStream.data() + 13u) == 0u);
    for (std::size_t i = 1u + kSaveDataHeaderSize; i < emptyStream.size(); ++i)
    {
        CHECK(emptyStream[i] == 0u);
    }

    // 2. EEPROM (SaveKind::Eeprom): verbatim order across 2 chunks (512 bytes).
    RawSaveKind eeprom{SaveKind::Eeprom, std::vector<std::uint8_t>(512u)};
    for (std::size_t i = 0; i < 512u; ++i)
    {
        eeprom.bytes[i] = static_cast<std::uint8_t>((i * 7u + 3u) & 0xFFu);
    }
    w.Reset();
    CHECK(w.WriteSaveData(eeprom, 12));
    const auto eepStream = w.CopyBytes();
    CHECK(eepStream.size() == 2u * (1u + kSaveDataPayloadSize));
    CHECK(ReadLeS32(eepStream.data() + 1u) == 12);
    CHECK(ReadLe32(eepStream.data() + 9u) == 512u);
    CHECK(ReadLe32(eepStream.data() + 13u) == 0u);
    CHECK(std::memcmp(eepStream.data() + 1u + kSaveDataHeaderSize, eeprom.bytes.data(), 256u) == 0);
    const std::size_t chunk2 = 1u + kSaveDataPayloadSize;
    CHECK(ReadLe32(eepStream.data() + chunk2 + 13u) == 256u);
    CHECK(std::memcmp(eepStream.data() + chunk2 + 1u + kSaveDataHeaderSize, eeprom.bytes.data() + 256u, 256u) == 0);

    // 3. SRAM literal bytes (unswizzle derived from SaveKind::Sram, no formula reuse):
    //    LE host words {04,03,02,01}, {08,07,06,05} -> cart {01,02,03,04}, {05,06,07,08}.
    if constexpr (std::endian::native == std::endian::little)
    {
        w.Reset();
        const RawSaveKind sram{SaveKind::Sram, {0x04, 0x03, 0x02, 0x01, 0x08, 0x07, 0x06, 0x05}};
        CHECK(w.WriteSaveData(sram, 0));
        const auto sramStream = w.CopyBytes();
        const std::array<std::uint8_t, 8> expectedCart = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
        CHECK(sramStream.size() == 1u + kSaveDataPayloadSize);
        CHECK(sramStream[5] == static_cast<std::uint8_t>(SaveKind::Sram));
        CHECK(ReadLe32(sramStream.data() + 9u) == 8u);
        CHECK(std::memcmp(sramStream.data() + 1u + kSaveDataHeaderSize, expectedCart.data(), 8u) == 0);
        for (std::size_t i = 8u; i < kSaveDataChunkSize; ++i)
        {
            CHECK(sramStream[1u + kSaveDataHeaderSize + i] == 0u);
        }

        // 4. FlashRAM also derives unswizzle from SaveKind::FlashRam, plus non-4-multiple tail (7 bytes):
        //    bytes [4,5,6] = {0x11, 0x22, 0x33} -> idx 4^3=7 (OOB->0x00), 5^3=6 (0x33), 6^3=5 (0x22).
        w.Reset();
        const RawSaveKind flashTail{SaveKind::FlashRam, {0x04, 0x03, 0x02, 0x01, 0x11, 0x22, 0x33}};
        CHECK(w.WriteSaveData(flashTail, 0));
        const auto flashStream = w.CopyBytes();
        const std::array<std::uint8_t, 7> expectedTail = {0x01, 0x02, 0x03, 0x04, 0x00, 0x33, 0x22};
        CHECK(flashStream[5] == static_cast<std::uint8_t>(SaveKind::FlashRam));
        CHECK(ReadLe32(flashStream.data() + 9u) == 7u);
        CHECK(std::memcmp(flashStream.data() + 1u + kSaveDataHeaderSize, expectedTail.data(), 7u) == 0);
        CHECK(flashStream[1u + kSaveDataHeaderSize + 7u] == 0u);
    }
}

void TestWriteRawEventBadAllocRollback()
{
    using namespace rmgk::replay;

    constexpr std::size_t kSlab = EventBuffer::kSlabSize;
    g_SlabsRemainingBeforeFail = 1; // Allow slab 0 only; slab 1 throws bad_alloc.
    RmgrWriter w(&FailingSlabAllocator);

    // Fill slab 0 to exactly kSlab - 1 bytes (1 + (kSlab - 2) bytes).
    std::vector<std::uint8_t> fillPayload(kSlab - 2u, 0x77u);
    CHECK(w.WriteRawEvent(0x40u, fillPayload.data(), fillPayload.size()).has_value());
    CHECK(w.BufferSize() == kSlab - 1u);

    // Next WriteRawEvent: 1-byte code fits at slab 0's last byte, then 4-byte payload
    // throws allocating slab 1. Must roll back BOTH payload and code byte!
    const std::array<std::uint8_t, 4> payload = {1, 2, 3, 4};
    CHECK(!w.WriteRawEvent(0x0Cu, payload.data(), payload.size()).has_value());
    CHECK(w.Failed());
    CHECK(w.BufferSize() == kSlab - 1u);
}
} // namespace

int main()
{
    TestCoreEventsAndPayloads();
    TestEventPayloadsValidation();
    TestWriteRawEvent();
    TestSaveDataLiteralUnswizzleAndTail();
    TestWriteRawEventBadAllocRollback();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_rmgr_writer: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_rmgr_writer: all checks passed\n");
    return EXIT_SUCCESS;
}
