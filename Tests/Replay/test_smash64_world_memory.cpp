/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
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
    CHECK(ReadPausingPort(v, RomVariant::Remix) == 2u);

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

    // NA Item list (0x800466F0 + 4*4): held item -> wrong linkId -> free item.
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80240000u);
    makeNode(0x80240000u, 0x80240100u, 4u, 0x80250000u, 0x80260000u, 11, 2.0f, -3.0f, 1.0f, 1.0f, 1.0f);
    makeNode(0x80240100u, 0x80240200u, 3u, 0x80250100u, 0x80260100u, 99, 500.0f, 100.0f, 0.0f, 1.0f, 1.0f);
    makeNode(0x80240200u, 0x00000000u, 4u, 0x80250200u, 0x80260200u, 15, 250.0f, -40.0f, 5.0f, 1.0f, 1.0f);

    // NA Weapon list (0x800466F0 + 5*4): weapon near origin is never filtered as held.
    ram.WriteU32(0x800466F0u + 5u * 4u, 0x80240300u);
    makeNode(0x80240300u, 0x00000000u, 5u, 0x80250300u, 0x80260300u, 4, 1.0f, 2.0f, 0.0f, 2.5f, 2.5f);

    const auto v = ram.View();
    std::array<ItemObject, kMaxItemObjects> items{};
    const std::size_t n = ReadItemObjects(v, RomVariant::VanillaNa, items);
    CHECK(n == 2u);
    if (n == 2u)
    {
        CHECK(items[0].objectAddress == 0x80240200u && items[0].linkId == 4u && items[0].kind == 15);
        CHECK(items[0].positionX == 250.0f && items[0].positionY == -40.0f && items[0].positionZ == 5.0f);
        CHECK(items[1].objectAddress == 0x80240300u && items[1].linkId == 5u && items[1].kind == 4);
        CHECK(items[1].scaleX == 2.5f && items[1].scaleY == 2.5f);
    }

    // JP gGCCommonLinks base (0x800466E0).
    ram.WriteU32(0x800466E0u + 4u * 4u, 0x80240200u);
    ram.WriteU32(0x800466E0u + 5u * 4u, 0u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaJp, items) == 1u && items[0].kind == 15);

    // Small output buffer truncates cleanly without overrun.
    std::array<ItemObject, 1> small{};
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, small) == 1u);

    // Exact 32-node list returns all 32; 33-node list caps at 32.
    ram.WriteU32(0x800466F0u + 4u * 4u, 0x80280000u);
    ram.WriteU32(0x800466F0u + 5u * 4u, 0u);
    for (std::uint32_t i = 0; i < 33u; ++i)
    {
        const std::uint32_t gobj = 0x80280000u + i * 0x100u;
        const std::uint32_t next = (i < 31u) ? (gobj + 0x100u) : 0u;
        makeNode(gobj, next, 4u, 0x80290000u + i * 0x80u, 0x802A0000u + i * 0x20u,
                 static_cast<std::int32_t>(i + 1u), 100.0f + static_cast<float>(i), 0.0f, 0.0f, 1.0f, 1.0f);
    }
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 32u && items[31].kind == 32);
    // Link node 31 -> node 32 (33rd node): still capped at 32.
    ram.WriteU32(0x80280000u + 31u * 0x100u + 0x04u, 0x80280000u + 32u * 0x100u);
    CHECK(ReadItemObjects(v, RomVariant::VanillaNa, items) == 32u && items[31].kind == 32);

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
