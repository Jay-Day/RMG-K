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

    // Salty Runback (0x8048B174): distinguish 0 (false) from non-Remix / OOB (nullopt).
    ram8.WriteU32(0x8048B174u, 0u);
    CHECK(ReadSaltyRunbackActive(ram8.View(), RomVariant::Remix201) == std::optional<bool>{false});
    ram8.WriteU32(0x8048B174u, 1u);
    CHECK(ReadSaltyRunbackActive(ram8.View(), RomVariant::Remix201) == std::optional<bool>{true});
    CHECK(!ReadSaltyRunbackActive(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadSaltyRunbackActive(ram8.View(), RomVariant::Unknown).has_value());
    CHECK(!ReadSaltyRunbackActive(ram4.View(), RomVariant::Remix201).has_value());

    // Global.frame_counter (0x8003CB30): 0 is a valid value; empty view or non-Remix -> nullopt.
    ram8.WriteU32(0x8003CB30u, 0u);
    CHECK(ReadGlobalFrameCounter(ram8.View(), RomVariant::Remix201) == std::optional<std::uint32_t>{0u});
    ram8.WriteU32(0x8003CB30u, 3853u);
    CHECK(ReadGlobalFrameCounter(ram8.View(), RomVariant::Remix201) == std::optional<std::uint32_t>{3853u});
    CHECK(!ReadGlobalFrameCounter(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadGlobalFrameCounter(ram8.View(), RomVariant::Te16Jp).has_value());
    CHECK(!ReadGlobalFrameCounter(rmgk::replay::RdramView{}, RomVariant::Remix201).has_value());

    // Extended item toggles (0x8044571C): OOB on 4 MiB, valid on 8 MiB.
    ram8.WriteU32(0x8044571Cu, 0u);
    CHECK(ReadExtendedItemToggles(ram8.View(), RomVariant::Remix201) == std::optional<std::uint32_t>{0u});
    ram8.WriteU32(0x8044571Cu, 0x00000001u);
    CHECK(ReadExtendedItemToggles(ram8.View(), RomVariant::Remix201) == std::optional<std::uint32_t>{1u});
    CHECK(!ReadExtendedItemToggles(ram8.View(), RomVariant::VanillaJp).has_value());
    CHECK(!ReadExtendedItemToggles(ram4.View(), RomVariant::Remix201).has_value());
}

void TestLegacyRemixTogglesAllEntries()
{
    using namespace rmgk::replay::smash64;

    // Independent expected address table from docs/RMGR_SPEC.md §5.1 / Remix 2.0.1 Toggles.asm.
    constexpr std::array<std::uint32_t, 39> kExpectedAddrs = {
        0x804623F8u, 0x80462428u, 0x80462458u, 0x80462484u, 0x804624BCu,
        0x804624F8u, 0x80462530u, 0x80462564u, 0x80462598u, 0x804625D8u,
        0x8046260Cu, 0x80462640u, 0x80462670u, 0x804626ACu, 0x804626E0u,
        0x80462714u, 0x8046274Cu, 0x80462788u, 0x804627C0u, 0x804627F8u,
        0x80462834u, 0x8046286Cu, 0x804628A4u, 0x804628DCu, 0x80462914u,
        0x80462948u, 0x80462984u, 0x804629C4u, 0x80462A00u, 0x80462A44u,
        0x80462A7Cu, 0x80466ED4u, 0x80466F10u, 0x80466F44u, 0x80466F78u,
        0x80466FB8u, 0x80466FF4u, 0x8046702Cu, 0x80467060u,
    };

    FakeRdram ram8(0x00800000u);
    FakeRdram ram4(0x00400000u);

    for (std::size_t i = 0; i < kExpectedAddrs.size(); ++i)
    {
        ram8.WriteU32(kExpectedAddrs[i], static_cast<std::uint32_t>(i + 1u));
    }

    const auto toggles = ReadLegacyRemixToggles(ram8.View(), RomVariant::Remix201);
    CHECK(toggles.has_value());
    if (toggles)
    {
        for (std::size_t i = 0; i < kExpectedAddrs.size(); ++i)
        {
            CHECK((*toggles)[i] == static_cast<std::uint8_t>(i + 1u));
        }
    }

    CHECK(!ReadLegacyRemixToggles(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadLegacyRemixToggles(ram4.View(), RomVariant::Remix201).has_value());
}

void TestRemixTogglesListAndBoundaries()
{
    using namespace rmgk::replay::smash64;

    FakeRdram ram8(0x00800000u);
    auto writeNode = [&](std::uint32_t addr, std::uint32_t type, std::uint32_t val, std::uint32_t next) {
        ram8.WriteU32(addr + 0x00u, type);
        ram8.WriteU32(addr + 0x04u, val);
        ram8.WriteU32(addr + 0x1Cu, next);
    };
    auto clearHeads = [&]() {
        for (std::uint32_t i = 0; i < 5u; ++i) { ram8.WriteU32(0x80469DECu + i * 4u, 0u); }
    };

    // Basic walk: TITLE/INPUT skipped, zero value preserved.
    clearHeads();
    ram8.WriteU32(0x80469DECu + 0u * 4u, 0x80600000u);
    writeNode(0x80600000u, 0u, 999u, 0x80600020u);  // TITLE -> skip
    writeNode(0x80600020u, 1u, 1u, 0x80600040u);    // kept: 1
    writeNode(0x80600040u, 11u, 888u, 0x80600060u); // INPUT -> skip
    writeNode(0x80600060u, 2u, 7u, 0u);             // kept: 7
    ram8.WriteU32(0x80469DECu + 2u * 4u, 0x80600080u);
    writeNode(0x80600080u, 1u, 0u, 0u);             // kept: 0

    std::vector<std::uint32_t> buf(kRemixToggleWalkBufferSize, 0u);
    const auto ok = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(ok.status == ToggleWalkStatus::Ok && ok.count == 3u);
    CHECK(buf[0] == 1u && buf[1] == 7u && buf[2] == 0u);

    // Non-Remix, BufferTooSmall, 4 MiB OOB, unaligned, KSEG1.
    const auto nonRemix = ReadRemixTogglesList(ram8.View(), RomVariant::VanillaNa, buf);
    CHECK(nonRemix.status == ToggleWalkStatus::NotRemix && nonRemix.count == 0u);

    std::array<std::uint32_t, 2> tiny{};
    const auto smallRes = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, tiny);
    CHECK(smallRes.status == ToggleWalkStatus::BufferTooSmall && smallRes.count == 0u && smallRes.failedList == 2u);

    FakeRdram ram4(0x00400000u);
    const auto oob = ReadRemixTogglesList(ram4.View(), RomVariant::Remix201, buf);
    CHECK(oob.status == ToggleWalkStatus::InvalidPointer && oob.count == 0u && oob.failedList == 0u);

    ram8.WriteU32(0x80469DECu + 1u * 4u, 0x80600002u); // unaligned
    const auto unaligned = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(unaligned.status == ToggleWalkStatus::InvalidPointer && unaligned.failedList == 1u);

    ram8.WriteU32(0x80469DECu + 1u * 4u, 0xA0600000u); // KSEG1
    CHECK(ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf).status == ToggleWalkStatus::InvalidPointer);

    // Exact 8 MiB boundary: 0x807FFFE0 accepted (last 0x20-byte node), 0x807FFFE4 rejected.
    clearHeads();
    ram8.WriteU32(0x80469DECu + 4u * 4u, 0x807FFFE0u);
    writeNode(0x807FFFE0u, 1u, 42u, 0u);
    const auto lastOk = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(lastOk.status == ToggleWalkStatus::Ok && lastOk.count == 1u && buf[0] == 42u);

    ram8.WriteU32(0x80469DECu + 4u * 4u, 0x807FFFE4u);
    const auto pastEnd = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(pastEnd.status == ToggleWalkStatus::InvalidPointer && pastEnd.count == 0u && pastEnd.failedList == 4u);

    // Exact 4096-node chain accepted (Ok), 4097-node chain rejected (NodeLimitExceeded).
    clearHeads();
    constexpr std::uint32_t kChainBase = 0x80600000u;
    ram8.WriteU32(0x80469DECu + 0u * 4u, kChainBase);
    for (std::uint32_t i = 0; i < 4096u; ++i)
    {
        const std::uint32_t addr = kChainBase + i * 0x20u;
        const std::uint32_t next = (i + 1u < 4096u) ? (addr + 0x20u) : 0u;
        writeNode(addr, 1u, i + 1u, next);
    }
    const auto capOk = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(capOk.status == ToggleWalkStatus::Ok && capOk.count == 4096u);
    CHECK(buf[0] == 1u && buf[4095] == 4096u);

    // Append 4097th node -> NodeLimitExceeded.
    const std::uint32_t node4096 = kChainBase + 4096u * 0x20u;
    ram8.WriteU32(kChainBase + 4095u * 0x20u + 0x1Cu, node4096);
    writeNode(node4096, 1u, 4097u, 0u);
    const auto capFail = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(capFail.status == ToggleWalkStatus::NodeLimitExceeded && capFail.count == 0u && capFail.failedList == 0u);

    // Cyclic list also hits NodeLimitExceeded.
    clearHeads();
    ram8.WriteU32(0x80469DECu + 1u * 4u, 0x80601000u);
    writeNode(0x80601000u, 0u, 0u, 0x80601020u);
    writeNode(0x80601020u, 0u, 0u, 0x80601000u);
    const auto cyc = ReadRemixTogglesList(ram8.View(), RomVariant::Remix201, buf);
    CHECK(cyc.status == ToggleWalkStatus::NodeLimitExceeded && cyc.count == 0u && cyc.failedList == 1u);
}

void TestCssPanelAndModeGlobalsAllEntriesWithWordSwap()
{
    using namespace rmgk::replay::smash64;

    // Independent expected CSS panel addresses from docs/RMGR_SPEC.md §5.8 (kind 1).
    constexpr std::array<std::uint32_t, 19> kExpectedCssAddrs = {
        0x804E0808u, 0x8050ECCCu, 0x80506904u, 0x804EA154u, 0x80528334u,
        0x8050BEACu, 0x80504F74u, 0x8050CD40u, 0x8050AB20u, 0x8050BE9Cu,
        0x8048B178u, 0x80453A48u, 0x80453CA8u, 0x80443424u, 0x8058EF10u,
        0x80526D0Cu, 0x80527410u, 0x80527438u, 0x805275D4u,
    };

    FakeRdram ram8(0x00800000u);
    FakeRdram ram4(0x00400000u);

    for (std::size_t item = 0; item < kExpectedCssAddrs.size(); ++item)
    {
        for (std::uint32_t port = 0; port < 4u; ++port)
        {
            ram8.WriteU32(kExpectedCssAddrs[item] + port * 4u,
                          static_cast<std::uint32_t>(item * 4u + port + 1u));
        }
    }

    const auto css = ReadRemixCssPanelSettings(ram8.View(), RomVariant::Remix201);
    CHECK(css.has_value());
    if (css)
    {
        for (std::size_t i = 0; i < css->size(); ++i)
        {
            CHECK((*css)[i] == static_cast<std::uint32_t>(i + 1u));
        }
    }
    CHECK(!ReadRemixCssPanelSettings(ram8.View(), RomVariant::Te16Na).has_value());
    CHECK(!ReadRemixCssPanelSettings(ram4.View(), RomVariant::Remix201).has_value());

    // Independent expected mode globals from docs/RMGR_SPEC.md §5.8 (kind 2), all 22 entries.
    constexpr std::array<std::uint32_t, 6> kHeadAddrs = {
        0x80444970u, 0x804F7568u, 0x804F7F58u, 0x80502304u, 0x80502308u, 0x8050CE6Cu,
    };
    constexpr std::array<std::uint32_t, 8> kTailAddrs = {
        0x804FD228u, 0x80503804u, 0x80503808u, 0x8050380Cu,
        0x80504760u, 0x80504764u, 0x80504788u, 0x8048B174u,
    };
    for (std::size_t i = 0; i < kHeadAddrs.size(); ++i)
    {
        ram8.WriteU32(kHeadAddrs[i], static_cast<std::uint32_t>(i + 1u));
    }
    // Explicit word-swap byte-order + unsigned zero-extension check on StockMode u8[4] tables:
    // host word 0x070809FF at 0x8050CD50 stores bytes [0x07, 0x08, 0x09, 0xFF] for ports 0..3.
    ram8.WordAt(0x8050CD50u) = 0x070809FFu;
    ram8.WordAt(0x8050CD54u) = 0xFF0C0D0Eu;
    for (std::size_t i = 0; i < kTailAddrs.size(); ++i)
    {
        ram8.WriteU32(kTailAddrs[i], static_cast<std::uint32_t>(15u + i));
    }

    constexpr std::array<std::uint32_t, 22> kExpectedModeGlobals = {
        1u, 2u, 3u, 4u, 5u, 6u,
        7u, 8u, 9u, 0xFFu,
        0xFFu, 12u, 13u, 14u,
        15u, 16u, 17u, 18u, 19u, 20u, 21u, 22u,
    };
    const auto mg = ReadRemixModeGlobals(ram8.View(), RomVariant::Remix201);
    CHECK(mg.has_value());
    if (mg)
    {
        for (std::size_t i = 0; i < kExpectedModeGlobals.size(); ++i)
        {
            CHECK((*mg)[i] == kExpectedModeGlobals[i]);
        }
    }
    CHECK(!ReadRemixModeGlobals(ram8.View(), RomVariant::VanillaNa).has_value());
    CHECK(!ReadRemixModeGlobals(ram4.View(), RomVariant::Remix201).has_value());
}
// Every address of the two older versions, with 0 for a setting the version doesn't have.
void TestOlderRemixVersions()
{
    using namespace rmgk::replay::smash64;

    struct Expected
    {
        RomVariant variant;
        std::uint32_t salty, extendedItems, blockHeads, stockCount, prevStockCount;
        std::array<std::uint32_t, 39> toggles;
        std::array<std::uint32_t, 19> css;
        std::array<std::uint32_t, 13> globals; // kind 2 indices 0..5 and 14..20
    };
    const std::array<Expected, 2> kVersions = {{
        {
            RomVariant::Remix200,
            0x8048919Cu, 0x80445424u, 0x804697DCu,
            0x8050AD10u, 0x8050AD14u,
            {{
                0x80461EF8u, 0x80461F28u, 0x80461F58u, 0x80461F84u, 0u,
                0x80461FBCu, 0x80461FF4u, 0x80462028u, 0x8046205Cu, 0x8046209Cu,
                0x804620D0u, 0x80462104u, 0x80462134u, 0x80462170u, 0x804621A4u,
                0x804621D8u, 0x80462210u, 0x8046224Cu, 0x80462284u, 0x804622BCu,
                0x804622F8u, 0x80462330u, 0x80462368u, 0x804623A0u, 0x804623D8u,
                0x8046240Cu, 0x80462448u, 0x80462488u, 0x804624C4u, 0x80462508u,
                0x80462540u, 0x80466900u, 0x8046693Cu, 0x80466970u, 0x804669A4u,
                0x804669E4u, 0x80466A20u, 0x80466A58u, 0x80466A8Cu,
            }},
            {{
                0x804E0658u, 0x8050CC3Cu, 0x8050490Cu, 0x804E957Cu, 0x80522D2Cu,
                0x80509E6Cu, 0x80502FACu, 0x8050AD00u, 0x80508AE0u, 0x80509E5Cu,
                0x804891A0u, 0x80453748u, 0x804539A8u, 0x80443150u, 0x80584160u,
                0x80521704u, 0x80521E08u, 0x80521E30u, 0x80521FCCu,
            }},
            {{
                0x8044469Cu, 0x804F6318u, 0x804F6D00u, 0x80500C28u, 0x80500C2Cu,
                0x8050AE00u, 0x804FBB60u, 0x80502128u, 0x8050212Cu, 0x80502130u,
                0u, 0u, 0u,
            }},
        },
        {
            RomVariant::Remix152,
            0x80477E34u, 0u, 0x80459B1Cu,
            0x804E25A0u, 0x804E25A4u,
            {{
                0x80452FECu, 0x8045301Cu, 0x8045304Cu, 0x80453080u, 0u,
                0x804530B8u, 0x804530F0u, 0x80453130u, 0x80453164u, 0x804531A4u,
                0x804531D8u, 0u, 0x8045320Cu, 0x80453248u, 0x8045327Cu,
                0x804532B0u, 0x804532E4u, 0u, 0x80453320u, 0x80453358u,
                0x80453394u, 0x804533CCu, 0x80453404u, 0x80453444u, 0u,
                0u, 0x8045347Cu, 0u, 0u, 0u,
                0u, 0x80456E3Cu, 0x80456E78u, 0x80456EACu, 0x80456EE0u,
                0x80456F20u, 0x80456F5Cu, 0x80456F94u, 0x80456FC8u,
            }},
            {{
                0x804C32B8u, 0x804E4248u, 0x804DDB4Cu, 0x804CB724u, 0x804F4AC0u,
                0x804E16FCu, 0x804DC204u, 0x804E2590u, 0x804E0370u, 0x804E16ECu,
                0x80477E38u, 0x804462C8u, 0x80446524u, 0x80438D38u, 0x80546178u,
                0x804F353Cu, 0x804F3C40u, 0x804F3C68u, 0x804F3E04u,
            }},
            {{
                0x8043A25Cu, 0u, 0x804D7608u, 0u, 0u,
                0x804E2670u, 0u, 0u, 0u, 0u,
                0u, 0u, 0u,
            }},
        },
    }};

    for (const Expected& e : kVersions)
    {
        FakeRdram ram(0x00800000u);
        FakeRdram ram4(0x00400000u);
        // Address 0 is real memory, so a missing setting must not be read from there.
        ram.WriteU32(0x80000000u, 0xDEADBEEFu);

        std::uint32_t next = 1u;
        const auto put = [&](std::uint32_t addr) {
            if (addr == 0u) { return 0u; }
            ram.WriteU32(addr, next);
            return next++;
        };

        std::array<std::uint32_t, 39> toggles{};
        for (std::size_t i = 0; i < toggles.size(); ++i) { toggles[i] = put(e.toggles[i]); }
        std::array<std::uint32_t, 76> css{};
        for (std::size_t i = 0; i < css.size(); ++i)
        {
            css[i] = put(e.css[i / 4u] + static_cast<std::uint32_t>(i % 4u) * 4u);
        }
        std::array<std::uint32_t, 22> globals{};
        for (std::size_t i = 0; i < e.globals.size(); ++i)
        {
            globals[i < 6u ? i : i + 8u] = put(e.globals[i]);
        }
        ram.WordAt(e.stockCount) = 0x030405FFu;
        ram.WordAt(e.prevStockCount) = 0x06070809u;
        const std::array<std::uint32_t, 8> stocks = {3u, 4u, 5u, 0xFFu, 6u, 7u, 8u, 9u};
        for (std::size_t i = 0; i < stocks.size(); ++i) { globals[6u + i] = stocks[i]; }
        ram.WriteU32(e.salty, 1u);
        globals[21] = 1u;

        const auto gotToggles = ReadLegacyRemixToggles(ram.View(), e.variant);
        CHECK(gotToggles.has_value());
        for (std::size_t i = 0; gotToggles && i < toggles.size(); ++i)
        {
            CHECK((*gotToggles)[i] == toggles[i]);
        }
        const auto gotCss = ReadRemixCssPanelSettings(ram.View(), e.variant);
        CHECK(gotCss.has_value() && *gotCss == css);
        const auto gotGlobals = ReadRemixModeGlobals(ram.View(), e.variant);
        CHECK(gotGlobals.has_value() && *gotGlobals == globals);
        CHECK(ReadSaltyRunbackActive(ram.View(), e.variant) == std::optional<bool>{true});

        const std::uint32_t extended = put(e.extendedItems);
        CHECK(ReadExtendedItemToggles(ram.View(), e.variant) == std::optional<std::uint32_t>{extended});
        ram.WriteU32(0x8003CB30u, 77u);
        CHECK(ReadGlobalFrameCounter(ram.View(), e.variant) == std::optional<std::uint32_t>{77u});

        // One setting in the last list.
        std::vector<std::uint32_t> buf(kRemixToggleWalkBufferSize, 0u);
        for (std::uint32_t i = 0; i < 5u; ++i) { ram.WriteU32(e.blockHeads + i * 4u, 0u); }
        ram.WriteU32(e.blockHeads + 16u, 0x80700000u);
        ram.WriteU32(0x80700000u, 1u);
        ram.WriteU32(0x80700004u, 42u);
        ram.WriteU32(0x8070001Cu, 0u);
        const auto walk = ReadRemixTogglesList(ram.View(), e.variant, buf);
        CHECK(walk.status == ToggleWalkStatus::Ok && walk.count == 1u && buf[0] == 42u);

        CHECK(!ReadLegacyRemixToggles(ram4.View(), e.variant).has_value());
        CHECK(!ReadRemixCssPanelSettings(ram4.View(), e.variant).has_value());
        CHECK(!ReadRemixModeGlobals(ram4.View(), e.variant).has_value());
    }
}
} // namespace

int main()
{
    TestScalarsAndNonRemixRejection();
    TestLegacyRemixTogglesAllEntries();
    TestRemixTogglesListAndBoundaries();
    TestCssPanelAndModeGlobalsAllEntriesWithWordSwap();
    TestOlderRemixVersions();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_smash64_remix_memory: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_smash64_remix_memory: all checks passed\n");
    return EXIT_SUCCESS;
}
