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

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>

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
} // namespace

int main()
{
    TestSaveDataKindMapping();
    TestResolveSaveSourceMatrix();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_save_source: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_save_source: all checks passed\n");
    return EXIT_SUCCESS;
}
