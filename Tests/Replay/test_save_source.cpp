/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
extern "C" {
#include "main/save_source.h"
}

#include "Cheats.hpp"

#include <array>
#include <cstddef>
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

void TestSaveDataKindMapping()
{
    CHECK(main_save_data_kind_for_savetype(SAVETYPE_EEPROM_4K) == M64SAVEDATA_EEPROM);
    CHECK(main_save_data_kind_for_savetype(SAVETYPE_EEPROM_16K) == M64SAVEDATA_EEPROM);
    CHECK(main_save_data_kind_for_savetype(SAVETYPE_SRAM) == M64SAVEDATA_SRAM);
    CHECK(main_save_data_kind_for_savetype(SAVETYPE_FLASH_RAM) == M64SAVEDATA_FLASHRAM);
    CHECK(main_save_data_kind_for_savetype(SAVETYPE_CONTROLLER_PACK) == -1);
    CHECK(main_save_data_kind_for_savetype(SAVETYPE_NONE) == -1);
    CHECK(main_save_data_kind_for_savetype(0xFFu) == -1);
}

void TestResolveSaveSourceMatrix()
{
    const std::array<unsigned char, 4> cartridgeTypes = {
        SAVETYPE_EEPROM_4K,
        SAVETYPE_EEPROM_16K,
        SAVETYPE_SRAM,
        SAVETYPE_FLASH_RAM,
    };
    const std::array<int, 4> expectedKind = {
        M64SAVEDATA_EEPROM,
        M64SAVEDATA_EEPROM,
        M64SAVEDATA_SRAM,
        M64SAVEDATA_FLASHRAM,
    };

    // 1. Cartridge save types across sandbox off/on, matching/mismatched slot, NULL sizes, disable flag.
    for (std::size_t idx = 0; idx < cartridgeTypes.size(); ++idx)
    {
        const unsigned char st = cartridgeTypes[idx];
        const int kind = expectedKind[idx];
        const size_t emptySizes[M64SAVEDATA_KINDS] = {0, 0, 0};

        // Sandbox inactive: 0 = own save files unless DisableSaveFileLoading is set (1 = blank).
        CHECK(main_resolve_save_source(st, 0, emptySizes, 0) == 0);
        CHECK(main_resolve_save_source(st, 0, emptySizes, 1) == 1);
        CHECK(main_resolve_save_source(st, 0, nullptr, 0) == 0);
        CHECK(main_resolve_save_source(st, 0, nullptr, 1) == 1);

        // Sandbox active with matching slot > 0 -> 2 (session-supplied), regardless of disable flag.
        size_t matchingSizes[M64SAVEDATA_KINDS] = {0, 0, 0};
        matchingSizes[kind] = 2048u;
        CHECK(main_resolve_save_source(st, 1, matchingSizes, 0) == 2);
        CHECK(main_resolve_save_source(st, 1, matchingSizes, 1) == 2);

        // Sandbox active with ONLY mismatched slots > 0 -> 1 (blank), NOT 2!
        size_t mismatchedSizes[M64SAVEDATA_KINDS] = {2048u, 32768u, 131072u};
        mismatchedSizes[kind] = 0u;
        CHECK(main_resolve_save_source(st, 1, mismatchedSizes, 0) == 1);
        CHECK(main_resolve_save_source(st, 1, mismatchedSizes, 1) == 1);

        // Sandbox active with all zero or NULL sizes -> 1 (blank).
        CHECK(main_resolve_save_source(st, 1, emptySizes, 0) == 1);
        CHECK(main_resolve_save_source(st, 1, nullptr, 0) == 1);
    }

    // 2. Non-cartridge save types (Controller Pak, None, unknown) always resolve to 1 (blank).
    const size_t allFull[M64SAVEDATA_KINDS] = {2048u, 32768u, 131072u};
    for (unsigned char st : {static_cast<unsigned char>(SAVETYPE_CONTROLLER_PACK),
                             static_cast<unsigned char>(SAVETYPE_NONE),
                             static_cast<unsigned char>(0xFEu)})
    {
        for (int sandbox : {0, 1})
        {
            for (int disable : {0, 1})
            {
                CHECK(main_resolve_save_source(st, sandbox, allFull, disable) == 1);
                CHECK(main_resolve_save_source(st, sandbox, nullptr, disable) == 1);
            }
        }
    }
}

void TestAppliedCheatBuilder()
{
    // 1. CoreCombineCheatCodeAndOption valid & failure paths.
    {
        int32_t combined = 0;
        CoreCheatCode code{};
        code.Address = 0x80123456u;
        code.Value = 0x8000;
        code.UseOptions = true;
        code.OptionIndex = 2;
        code.OptionSize = 2;

        CoreCheatOption opt{};
        opt.Name = "Dream Land";
        opt.Value = 0x2A;
        opt.Size = 2;
        CHECK(CoreCombineCheatCodeAndOption(code, opt, combined) && combined == 0x802A);

        // Full 4-nibble replacement.
        code.OptionIndex = 0;
        code.OptionSize = 4;
        opt.Size = 4;
        opt.Value = 0x1234;
        CHECK(CoreCombineCheatCodeAndOption(code, opt, combined) && combined == 0x1234);

        // Failure cases: UseOptions=false, mismatched size, non-positive size, out-of-range index.
        CoreCheatCode noOpt = code;
        noOpt.UseOptions = false;
        CHECK(!CoreCombineCheatCodeAndOption(noOpt, opt, combined));

        CoreCheatOption badSize = opt;
        badSize.Size = 2;
        CHECK(!CoreCombineCheatCodeAndOption(code, badSize, combined));

        CoreCheatCode zeroSize = code;
        zeroSize.OptionSize = 0;
        CoreCheatOption optZero = opt;
        optZero.Size = 0;
        CHECK(!CoreCombineCheatCodeAndOption(zeroSize, optZero, combined));

        CoreCheatCode badIdx = code;
        badIdx.OptionIndex = 3;
        badIdx.OptionSize = 2;
        CoreCheatOption opt2 = opt;
        opt2.Size = 2;
        CHECK(!CoreCombineCheatCodeAndOption(badIdx, opt2, combined));
    }

    // 2. CoreBuildAppliedCheatCodes: grouping, ordering, option combining, and skip paths.
    {
        // Cheat 0: two plain codes.
        CoreLoadedCheatEntry c0{};
        c0.Cheat.Name = "PlainCheat";
        c0.Cheat.CheatCodes = {
            {0x80001000u, 0x0001, false, 0, 0},
            {0x80001004u, 0x0002, false, 0, 0},
        };

        // Cheat 1: option-bearing cheat (matches both local and netplay option cheats).
        CoreLoadedCheatEntry c1{};
        c1.Cheat.Name = "OptionCheat";
        c1.Cheat.CheatCodes = {
            {0x80002000u, 0xAB00, true, 2, 2},
            {0x80002004u, 0x00CD, false, 0, 0},
        };
        c1.Option = {"Opt", 0x3F, 2};

        // Cheat 2: mix of a valid code and two failing option codes (missing/mismatched option & OOB index).
        CoreLoadedCheatEntry c2{};
        c2.Cheat.Name = "PartialSkipCheat";
        c2.Cheat.CheatCodes = {
            {0x80003000u, 0x0000, true, 2, 2},  // missing option (Option.Size == 0) -> skipped
            {0x80003004u, 0x7777, false, 0, 0}, // plain code -> kept with CheatIndex == 2
            {0x80003008u, 0x0000, true, 5, 2},  // out-of-range OptionIndex -> skipped
        };

        // Empty list produces empty output (clearing any stale entries in out).
        std::vector<CoreAppliedCheatCode> out = {{99u, 1u, 2u}};
        CoreBuildAppliedCheatCodes({}, out);
        CHECK(out.empty());

        const std::array<CoreLoadedCheatEntry, 3> loaded = {c0, c1, c2};
        CoreBuildAppliedCheatCodes(loaded, out);
        CHECK(out.size() == 5u);
        if (out.size() == 5u)
        {
            CHECK(out[0].CheatIndex == 0u && out[0].Address == 0x80001000u && out[0].Value == 0x0001u);
            CHECK(out[1].CheatIndex == 0u && out[1].Address == 0x80001004u && out[1].Value == 0x0002u);
            CHECK(out[2].CheatIndex == 1u && out[2].Address == 0x80002000u && out[2].Value == 0xAB3Fu);
            CHECK(out[3].CheatIndex == 1u && out[3].Address == 0x80002004u && out[3].Value == 0x00CDu);
            CHECK(out[4].CheatIndex == 2u && out[4].Address == 0x80003004u && out[4].Value == 0x7777u);
        }
    }
}
} // namespace

int main()
{
    TestSaveDataKindMapping();
    TestResolveSaveSourceMatrix();
    TestAppliedCheatBuilder();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_save_source: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_save_source: all checks passed\n");
    return EXIT_SUCCESS;
}
