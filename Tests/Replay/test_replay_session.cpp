/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/ReplaySession.hpp"

#include "Callback.hpp"
#include "Cheats.hpp"
#include "NetplaySave.hpp"
#include "Replay/RdramView.hpp"
#include "Replay/RmgrFormat.hpp"
#include "RomSettings.hpp"
#include "Settings.hpp"
#include "Version.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace
{
int g_Failures = 0;

void Check(bool cond, const char* expr, int line)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

struct LogEntry
{
    CoreDebugMessageType type;
    std::string message;
};

std::mutex g_LogMutex;
std::vector<LogEntry> g_Logs;

void ClearLogs()
{
    std::lock_guard<std::mutex> lock(g_LogMutex);
    g_Logs.clear();
}

std::vector<LogEntry> SnapshotLogs()
{
    std::lock_guard<std::mutex> lock(g_LogMutex);
    return g_Logs;
}

CoreRomSettings g_MockRom{};
bool g_MockRomAvailable = true;
int g_MockSaveSource = 0;
std::vector<std::uint32_t> g_MockRdram(0x00100000u, 0u);

void WriteBe32(std::uint32_t vaddr, std::uint32_t val)
{
    g_MockRdram[(vaddr & 0x00FFFFFFu) >> 2u] = val;
}

void WriteBe8(std::uint32_t vaddr, std::uint8_t val)
{
    const std::size_t off = vaddr & 0x00FFFFFFu;
    const unsigned shift = 24u - 8u * static_cast<unsigned>(off & 3u);
    std::uint32_t& w = g_MockRdram[off >> 2u];
    w = (w & ~(0xFFu << shift)) | (static_cast<std::uint32_t>(val) << shift);
}

void SetupMinimalVanillaNaMatch(std::uint8_t screen, std::uint8_t status)
{
    std::fill(g_MockRdram.begin(), g_MockRdram.end(), 0u);
    constexpr std::uint32_t kMi = 0x80200000u;
    WriteBe8(0x800A4AD0u, screen);
    WriteBe32(0x800A50E8u, kMi);
    WriteBe8(kMi + 0x11u, status);
    WriteBe8(0x800A4AE2u, 0u);
    WriteBe8(kMi + 0x01u, 0x06u); // Dream Land
    WriteBe8(kMi + 0x02u, 0x03u); // Stock
    WriteBe8(kMi + 0x07u, 0x03u); // 4 stocks
    // Port 0 seated human, ports 1..3 unseated
    WriteBe8(kMi + 0x20u + 0x02u, 0u);
    WriteBe8(kMi + 0x20u + 0x03u, 0u);
    WriteBe8(kMi + 0x20u + 0x0Bu, 3u);
    WriteBe32(kMi + 0x20u + 0x58u, 0x80210000u);
    WriteBe32(0x80210000u + 0x84u, 0x80220000u);
    for (int p = 1; p < 4; ++p)
    {
        WriteBe8(kMi + 0x20u + static_cast<std::uint32_t>(p) * 0x74u + 0x02u, 2u);
    }
    WriteBe32(0x8003B940u, 0x12345678u);
}

struct TempDirGuard
{
    std::filesystem::path path;
    explicit TempDirGuard(const char* tag)
    {
        static std::atomic<int> seq{0};
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
        path = std::filesystem::temp_directory_path() /
               ("rmgk_test_replay_session_" + std::string(tag) + "_" +
                std::to_string(pid) + "_" + std::to_string(seq.fetch_add(1)));
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~TempDirGuard()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

void TestMd5WhitelistAndRomGating()
{
    using namespace rmgk::replay;

    // 1. All 4 confirmed MD5s match (both uppercase and lowercase) and map to canonical GoodNames.
    CHECK(LookupSupportedRomGoodNameByMd5("2B2D6B295106C54216B7FC7A2F14346E") ==
          std::optional<std::string_view>("SmashRemix2.0.1"));
    CHECK(LookupSupportedRomGoodNameByMd5("2b2d6b295106c54216b7fc7a2f14346e") ==
          std::optional<std::string_view>("SmashRemix2.0.1"));
    CHECK(LookupSupportedRomGoodNameByMd5("F7C52568A31AADF26E14DC2B6416B2ED") ==
          std::optional<std::string_view>("Super Smash Bros. (U) [!]"));
    CHECK(LookupSupportedRomGoodNameByMd5("66DB457B130D31A286A23D6E4DD9726E") ==
          std::optional<std::string_view>("Nintendo All-Star! Dairantou Smash Brothers (J) [!]"));
    CHECK(LookupSupportedRomGoodNameByMd5("C963D69990F4D7755D83E052E8158330") ==
          std::optional<std::string_view>("19XX TE 1.6"));

    // 2. Unknown, empty, truncated, or unconfirmed (e.g. 19XXTE J / +EXTRA) MD5s are rejected.
    CHECK(!LookupSupportedRomGoodNameByMd5("").has_value());
    CHECK(!LookupSupportedRomGoodNameByMd5("12072E2D0897A3EEB9928BE86B13F153").has_value());
    CHECK(!LookupSupportedRomGoodNameByMd5("00000000000000000000000000000000").has_value());
    CHECK(!LookupSupportedRomGoodNameByMd5("2B2D6B295106C54216B7FC7A2F14346").has_value());

    TempDirGuard dir("gating");

    // 3. Disabled setting leaves recorder disarmed with zero log messages.
    ClearLogs();
    g_MockRomAvailable = true;
    g_MockRom = {};
    g_MockRom.GoodName = "SmashRemix2.0.1";
    g_MockRom.MD5 = "2B2D6B295106C54216B7FC7A2F14346E";
    OnEmulationStart(false, dir.path);
    CHECK(!IsReplayArmed());
    CHECK(SnapshotLogs().empty());

    // 4. Modified ROM (+EXTRA) with matching GoodName but non-whitelisted MD5 stays disarmed
    // and emits exactly one Info message.
    ClearLogs();
    g_MockRom.GoodName = "SmashRemix2.0.1";
    g_MockRom.MD5 = "DEADBEEFDEADBEEFDEADBEEFDEADBEEF";
    OnEmulationStart(true, dir.path);
    CHECK(!IsReplayArmed());
    {
        const auto logs = SnapshotLogs();
        CHECK(logs.size() == 1u);
        if (logs.size() == 1u)
        {
            CHECK(logs[0].type == CoreDebugMessageType::Info);
            CHECK(logs[0].message.find("unavailable") != std::string::npos);
        }
    }

    // 5. Whitelisted MD5 arms even if mupen64plus.ini GoodName differs, and OnEmulationStop disarms.
    ClearLogs();
    g_MockRom.GoodName = "Custom Ini Name";
    g_MockRom.MD5 = "f7c52568a31aadf26e14dc2b6416b2ed";
    OnEmulationStart(true, dir.path);
    CHECK(IsReplayArmed());
    CHECK(SnapshotLogs().empty());
    OnEmulationStop();
    CHECK(!IsReplayArmed());
}

void TestRollbackContractsAndEndToEndWrite()
{
    using namespace rmgk::replay;

    TempDirGuard dir("rollback_e2e");
    g_MockRomAvailable = true;
    g_MockRom = {};
    g_MockRom.GoodName = "Super Smash Bros. (U) [!]";
    g_MockRom.MD5 = "F7C52568A31AADF26E14DC2B6416B2ED";
    g_MockRom.CountPerOp = 2;
    g_MockRom.SaveType = 0;

    // 1. Contract 1 & 2: OnRollbackSessionStart() and OnRollbackSessionReset(true) both arm
    // BeginRollbackMode() so rollback frames never hit the lazy allocation fallback warning.
    ClearLogs();
    OnEmulationStart(true, dir.path);
    CHECK(IsReplayArmed());

    OnRollbackSessionStart();
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnRollbackFrameFast(0);
    SetupMinimalVanillaNaMatch(0x16u, 5u);
    OnRollbackFrameFast(1);
    OnRollbackConfirmedFast(1);

    // Continue rollback after reset -> spare slabs refilled, no lazy warning!
    OnRollbackSessionReset(true);
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnRollbackFrameFast(0);
    SetupMinimalVanillaNaMatch(0x16u, 5u);
    OnRollbackFrameFast(1);
    OnRollbackConfirmedFast(1);
    CHECK(SnapshotLogs().empty());
    OnEmulationStop();
    CHECK(!IsReplayArmed());

    // 2. Omitting OnRollbackSessionStart() on a fresh session warns once on lazy init,
    // and OnEmulationStop() aborts the active match and flushes the 3rd valid .rmgr file.
    ClearLogs();
    OnEmulationStart(true, dir.path);
    CHECK(IsReplayArmed());
    MarkLoadedFromState();
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnRollbackFrameFast(0);
    OnRollbackFrameFast(1);
    {
        const auto logs = SnapshotLogs();
        CHECK(logs.size() == 1u);
        if (logs.size() == 1u)
        {
            CHECK(logs[0].type == CoreDebugMessageType::Warning);
            CHECK(logs[0].message.find("BeginRollbackMode") != std::string::npos);
        }
    }

    // 3. OnEmulationStop aborts active match, flushes writer, disarms, and leaves 3 valid .rmgr files.
    OnEmulationStop();
    CHECK(!IsReplayArmed());
    int rmgrCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path))
    {
        if (entry.path().extension() == ".rmgr")
        {
            ++rmgrCount;
            std::ifstream f(entry.path(), std::ios::binary);
            char magic[4]{};
            f.read(magic, 4);
            CHECK(std::memcmp(magic, "RMGR", 4) == 0);
        }
    }
    CHECK(rmgrCount == 3);
}
} // namespace

void CoreAddCallbackMessage(CoreDebugMessageType type, std::string message)
{
    std::lock_guard<std::mutex> lock(g_LogMutex);
    g_Logs.push_back({type, std::move(message)});
}

bool CoreGetCurrentRomSettings(CoreRomSettings& settings)
{
    if (!g_MockRomAvailable) { return false; }
    settings = g_MockRom;
    return true;
}

int CoreSettingsGetIntValue(SettingsID) { return 0; }
bool CoreSettingsGetBoolValue(SettingsID) { return false; }
int CoreGetRunningSaveSource() { return g_MockSaveSource; }
bool CoreGetRunningSaveData(CoreNetplaySaveData&, std::uint32_t&) { return false; }
std::uint64_t CoreGetAppliedCheatsGeneration() { return 0; }
bool CoreGetAppliedCheatCodes(std::vector<CoreAppliedCheatCode>& out) { out.clear(); return true; }
bool CoreTryCopyAppliedCheatCodes(std::vector<CoreAppliedCheatCode>& out, std::uint64_t& gen)
{
    out.clear();
    gen = 0;
    return true;
}
std::string CoreGetVersion() { return "test"; }

namespace rmgk::replay
{
RdramView CoreGetRdramView() noexcept
{
    return RdramView(g_MockRdram.data(), g_MockRdram.size() * sizeof(std::uint32_t));
}
} // namespace rmgk::replay

int main()
{
    TestMd5WhitelistAndRomGating();
    TestRollbackContractsAndEndToEndWrite();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_replay_session: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_replay_session: all checks passed\n");
    return EXIT_SUCCESS;
}
