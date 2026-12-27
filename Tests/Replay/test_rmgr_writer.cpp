#include "Replay/RmgrWriter.hpp"
#include "Replay/TestAllocFail.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
    sess.gfxPlugin = MakePluginId("mupen64plus-video-GLideN64.so");
    sess.rspPlugin = MakePluginId("C:\\plugins\\mupen64plus-rsp-hle.dll");
    sess.frameBufferEmulation = kFbEmulationOn;
    CHECK(writer.WriteSessionSettings(sess));

    CheatCodeData cheat;
    cheat.frame = 0;
    cheat.cheatIndex = kCheatIndexNone;
    cheat.address = 0x80123456u;
    cheat.value = 0x0000ABCDu;
    CHECK(writer.WriteCheatCode(cheat));

    InputFrameData input;
    input.frame = -392;
    input.port = 1;
    input.buttons = 0xA010u;
    input.stickX = -80;
    input.stickY = 79;
    CHECK(writer.WriteInputFrame(input));

    MatchEndData end;
    end.finalFrame = -1;
    end.endReason = MatchEndReason::Normal;
    CHECK(writer.WriteMatchEnd(end));
    CHECK(!writer.Failed());

    const std::vector<std::uint8_t> stream = writer.CopyBytes();

    // EventPayloads: 1 (code) + 1 (count=9) + 9*3 = 29 bytes.
    std::size_t off = 0;
    CHECK(stream[off] == static_cast<std::uint8_t>(CoreEventCode::EventPayloads));
    CHECK(stream[off + 1] == 9u);
    CHECK(stream[off + 2] == 0x02u && ReadLe16(stream.data() + off + 3) == 132u);
    CHECK(stream[off + 5] == 0x03u && ReadLe16(stream.data() + off + 6) == 9u);
    CHECK(stream[off + 8] == 0x05u && ReadLe16(stream.data() + off + 9) == 5u);
    CHECK(stream[off + 11] == 0x0Au && ReadLe16(stream.data() + off + 12) == 81u);
    CHECK(stream[off + 14] == 0x0Bu && ReadLe16(stream.data() + off + 15) == 14u);
    CHECK(stream[off + 17] == 0x0Eu && ReadLe16(stream.data() + off + 18) == 272u);
    CHECK(stream[off + 20] == 0x10u && ReadLe16(stream.data() + off + 21) == 300u);
    CHECK(stream[off + 23] == 0x04u && ReadLe16(stream.data() + off + 24) == 62u);
    CHECK(stream[off + 26] == 0x08u && ReadLe16(stream.data() + off + 27) == 99u);
    off += 29u;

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

    // SessionSettings (1 + 81)
    CHECK(stream[off] == 0x0Au);
    const std::size_t sessOff = off + 1u;
    CHECK(ReadLe32(stream.data() + sessOff + 0x00) == 1u);
    CHECK(ReadLe32(stream.data() + sessOff + 0x04) == 2u);
    CHECK(ReadLeS32(stream.data() + sessOff + 0x08) == -1);
    CHECK(stream[sessOff + 0x0C] == 1u);
    CHECK(stream[sessOff + 0x0D] == 2u);
    CHECK(stream[sessOff + 0x0E] == 0u);
    CHECK(stream[sessOff + 0x0F] == 1u);
    // golden bytes of the appended diagnostic fields
    static_assert(kSessionSettingsPayloadSize == 0x51);
    CHECK(std::memcmp(stream.data() + sessOff + 0x10, "mupen64plus-video-GLideN64\0\0\0\0\0\0", 32) == 0);
    CHECK(std::memcmp(stream.data() + sessOff + 0x30, "mupen64plus-rsp-hle", 19) == 0);
    for (std::size_t i = 0x30 + 19; i < 0x50; ++i) { CHECK(stream[sessOff + i] == 0u); }
    CHECK(stream[sessOff + 0x50] == 1u);
    off += 1u + kSessionSettingsPayloadSize;

    // CheatCode (1 + 14)
    CHECK(stream[off] == 0x0Bu);
    const std::size_t cheatOff = off + 1u;
    CHECK(ReadLeS32(stream.data() + cheatOff + 0x00) == 0);
    CHECK(ReadLe16(stream.data() + cheatOff + 0x04) == 0xFFFFu);
    CHECK(ReadLe32(stream.data() + cheatOff + 0x06) == 0x80123456u);
    CHECK(ReadLe32(stream.data() + cheatOff + 0x0A) == 0x0000ABCDu);
    off += 1u + kCheatCodePayloadSize;

    // InputFrame (1 + 9)
    CHECK(stream[off] == 0x03u);
    const std::size_t inputOff = off + 1u;
    CHECK(ReadLeS32(stream.data() + inputOff + 0x00) == -392);
    CHECK(stream[inputOff + 0x04] == 1u);
    CHECK(ReadLe16(stream.data() + inputOff + 0x05) == 0xA010u);
    CHECK(static_cast<std::int8_t>(stream[inputOff + 0x07]) == -80);
    CHECK(static_cast<std::int8_t>(stream[inputOff + 0x08]) == 79);
    off += 1u + kInputFramePayloadSize;

    // MatchEnd (1 + 5)
    CHECK(stream[off] == 0x05u);
    CHECK(ReadLeS32(stream.data() + off + 1u + 0x00) == -1);
    CHECK(stream[off + 1u + 0x04] == 1u);
    off += 1u + kMatchEndPayloadSize;
    CHECK(off == stream.size());
}

void TestPluginIdAndFbMapping()
{
    using namespace rmgk::replay;
    auto str = [](const std::array<std::uint8_t, kPluginIdSize>& id)
    { return std::string(reinterpret_cast<const char*>(id.data()), kPluginIdSize); };
    auto padded = [](std::string s) { s.resize(kPluginIdSize, '\0'); return s; };

    // the same id from the Windows and the Linux file name
    CHECK(str(MakePluginId("mupen64plus-video-GLideN64.dll")) == padded("mupen64plus-video-GLideN64"));
    CHECK(str(MakePluginId("mupen64plus-video-GLideN64.so")) == padded("mupen64plus-video-GLideN64"));
    CHECK(str(MakePluginId("MUPEN64PLUS-RSP-HLE.DLL")) == padded("MUPEN64PLUS-RSP-HLE"));
    CHECK(str(MakePluginId("libfoo.dylib")) == padded("libfoo"));
    // directories of either kind are dropped
    CHECK(str(MakePluginId("/usr/lib/RMG/Plugin/GFX/mupen64plus-video-parallel.so")) == padded("mupen64plus-video-parallel"));
    CHECK(str(MakePluginId("C:\\RMG\\Plugin\\mupen64plus-rsp-cxd4.dll")) == padded("mupen64plus-rsp-cxd4"));
    // only a known platform extension is removed, and a name that is just one stays
    CHECK(str(MakePluginId("plugin.v2")) == padded("plugin.v2"));
    CHECK(str(MakePluginId(".so")) == padded(".so"));
    CHECK(str(MakePluginId("dir/")) == padded(""));
    CHECK(str(MakePluginId("")) == padded(""));
    // a multi-byte character that would straddle byte 32 is dropped whole
    {
        // 31 ASCII bytes, then U+00E9 (2 bytes): byte 32 would be half a character
        const auto id = MakePluginId(std::string(31, 'a') + "\xC3\xA9.so");
        CHECK(str(id) == std::string(31, 'a') + std::string(1, '\0'));
        // 30 ASCII bytes, then the 2-byte character fits exactly
        const auto id2 = MakePluginId(std::string(30, 'a') + "\xC3\xA9.so");
        CHECK(str(id2) == std::string(30, 'a') + "\xC3\xA9");
    }
    // exactly 32 bytes fills the field, with no terminator
    CHECK(str(MakePluginId("mupen64plus-video-angrylion-plus.so")) == "mupen64plus-video-angrylion-plus");
    // longer names are cut at 32 bytes
    CHECK(str(MakePluginId("0123456789012345678901234567890123456789.dll")) == "01234567890123456789012345678901");

    CHECK(FrameBufferEmulationByte(0) == kFbEmulationOff);
    CHECK(FrameBufferEmulationByte(1) == kFbEmulationOn);
    CHECK(FrameBufferEmulationByte(7) == kFbEmulationOn);
    CHECK(FrameBufferEmulationByte(-1) == kFbEmulationUnknown);
    CHECK(kFbEmulationUnknown == 0xFFu);
    // an unset SessionSettingsData says unknown, not off
    CHECK(SessionSettingsData{}.frameBufferEmulation == kFbEmulationUnknown);
}

void TestValidationErrors()
{
    using namespace rmgk::replay;

    // 1. Maximum 248 distinct non-core codes (count == 255) succeeds.
    std::vector<EventPayloadEntry> maxExt;
    for (int code = 0; code <= 255; ++code)
    {
        const auto c = static_cast<std::uint8_t>(code);
        if (c == 0x01u || c == 0x02u || c == 0x03u || c == 0x05u ||
            c == 0x0Au || c == 0x0Bu || c == 0x0Eu || c == 0x10u)
        {
            continue;
        }
        maxExt.push_back({c, 4u});
    }
    CHECK(maxExt.size() == 248u);
    RmgrWriter wMax;
    CHECK(wMax.WriteEventPayloads(maxExt));
    const auto maxBytes = wMax.CopyBytes();
    CHECK(maxBytes.size() == 2u + 255u * 3u);
    CHECK(maxBytes[1] == 255u);

    // 2. Second EventPayloads call in the same match is rejected.
    CHECK(!wMax.WriteEventPayloads({}));
    CHECK(wMax.Failed());
    CHECK(wMax.CopyBytes().size() == maxBytes.size());

    // 3. Self-listing code 0x01, duplicate core code, and duplicate extension code all fail.
    const std::array<std::vector<EventPayloadEntry>, 3> badTables = {{
        {{0x01, 4u}},
        {{0x02, 132u}},
        {{0x42, 8u}, {0x42, 12u}},
    }};
    for (const auto& table : badTables)
    {
        RmgrWriter w;
        CHECK(!w.WriteEventPayloads(table));
        CHECK(w.Failed());
        CHECK(w.CopyBytes().empty());
    }

    // 4. InputFrame port > 3 is rejected.
    RmgrWriter wPort;
    InputFrameData badInput;
    badInput.port = 4u;
    CHECK(!wPort.WriteInputFrame(badInput));
    CHECK(wPort.Failed());
    CHECK(wPort.CopyBytes().empty());
}

void TestRomPatch()
{
    using namespace rmgk::replay;

    const std::string id(32u, 'i');
    const std::string param(256u, 'p');
    RmgrWriter w;
    CHECK(w.WriteRomPatch({RomPatchKind::GameFix, 0xA1B2C3D4E5F60718ull, {}, {}, 5u}));
    CHECK(w.WriteRomPatch({RomPatchKind::GameOption, 0x1122334455667788ull, id, param, 0u}));
    const std::vector<std::uint8_t> bytes = w.CopyBytes();
    CHECK(bytes.size() == 2u * 301u);
    if (bytes.size() == 602u)
    {
        CHECK(bytes[0] == 0x10u && bytes[1] == 1u && bytes[2] == 5u && bytes[3] == 0u && bytes[4] == 0u);
        CHECK(bytes[5] == 0x18u && bytes[12] == 0xA1u); // u64, little-endian
        CHECK(std::all_of(bytes.begin() + 13, bytes.begin() + 301, [](std::uint8_t b) { return b == 0u; }));
        CHECK(bytes[301] == 0x10u && bytes[302] == 2u && bytes[303] == 0u);
        CHECK(bytes[306] == 0x88u && bytes[313] == 0x11u);
        // ids and codes of the full length are kept whole
        CHECK(std::equal(id.begin(), id.end(), bytes.begin() + 314));
        CHECK(std::equal(param.begin(), param.end(), bytes.begin() + 346));
    }

    // One that doesn't fit is refused rather than cut.
    CHECK(!w.WriteRomPatch({RomPatchKind::GameOption, 0u, id + "x", {}, 0u}));
    CHECK(w.Failed() && w.Size() == 602u);
    w.Reset();
    CHECK(!w.WriteRomPatch({RomPatchKind::GameOption, 0u, "ok", param + "x", 0u}));
}

void TestSaveDataLiteralUnswizzleAndValidation()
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

    // 2. EEPROM: verbatim order across 2 chunks (512 bytes).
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

    // 3. SRAM & FlashRAM literal bytes (unswizzle derived from SaveKind, no formula reuse):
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

        w.Reset();
        const RawSaveKind flash{SaveKind::FlashRam, {0xDD, 0xCC, 0xBB, 0xAA}};
        CHECK(w.WriteSaveData(flash, 0));
        const auto flashStream = w.CopyBytes();
        const std::array<std::uint8_t, 4> expectedFlash = {0xAA, 0xBB, 0xCC, 0xDD};
        CHECK(flashStream[5] == static_cast<std::uint8_t>(SaveKind::FlashRam));
        CHECK(std::memcmp(flashStream.data() + 1u + kSaveDataHeaderSize, expectedFlash.data(), 4u) == 0);
    }

    // 4. Non-multiple-of-4 SRAM and FlashRAM sizes must be rejected without writing.
    for (SaveKind kind : {SaveKind::Sram, SaveKind::FlashRam})
    {
        RmgrWriter wBad;
        CHECK(!wBad.WriteSaveData({kind, {1, 2, 3, 4, 5}}, 0));
        CHECK(wBad.Failed());
        CHECK(wBad.CopyBytes().empty());
    }
}

void TestBadAllocRollbacks()
{
    using namespace rmgk::replay;

    constexpr std::size_t kSlab = EventBuffer::kSlabSize;

    // 1. Mid-WriteRawEvent rollback: 1-byte code fits at kSlab - 1, payload triggers slab 1 bad_alloc.
    {
        RmgrWriter w;
        // Fill to kSlab - 1 (262,143) with MatchStart (1 + 132 = 133) and InputFrames (10 B each):
        // 262,143 - 133 = 262,010 = 26,201 * 10, exact.
        CHECK(w.WriteMatchStart(MatchStartData{}));
        for (int i = 0; i < 26201; ++i)
        {
            CHECK(w.WriteInputFrame({i, 0, 0, 0, 0}));
        }
        const auto before = w.CopyBytes();
        CHECK(before.size() == kSlab - 1u);

        test::SetAllocFailureCountdown(0, kSlab);
        CHECK(!w.WriteInputFrame({99999, 0, 0, 0, 0}));
        test::SetAllocFailureCountdown(-1);
        CHECK(w.Failed());
        CHECK(w.CopyBytes() == before);
    }

    // 2. Multi-chunk SaveData rollback: chunk 0 fits in slab 0, chunk 1 triggers slab 1 bad_alloc.
    {
        RmgrWriter w;
        // Fill slab 0 to leave 300 bytes free (enough for 1 chunk of 273 B, not 2 chunks of 546 B):
        // 262,144 - 300 = 261,844; 261,844 - 6 (MatchEnd) = 261,838;
        // 26,184 * 10 = 261,840 (leaves 304 bytes free in slab 0!).
        for (int i = 0; i < 26184; ++i)
        {
            CHECK(w.WriteInputFrame({i, 0, 0, 0, 0}));
        }
        const auto before = w.CopyBytes();
        CHECK(before.size() == kSlab - 304u);

        const RawSaveKind save512{SaveKind::Eeprom, std::vector<std::uint8_t>(512u, 0xABu)};
        test::SetAllocFailureCountdown(0, kSlab);
        CHECK(!w.WriteSaveData(save512, 0));
        test::SetAllocFailureCountdown(-1);
        CHECK(w.Failed());
        CHECK(w.CopyBytes() == before);
    }

    // 3. EventPayloads rollback: header + first entries fit in slab 0, later entry triggers slab 1 bad_alloc.
    {
        RmgrWriter w;
        // Fill slab 0 to leave 10 bytes free (EventPayloads needs 2 + 6*3 = 20 bytes).
        // 262,144 - 14 = 262,130 = 26,213 * 10 (leaves 14 bytes free in slab 0!).
        for (int i = 0; i < 26213; ++i)
        {
            CHECK(w.WriteInputFrame({i, 0, 0, 0, 0}));
        }
        const auto before = w.CopyBytes();
        CHECK(before.size() == kSlab - 14u);

        test::SetAllocFailureCountdown(0, kSlab);
        CHECK(!w.WriteEventPayloads({}));
        test::SetAllocFailureCountdown(-1);
        CHECK(w.Failed());
        CHECK(w.CopyBytes() == before);
    }
}

void TestDetachAndHasMatchEnd()
{
    using namespace rmgk::replay;

    EventBuffer buf;
    std::vector<std::uint8_t> data(EventBuffer::kSlabSize + 32u, 0x42u);
    CHECK(buf.Append(data.data(), data.size()));
    const auto detached = buf.Detach();
    CHECK(!detached.failed && detached.size == data.size());
    CHECK(buf.Size() == 0u && !buf.Failed());

    std::vector<std::uint8_t> reconstructed;
    detached.ForEachSlice([&](const std::uint8_t* p, std::size_t n) {
        reconstructed.insert(reconstructed.end(), p, p + n);
    });
    CHECK(reconstructed == data);

    // Detach() does not clear Failed(); only Clear() clears it.
    buf.MarkFailed();
    const auto failedDetached = buf.Detach();
    CHECK(failedDetached.failed && failedDetached.size == 0u);
    CHECK(buf.Failed());
    const std::array<std::uint8_t, 3> small = {1, 2, 3};
    CHECK(!buf.Append(small.data(), small.size()));
    buf.Clear();
    CHECK(!buf.Failed() && buf.Append(small.data(), small.size()));

    // RmgrWriter tracks MatchEnd across Detach() and Reset().
    RmgrWriter w;
    CHECK(w.WriteEventPayloads({}));
    const auto withoutEnd = w.Detach();
    CHECK(!withoutEnd.buffer.failed && withoutEnd.buffer.size > 0u && !withoutEnd.hasMatchEnd);

    CHECK(w.WriteEventPayloads({}));
    CHECK(w.WriteMatchEnd({10, MatchEndReason::Normal}));
    const auto withEnd = w.Detach();
    CHECK(!withEnd.buffer.failed && withEnd.buffer.size > 0u && withEnd.hasMatchEnd);

    // Failed writer stays failed across Detach() until Reset().
    CHECK(!w.WriteInputFrame({0, 99u, 0u, 0, 0}));
    CHECK(w.Failed());
    const auto failedStream = w.Detach();
    CHECK(failedStream.buffer.failed && failedStream.buffer.size == 0u && !failedStream.hasMatchEnd);
    CHECK(w.Failed());
    CHECK(!w.WriteEventPayloads({}));
    w.Reset();
    CHECK(!w.Failed() && w.WriteEventPayloads({}));
}

void TestTruncateToBoundariesAndRestoreDetached()
{
    using namespace rmgk::replay;

    const std::array<EventPayloadEntry, 1> ext = {{{0x40u, 4u}}};
    const std::array<std::uint8_t, 4> extPayload = {1, 2, 3, 4};

    // 1. Exact EventPayloads and MatchEnd boundaries.
    RmgrWriter w;
    CHECK(w.WriteEventPayloads(ext));
    const std::size_t epEnd = w.Size();
    CHECK(w.WriteExtensionEvent(0x40u, extPayload));
    const std::size_t beforeEnd = w.Size();
    CHECK(w.WriteMatchEnd({5, MatchEndReason::Normal}));
    const std::size_t meEnd = w.Size();
    CHECK(w.WriteExtensionEvent(0x40u, extPayload)); // trailing MatchResult-like event

    // Truncating back to meEnd keeps MatchEnd and EventPayloads intact.
    w.TruncateTo(meEnd);
    CHECK(w.Size() == meEnd);
    auto detachedAtMe = w.Detach();
    CHECK(detachedAtMe.hasMatchEnd && detachedAtMe.buffer.size == meEnd);

    // RestoreDetached restores slabs + extension table + MatchEnd offset with zero allocation.
    test::SetAllocFailureCountdown(0, 1u);
    w.RestoreDetached(std::move(detachedAtMe), ext);
    test::SetAllocFailureCountdown(-1);
    CHECK(w.Size() == meEnd && w.WriteExtensionEvent(0x40u, extPayload));

    // Truncating to meEnd - 1 (cutting into MatchEnd) clears hasMatchEnd while keeping EventPayloads.
    w.TruncateTo(meEnd - 1u);
    CHECK(w.Size() == meEnd - 1u);
    w.TruncateTo(beforeEnd);
    auto detachedNoEnd = w.Detach();
    CHECK(!detachedNoEnd.hasMatchEnd && detachedNoEnd.buffer.size == beforeEnd);
    w.RestoreDetached(std::move(detachedNoEnd), ext);
    CHECK(w.WriteExtensionEvent(0x40u, extPayload)); // EventPayloads still intact

    // Truncating to exact epEnd keeps EventPayloads & extension table intact.
    w.TruncateTo(epEnd);
    CHECK(w.Size() == epEnd && w.WriteExtensionEvent(0x40u, extPayload));

    // Truncating to epEnd - 1 clears EventPayloads and extension table (extension write must fail).
    w.TruncateTo(epEnd - 1u);
    CHECK(!w.WriteExtensionEvent(0x40u, extPayload) && w.Failed());

    // TruncateTo does NOT clear Failed(); only Reset() clears it.
    w.TruncateTo(0u);
    CHECK(w.Failed() && w.Size() == 0u);
    CHECK(!w.WriteEventPayloads(ext));
    w.Reset();
    CHECK(!w.Failed() && w.WriteEventPayloads(ext));

    // 2. Truncate across a 256 KiB slab boundary and DetachedBuffer::PatchS32At across slab boundary.
    w.Reset();
    CHECK(w.WriteEventPayloads(ext));
    const std::size_t afterEp = w.Size();
    const std::vector<std::uint8_t> bigSave(EventBuffer::kSlabSize + 512u, 0x77u);
    CHECK(w.WriteSaveDataView({SaveKind::Eeprom, bigSave}, 0));
    CHECK(w.Size() > EventBuffer::kSlabSize);
    w.TruncateTo(afterEp);
    CHECK(w.Size() == afterEp && !w.Failed());
    // Write InputFrame spanning a slab boundary after filling near kSlabSize - 2, then patch via DetachedBuffer.
    w.Reset();
    CHECK(w.WriteEventPayloads({}));
    while (w.Size() + 10u < EventBuffer::kSlabSize)
    {
        CHECK(w.WriteInputFrame({1, 0, 0, 0, 0}));
    }
    const std::size_t frameOffset = w.Size() + 1u;
    CHECK(w.WriteInputFrame({100, 0, 0, 0, 0}));
    CHECK(w.WriteMatchEnd({100, MatchEndReason::Normal}));
    auto detached = w.Detach();
    CHECK(detached.buffer.PatchS32At(frameOffset, -42));
    std::vector<std::uint8_t> flat;
    detached.buffer.ForEachSlice([&](const std::uint8_t* p, std::size_t n) {
        flat.insert(flat.end(), p, p + n);
    });
    const std::int32_t patched = static_cast<std::int32_t>(ReadLe32(flat.data() + frameOffset));
    CHECK(patched == -42);

    // 3. DetachedBuffer::PatchS32At exact 4-byte boundary checks (M26).
    const std::size_t dSize = detached.buffer.size;
    CHECK(detached.buffer.PatchS32At(dSize - 4u, 0x11223344)); // exact last 4 bytes succeed
    CHECK(!detached.buffer.failed);
    CHECK(!detached.buffer.PatchS32At(dSize - 3u, 0)); // 3 bytes left -> fails & sets failed
    CHECK(detached.buffer.failed);
    detached.buffer.failed = false;
    CHECK(!detached.buffer.PatchS32At(dSize, 0) && detached.buffer.failed);
    detached.buffer.failed = false;
    CHECK(!detached.buffer.PatchS32At(std::numeric_limits<std::size_t>::max(), 0) && detached.buffer.failed);
}
} // namespace

int main()
{
    TestCoreEventsAndPayloads();
    TestPluginIdAndFbMapping();
    TestValidationErrors();
    TestRomPatch();
    TestSaveDataLiteralUnswizzleAndValidation();
    TestBadAllocRollbacks();
    TestDetachAndHasMatchEnd();
    TestTruncateToBoundariesAndRestoreDetached();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_rmgr_writer: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_rmgr_writer: all checks passed\n");
    return EXIT_SUCCESS;
}
