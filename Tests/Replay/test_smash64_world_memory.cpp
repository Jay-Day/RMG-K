#include "Replay/Smash64Memory.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

// Synthetic N64 RDRAM storing host-endian 32-bit words matching mupen64plus-core's layout.
class FakeRdram
{
  public:
    explicit FakeRdram(std::size_t byteSize = 0x00400000u)
        : words_(byteSize / 4u, 0u)
    {
    }

    rmgk::replay::RdramView View() const noexcept
    {
        return rmgk::replay::RdramView(this->words_.data(), this->words_.size() * 4u);
    }

    std::uint32_t& WordAt(std::uint32_t addr)
    {
        return this->words_[(addr & 0x007FFFFFu) / 4u];
    }

    void WriteU32(std::uint32_t addr, std::uint32_t v) { this->WordAt(addr) = v; }
    void WriteS32(std::uint32_t addr, std::int32_t v) { this->WriteU32(addr, static_cast<std::uint32_t>(v)); }
    void WriteF32(std::uint32_t addr, float v) { this->WriteU32(addr, std::bit_cast<std::uint32_t>(v)); }

    void WriteU16(std::uint32_t addr, std::uint16_t v)
    {
        std::uint32_t& w = this->WordAt(addr);
        const unsigned shift = ((addr & 2u) == 0u) ? 16u : 0u;
        w = (w & ~(0xFFFFu << shift)) | (static_cast<std::uint32_t>(v) << shift);
    }

    void WriteU8(std::uint32_t addr, std::uint8_t v)
    {
        std::uint32_t& w = this->WordAt(addr);
        const unsigned shift = (3u - (addr & 3u)) * 8u;
        w = (w & ~(0xFFu << shift)) | (static_cast<std::uint32_t>(v) << shift);
    }

  private:
    std::vector<std::uint32_t> words_;
};

void TestControllerAndPauseWithWordSwap()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    // Explicit word-swap check: host word 0x02AABBCC at 0x801317E4 puts byte 0 (MSB) = 2.
    ram.WordAt(0x801317E4u) = 0x02AABBCCu;

    // NA controller device port 1 at 0x80045228 + 1 * 0x0A = 0x80045232 (half-word aligned).
    // Buttons live in low halfword of 0x80045230; stickX/Y live in low two bytes of 0x80045238.
    ram.WordAt(0x80045230u) = 0x0000A010u;
    ram.WordAt(0x80045238u) = 0x0000B040u; // stickX = 0xB0 (-80), stickY = 0x40 (+64)

    const auto v = ram.View();
    CHECK(ReadPausingPort(v, RomVariant::VanillaNa) == 2u);
    CHECK(ReadPausingPort(v, RomVariant::Remix201) == 2u);

    const auto ctl = ReadControllerDevice(v, RomVariant::VanillaNa, 1);
    CHECK(ctl.has_value());
    if (ctl)
    {
        CHECK(ctl->buttons == 0xA010u);
        CHECK(ctl->stickX == -80);
        CHECK(ctl->stickY == 64);
    }

    // JP addresses: pausePlayer 0x8012F374, controllerDevices 0x80045218.
    ram.WriteU8(0x8012F374u, 3u);
    ram.WriteU16(0x80045218u + 2u * 0x0Au + 0x00u, 0x4000u);
    ram.WriteU8(0x80045218u + 2u * 0x0Au + 0x08u, 12u);
    ram.WriteU8(0x80045218u + 2u * 0x0Au + 0x09u, static_cast<std::uint8_t>(-5));

    CHECK(ReadPausingPort(v, RomVariant::VanillaJp) == 3u);
    CHECK(ReadPausingPort(v, RomVariant::Te16Jp) == 3u);
    const auto jpCtl = ReadControllerDevice(v, RomVariant::VanillaJp, 2);
    CHECK(jpCtl.has_value() && jpCtl->buttons == 0x4000u && jpCtl->stickX == 12 && jpCtl->stickY == -5);

    // Negative cases: Unknown variant, empty view, out-of-range ports.
    const rmgk::replay::RdramView empty;
    CHECK(!ReadPausingPort(v, RomVariant::Unknown).has_value());
    CHECK(!ReadPausingPort(empty, RomVariant::VanillaNa).has_value());
    CHECK(!ReadControllerDevice(v, RomVariant::Unknown, 0).has_value());
    CHECK(!ReadControllerDevice(v, RomVariant::VanillaNa, -1).has_value());
    CHECK(!ReadControllerDevice(v, RomVariant::VanillaNa, 4).has_value());
    CHECK(!ReadControllerDevice(empty, RomVariant::VanillaNa, 0).has_value());
}

void TestItemObjectsAndListBoundaries()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    auto makeNode = [&](std::uint32_t gobj, std::uint32_t next, std::uint8_t linkId,
                        std::uint32_t dobj, std::uint32_t ud, std::int32_t kind,
                        float x, float y, float z, float sx, float sy) {
        ram.WriteU32(gobj + 0x04u, next);
        ram.WriteU8(gobj + 0x0Cu, linkId);
        ram.WriteU32(gobj + 0x74u, dobj);
        ram.WriteU32(gobj + 0x84u, ud);
        if (dobj != 0)
        {
            ram.WriteF32(dobj + 0x1Cu, x);
            ram.WriteF32(dobj + 0x20u, y);
            ram.WriteF32(dobj + 0x24u, z);
            ram.WriteF32(dobj + 0x40u, sx);
            ram.WriteF32(dobj + 0x44u, sy);
        }
        if (ud != 0) { ram.WriteS32(ud + 0x0Cu, kind); }
    };
    // ITStruct flag byte (NA 0x2CE, JP 0x2CA; is_hold = 0x40) and player (0x15).
    auto setHeld = [&](std::uint32_t ud, std::uint32_t flagsOff, std::uint8_t flags, std::uint8_t player) {
        ram.WriteU8(ud + flagsOff, flags);
        ram.WriteU8(ud + 0x15u, player);
    };

    // NA Item list (0x800466F0 + 4*4):
    //   item1 held by port 2 (is_hold set; Link-bomb-like constant hand-local position) -> kept, holderPort 2
    //   -> item2 (wrong linkId 3 -> skipped)
    //   -> item3 near origin, not held (distinct scaleX/scaleY, null userData -> kind 0, holderPort 0xFF)
    //   -> item4 free with userData -> kind 15; its player byte is stale (3) but is_hold is clear -> 0xFF
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80240000u);
    makeNode(0x80240000u, 0x80240100u, 4u, 0x80250000u, 0x80260000u, 11, -69.8f, 341.6f, 113.8f, 1.0f, 1.0f);
    setHeld(0x80260000u, 0x2CEu, 0xC0u, 2u);
    makeNode(0x80240100u, 0x80240200u, 3u, 0x80250100u, 0x80260100u, 99, 500.0f, 100.0f, 0.0f, 1.0f, 1.0f);
    makeNode(0x80240200u, 0x80240300u, 4u, 0x80250200u, 0x00000000u, 0, 10.0f, 0.0f, 0.0f, 1.25f, 0.75f);
    makeNode(0x80240300u, 0x00000000u, 4u, 0x80250300u, 0x80260300u, 15, 250.0f, -40.0f, 5.0f, 1.5f, 2.0f);
    setHeld(0x80260300u, 0x2CEu, 0xBFu, 3u);

    // NA Weapon list (0x800466F0 + 5*4): weapon near origin is never filtered as held; distinct scaleX/Y.
    ram.WriteU32(0x800466F0u + 5u * 4u, 0x80240600u);
    makeNode(0x80240600u, 0x00000000u, 5u, 0x80250600u, 0x80260600u, 4, 1.0f, 2.0f, 0.0f, 2.5f, 1.75f);

    const auto v = ram.View();
    std::array<ItemObject, kMaxItemObjects> items{};
    const std::size_t n = ReadItemObjects(v, RomVariant::VanillaNa, items);
    CHECK(n == 4u);
    if (n == 4u)
    {
        CHECK(items[0].objectAddress == 0x80240000u && items[0].kind == 11 && items[0].holderPort == 2u);
        CHECK(items[0].positionX == -69.8f && items[0].positionZ == 113.8f);
        CHECK(items[1].objectAddress == 0x80240200u && items[1].linkId == 4u && items[1].kind == 0);
        CHECK(items[1].positionX == 10.0f && items[1].scaleX == 1.25f && items[1].scaleY == 0.75f);
        CHECK(items[1].holderPort == 0xFFu);
        CHECK(items[2].objectAddress == 0x80240300u && items[2].linkId == 4u && items[2].kind == 15);
        CHECK(items[2].positionX == 250.0f && items[2].positionY == -40.0f && items[2].positionZ == 5.0f);
        CHECK(items[2].scaleX == 1.5f && items[2].scaleY == 2.0f && items[2].holderPort == 0xFFu);
        CHECK(items[3].objectAddress == 0x80240600u && items[3].linkId == 5u && items[3].kind == 4);
        CHECK(items[3].scaleX == 2.5f && items[3].scaleY == 1.75f && items[3].holderPort == 0xFFu);
    }

    // Held scale comes from the hand joint's child DObj when readable.
    ram.WriteU32(0x80250000u + 0x10u, 0x80250800u);
    ram.WriteF32(0x80250800u + 0x40u, 3.0f);
    ram.WriteF32(0x80250800u + 0x44u, 4.0f);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 4u);
    CHECK(items[0].holderPort == 2u && items[0].scaleX == 3.0f && items[0].scaleY == 4.0f);
    // Null or KSEG1 child pointers fall back to the joint's own scale.
    ram.WriteU32(0x80250000u + 0x10u, 0u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 4u);
    CHECK(items[0].holderPort == 2u && items[0].scaleX == 1.0f && items[0].scaleY == 1.0f);
    ram.WriteU32(0x80250000u + 0x10u, 0xA0250800u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 4u);
    CHECK(items[0].holderPort == 2u && items[0].scaleX == 1.0f && items[0].scaleY == 1.0f);
    ram.WriteU32(0x80250000u + 0x10u, 0u);

    // Bad holder port (>= 4) is treated as not held; weapon (link 5) never reads is_hold.
    setHeld(0x80260000u, 0x2CEu, 0xC0u, 4u);
    setHeld(0x80260600u, 0x2CEu, 0xC0u, 1u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 4u);
    CHECK(items[0].holderPort == 0xFFu && items[3].holderPort == 0xFFu);
    setHeld(0x80260000u, 0x2CEu, 0xC0u, 2u);

    // 0x40 alone selects is_hold: pickup bit set and other bits clear is not held.
    setHeld(0x80260000u, 0x2CEu, 0xBFu, 2u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 4u && items[0].holderPort == 0xFFu);
    setHeld(0x80260000u, 0x2CEu, 0x40u, 2u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 4u && items[0].holderPort == 2u);
    ram.WriteU8(0x80260000u + 0x2CEu, 0xC0u);

    // KSEG1 next pointer ends the walk immediately (KSEG0 only).
    ram.WriteU32(0x80240200u + 0x04u, 0xA0240300u);
    ram.WriteU32(0x800466F0u + 5u * 4u, 0u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 2u && items[1].objectAddress == 0x80240200u);

    // JP gGCCommonLinks base (0x800466E0).
    ram.WriteU32(0x800466E0u + 4u * 4u, 0x80240300u);
    ram.WriteU32(0x800466E0u + 5u * 4u, 0u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaJp, items) == 1u && items[0].kind == 15);
    // JP layout: the flag byte is at 0x2CA, not 0x2CE.
    setHeld(0x80260300u, 0x2CAu, 0x40u, 1u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaJp, items) == 1u && items[0].holderPort == 1u);
    CHECK(ReadItemObjects(v, RomVariant::Te16Jp, items) == 1u && items[0].holderPort == 1u);

    // Small output buffer truncates cleanly without overrun.
    ram.WriteU32(0x80240200u + 0x04u, 0x80240300u);
    std::array<ItemObject, 1> small{};
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, small) == 1u);

    // Per-list 32-node cap: fill BOTH Item (link 4) and Weapon (link 5) lists with 33 nodes at once.
    // All 32 items + 32 weapons (64 total) must be returned, proving the cap is 32 per list.
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80280000u);
    ram.WriteU32(0x800466F0u + 5u * 4u, 0x802B0000u);
    for (std::uint32_t i = 0; i < 33u; ++i)
    {
        const std::uint32_t itGobj = 0x80280000u + i * 0x100u;
        const std::uint32_t itNext = (i < 32u) ? (itGobj + 0x100u) : 0u;
        makeNode(itGobj, itNext, 4u, 0x80290000u + i * 0x80u, 0x802A0000u + i * 0x20u,
                 static_cast<std::int32_t>(i + 1u), 100.0f + static_cast<float>(i), 0.0f, 0.0f, 1.0f, 1.0f);

        const std::uint32_t wpGobj = 0x802B0000u + i * 0x100u;
        const std::uint32_t wpNext = (i < 32u) ? (wpGobj + 0x100u) : 0u;
        makeNode(wpGobj, wpNext, 5u, 0x802C0000u + i * 0x80u, 0x802D0000u + i * 0x20u,
                 static_cast<std::int32_t>(100u + i + 1u), 200.0f + static_cast<float>(i), 0.0f, 0.0f, 1.0f, 1.0f);
    }
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 64u);
    CHECK(items[31].linkId == 4u && items[31].kind == 32);
    CHECK(items[32].linkId == 5u && items[32].kind == 101);
    CHECK(items[63].linkId == 5u && items[63].kind == 132);

    // Skipped nodes (wrong linkId) inside the first 32 still count toward the 32-node cap,
    // so the 33rd node (kind 33) must NOT be emitted even though fewer than 32 items were written.
    ram.WriteU32(0x800466F0u + 5u * 4u, 0u);
    ram.WriteU8(0x80280000u + 1u * 0x100u + 0x0Cu, 3u);   // node 1: wrong linkId
    const std::size_t nSkipped = ReadItemObjects(v, RomVariant::VanillaNa, items);
    CHECK(nSkipped == 31u);
    if (nSkipped == 31u)
    {
        CHECK(items[0].kind == 1);
        CHECK(items[30].kind == 32); // node 32 (kind 33) was never reached
    }

    // Corrupt 2-node cycle on Weapon list terminates at the 32-node cap.
    ram.WriteU32(0x800466F0u + 4u * 4u, 0u);
    ram.WriteU32(0x800466F0u + 5u * 4u, 0x80240400u);
    makeNode(0x80240400u, 0x80240500u, 5u, 0x80250400u, 0x80260400u, 1, 50.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    makeNode(0x80240500u, 0x80240400u, 5u, 0x80250500u, 0x80260500u, 2, 60.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 32u);

    // Negative cases.
    CHECK(ReadItemObjects(v, RomVariant::Unknown, items) == 0u);
    CHECK(ReadItemObjects(rmgk::replay::RdramView{}, RomVariant::VanillaNa, items) == 0u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, {}) == 0u);
}

void TestStageHazards()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram;
    const auto v = ram.View();

    // NA Dream Land Whispy wind (0x80131416 status, 0x8013141A direction).
    ram.WriteU8(0x80131416u, 4u); // blowing
    ram.WriteU8(0x8013141Au, 1u); // right
    auto hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x06u);
    CHECK(hz.whispyBlowing && hz.whispyBlowingRight);

    ram.WriteU8(0x8013141Au, 0u); // left
    hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x06u);
    CHECK(hz.whispyBlowing && !hz.whispyBlowingRight);

    ram.WriteU8(0x80131416u, 1u); // not blowing
    ram.WriteU8(0x8013141Au, 1u);
    hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x06u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);

    // Non-Dream-Land stage ignores Whispy union bytes even when status == 4.
    ram.WriteU8(0x80131416u, 4u);
    hz = ReadStageHazards(v, RomVariant::VanillaNa, 0x00u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);

    // JP Dream Land addresses (0x8012EFA6, 0x8012EFAA).
    ram.WriteU8(0x8012EFA6u, 4u);
    ram.WriteU8(0x8012EFAAu, 1u);
    hz = ReadStageHazards(v, RomVariant::VanillaJp, 0x06u);
    CHECK(hz.whispyBlowing && hz.whispyBlowingRight);

    // Unknown variant / empty RDRAM.
    hz = ReadStageHazards(v, RomVariant::Unknown, 0x06u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);
    hz = ReadStageHazards(rmgk::replay::RdramView{}, RomVariant::VanillaNa, 0x06u);
    CHECK(!hz.whispyBlowing && !hz.whispyBlowingRight);
}
} // namespace

int main()
{
    TestControllerAndPauseWithWordSwap();
    TestItemObjectsAndListBoundaries();
    TestStageHazards();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_world_memory: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_world_memory: all checks passed\n");
    return EXIT_SUCCESS;
}
