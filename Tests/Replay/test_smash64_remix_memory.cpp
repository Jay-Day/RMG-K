/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/Smash64RemixMemory.hpp"

#include <array>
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
    explicit FakeRdram(std::size_t byteSize = 0x00800000u)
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

    void WriteU32(std::uint32_t addr, std::uint32_t v)
    {
        this->WordAt(addr) = v;
    }

  private:
    std::vector<std::uint32_t> words_;
};

void TestScalarsAndNonRemixRejection()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram8(0x00800000u);
    FakeRdram ram4(0x00400000u);

    // Salty Runback: distinguish 0 (present & false) from non-Remix / OOB (nullopt).
    ram8.WriteU32(0x8048B174u, 0u);
    CHECK(ReadSaltyRunbackActive(ram8.View(), RomVariant::Remix) == std::optional<bool>{false});
    ram8.WriteU32(0x8048B174u, 1u);
    CHECK(ReadSaltyRunbackActive(ram8.View(), RomVariant::Remix) == std::optional<bool>{true});
    CHECK(!ReadSaltyRunbackActive(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadSaltyRunbackActive(ram8.View(), RomVariant::Unknown).has_value());
    CHECK(!ReadSaltyRunbackActive(ram4.View(), RomVariant::Remix).has_value());

    // Global.frame_counter (0x8003CB30): 0 is a valid value; empty view or non-Remix -> nullopt.
    ram8.WriteU32(0x8003CB30u, 0u);
    CHECK(ReadGlobalFrameCounter(ram8.View(), RomVariant::Remix) == std::optional<std::uint32_t>{0u});
    ram8.WriteU32(0x8003CB30u, 3853u);
    CHECK(ReadGlobalFrameCounter(ram8.View(), RomVariant::Remix) == std::optional<std::uint32_t>{3853u});
    CHECK(!ReadGlobalFrameCounter(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadGlobalFrameCounter(ram8.View(), RomVariant::Te16Jp).has_value());
    CHECK(!ReadGlobalFrameCounter(rmgk::replay::RdramView{}, RomVariant::Remix).has_value());

    // Extended item toggles (0x8044571C): OOB on 4 MiB, valid on 8 MiB.
    ram8.WriteU32(0x8044571Cu, 0u);
    CHECK(ReadExtendedItemToggles(ram8.View(), RomVariant::Remix) == std::optional<std::uint32_t>{0u});
    ram8.WriteU32(0x8044571Cu, 0x00000001u);
    CHECK(ReadExtendedItemToggles(ram8.View(), RomVariant::Remix) == std::optional<std::uint32_t>{1u});
    CHECK(!ReadExtendedItemToggles(ram8.View(), RomVariant::VanillaJp).has_value());
    CHECK(!ReadExtendedItemToggles(ram4.View(), RomVariant::Remix).has_value());
}

void TestLegacyRemixToggles()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram8(0x00800000u);
    FakeRdram ram4(0x00400000u);

    // Populate first gameplay toggle (hitstun), last gameplay toggle (stopwatchItem),
    // first stage toggle (stageSelectLayout), and last stage toggle (yoshiIslandCloudAnims).
    ram8.WriteU32(0x804623F8u, 2u);  // index 0
    ram8.WriteU32(0x80462A7Cu, 1u);  // index 30
    ram8.WriteU32(0x80466ED4u, 3u);  // index 31
    ram8.WriteU32(0x80467060u, 5u);  // index 38

    const auto toggles = ReadLegacyRemixToggles(ram8.View(), RomVariant::Remix);
    CHECK(toggles.has_value());
    if (toggles)
    {
        CHECK((*toggles)[0] == 2u);
        CHECK((*toggles)[1] == 0u);
        CHECK((*toggles)[30] == 1u);
        CHECK((*toggles)[31] == 3u);
        CHECK((*toggles)[38] == 5u);
    }

    CHECK(!ReadLegacyRemixToggles(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadLegacyRemixToggles(ram4.View(), RomVariant::Remix).has_value());
}

void TestRemixTogglesList()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram8(0x00800000u);
    auto writeNode = [&](std::uint32_t addr, std::uint32_t type, std::uint32_t val, std::uint32_t next) {
        ram8.WriteU32(addr + 0x00u, type);
        ram8.WriteU32(addr + 0x04u, val);
        ram8.WriteU32(addr + 0x1Cu, next);
    };

    // List 0: TITLE (skipped) -> BOOL(1) -> INPUT (skipped) -> U32(7)
    // List 1: empty (0)
    // List 2: BOOL(0) (zero value must be kept)
    // List 3, 4: empty (0)
    ram8.WriteU32(0x80469DECu + 0u * 4u, 0x80600000u);
    writeNode(0x80600000u, 0u, 999u, 0x80600020u);  // TITLE -> skip
    writeNode(0x80600020u, 1u, 1u, 0x80600040u);    // kept: 1
    writeNode(0x80600040u, 11u, 888u, 0x80600060u); // INPUT -> skip
    writeNode(0x80600060u, 2u, 7u, 0u);             // kept: 7

    ram8.WriteU32(0x80469DECu + 2u * 4u, 0x80600080u);
    writeNode(0x80600080u, 1u, 0u, 0u);             // kept: 0

    std::array<std::uint32_t, 16> buf{};
    const auto ok = ReadRemixTogglesList(ram8.View(), RomVariant::Remix, buf);
    CHECK(ok.status == ToggleWalkStatus::Ok);
    CHECK(ok.count == 3u);
    CHECK(buf[0] == 1u && buf[1] == 7u && buf[2] == 0u);

    // Non-Remix returns NotRemix.
    const auto nonRemix = ReadRemixTogglesList(ram8.View(), RomVariant::VanillaNa, buf);
    CHECK(nonRemix.status == ToggleWalkStatus::NotRemix && nonRemix.count == 0u);

    // Caller buffer too small returns BufferTooSmall with count == 0.
    std::array<std::uint32_t, 2> tiny{};
    const auto smallRes = ReadRemixTogglesList(ram8.View(), RomVariant::Remix, tiny);
    CHECK(smallRes.status == ToggleWalkStatus::BufferTooSmall && smallRes.count == 0u && smallRes.failedList == 2u);

    // 4 MiB RDRAM cannot read 0x80469DEC -> InvalidPointer on list 0.
    FakeRdram ram4(0x00400000u);
    const auto oob = ReadRemixTogglesList(ram4.View(), RomVariant::Remix, buf);
    CHECK(oob.status == ToggleWalkStatus::InvalidPointer && oob.count == 0u && oob.failedList == 0u);

    // Unaligned node pointer in list 1 -> InvalidPointer on list 1.
    ram8.WriteU32(0x80469DECu + 1u * 4u, 0x80600002u);
    const auto unaligned = ReadRemixTogglesList(ram8.View(), RomVariant::Remix, buf);
    CHECK(unaligned.status == ToggleWalkStatus::InvalidPointer && unaligned.failedList == 1u);

    // KSEG1 pointer (0xA0...) or node spilling past 8 MiB (0x807FFFE4) -> InvalidPointer.
    ram8.WriteU32(0x80469DECu + 1u * 4u, 0xA0600000u);
    CHECK(ReadRemixTogglesList(ram8.View(), RomVariant::Remix, buf).status == ToggleWalkStatus::InvalidPointer);
    ram8.WriteU32(0x80469DECu + 1u * 4u, 0x807FFFE4u);
    CHECK(ReadRemixTogglesList(ram8.View(), RomVariant::Remix, buf).status == ToggleWalkStatus::InvalidPointer);

    // Cyclic list hits kMaxRemixToggleNodes cap cleanly -> NodeLimitExceeded on list 1.
    // Use TITLE nodes so the cycle hits the node cap rather than BufferTooSmall.
    ram8.WriteU32(0x80469DECu + 1u * 4u, 0x80601000u);
    writeNode(0x80601000u, 0u, 0u, 0x80601020u);
    writeNode(0x80601020u, 0u, 0u, 0x80601000u);
    const auto cyc = ReadRemixTogglesList(ram8.View(), RomVariant::Remix, buf);
    CHECK(cyc.status == ToggleWalkStatus::NodeLimitExceeded && cyc.count == 0u && cyc.failedList == 1u);
}

void TestCssPanelAndModeGlobalsWithWordSwap()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram8(0x00800000u);
    FakeRdram ram4(0x00400000u);

    // CSS panel: item 0 (Shield) port 3, item 17 (Damage) port 1, item 18 (PoisonDmg) port 2.
    ram8.WriteU32(0x804E0808u + 3u * 4u, 15u);
    ram8.WriteU32(0x80527438u + 1u * 4u, 999u);
    ram8.WriteU32(0x805275D4u + 2u * 4u, 4u);

    const auto css = ReadRemixCssPanelSettings(ram8.View(), RomVariant::Remix);
    CHECK(css.has_value());
    if (css)
    {
        CHECK((*css)[0u * 4u + 3u] == 15u);
        CHECK((*css)[17u * 4u + 1u] == 999u);
        CHECK((*css)[18u * 4u + 2u] == 4u);
        CHECK((*css)[0u] == 0u);
    }
    CHECK(!ReadRemixCssPanelSettings(ram8.View(), RomVariant::Te16Na).has_value());
    CHECK(!ReadRemixCssPanelSettings(ram4.View(), RomVariant::Remix).has_value());

    // Mode globals: explicit word-swap byte-order check on StockMode u8[4] tables!
    // In big-endian N64 memory, host word 0x112233FF at 0x8050CD50 stores bytes [0x11, 0x22, 0x33, 0xFF]
    // for ports [0, 1, 2, 3], zero-extended to u32 in kind 2 indices 6..9.
    ram8.WriteU32(0x80444970u, 0x00F7u);      // 0: sramRevision
    ram8.WriteU32(0x804F7568u, 3u);           // 1: vsModeFlag (KOTH)
    ram8.WriteU32(0x80502304u, 45u);          // 3: kothTime
    ram8.WriteU32(0x8050CE6Cu, 0xC7u);        // 5: staminaTotalHp
    ram8.WordAt(0x8050CD50u) = 0x112233FFu;   // 6..9: stockModeStockCount[0..3]
    ram8.WordAt(0x8050CD54u) = 0xFF040506u;   // 10..13: stockModePreviousStockCount[0..3]
    ram8.WriteU32(0x804FD228u, 5u);           // 14: tagTeamStocks
    ram8.WriteU32(0x80504788u, 1u);           // 20: tugOfWarIs1v1
    ram8.WriteU32(0x8048B174u, 1u);           // 21: isSaltyRunback

    const auto mg = ReadRemixModeGlobals(ram8.View(), RomVariant::Remix);
    CHECK(mg.has_value());
    if (mg)
    {
        CHECK((*mg)[0] == 0x00F7u);
        CHECK((*mg)[1] == 3u);
        CHECK((*mg)[3] == 45u);
        CHECK((*mg)[5] == 0xC7u);
        CHECK((*mg)[6] == 0x11u && (*mg)[7] == 0x22u && (*mg)[8] == 0x33u && (*mg)[9] == 0xFFu);
        CHECK((*mg)[10] == 0xFFu && (*mg)[11] == 0x04u && (*mg)[12] == 0x05u && (*mg)[13] == 0x06u);
        CHECK((*mg)[14] == 5u);
        CHECK((*mg)[20] == 1u);
        CHECK((*mg)[21] == 1u);
    }
    CHECK(!ReadRemixModeGlobals(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadRemixModeGlobals(ram4.View(), RomVariant::Remix).has_value());
}
} // namespace

int main()
{
    TestScalarsAndNonRemixRejection();
    TestLegacyRemixToggles();
    TestRemixTogglesList();
    TestCssPanelAndModeGlobalsWithWordSwap();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_remix_memory: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_remix_memory: all checks passed\n");
    return EXIT_SUCCESS;
}
