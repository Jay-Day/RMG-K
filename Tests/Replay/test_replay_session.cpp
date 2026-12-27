#include "Replay/ReplaySession.hpp"

#include "Callback.hpp"
#include "Cheats.hpp"
#include "NetplaySave.hpp"
#include "Plugins.hpp"
#include "Replay/RdramView.hpp"
#include "Replay/RmgrFormat.hpp"
#include "Replay/Smash64Format.hpp"
#include "RomSettings.hpp"
#include "Settings.hpp"
#include "Version.hpp"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

// Player names the netplay layer would have published for the four ports.
char recording_player_names[4][32];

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
int g_MockFbEmulation = 1;
bool g_MockDisableSaveLoading = false;
// False after the core's run loop has returned: only the after-stop view stays readable.
bool g_MockRdramLive = true;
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

void SetPlayerNames(const char* p0, const char* p1 = "", const char* p2 = "", const char* p3 = "")
{
    const char* names[4] = {p0, p1, p2, p3};
    for (std::size_t p = 0; p < 4u; ++p)
    {
        std::memset(recording_player_names[p], 0, sizeof(recording_player_names[p]));
        std::strncpy(recording_player_names[p], names[p], sizeof(recording_player_names[p]) - 1u);
    }
}

void UseSmash64UsRom()
{
    g_MockRomAvailable = true;
    g_MockRom = {};
    g_MockRom.GoodName = "Super Smash Bros. (U) [!]";
    g_MockRom.MD5 = "F7C52568A31AADF26E14DC2B6416B2ED";
    g_MockRom.CountPerOp = 2;
    g_MockRom.SaveType = 0;
}

int CountWarningsContaining(const char* needle)
{
    int count = 0;
    for (const LogEntry& entry : SnapshotLogs())
    {
        if (entry.type == CoreDebugMessageType::Warning &&
            entry.message.find(needle) != std::string::npos)
        {
            ++count;
        }
    }
    return count;
}

// A .rmgr file split into its header fields and decompressed event stream.
struct RmgrContents
{
    bool ok = false;
    std::filesystem::path path;
    std::string gameFamily;
    std::string goodName;
    std::string clientName;
    std::uint64_t recordedAtEpochMillis = 0;
    std::array<std::uint8_t, 16> fileId{};
    std::vector<std::uint8_t> events;

    // MatchEnd.endReason and the four MatchResult stock counts sit at the end of the stream:
    // [MatchEnd code][finalFrame i32][endReason u8][MatchResult code][4 x i8].
    bool HasMatchTail() const
    {
        const std::size_t n = this->events.size();
        return n >= 11u && this->events[n - 11u] == static_cast<std::uint8_t>(rmgk::replay::CoreEventCode::MatchEnd) &&
               this->events[n - 5u] == static_cast<std::uint8_t>(rmgk::replay::smash64::Smash64EventCode::MatchResult);
    }
    std::uint8_t EndReason() const { return this->events[this->events.size() - 6u]; }
    std::int32_t FinalFrame() const
    {
        const std::size_t at = this->events.size() - 10u;
        return static_cast<std::int32_t>(
            static_cast<std::uint32_t>(this->events[at]) |
            (static_cast<std::uint32_t>(this->events[at + 1u]) << 8u) |
            (static_cast<std::uint32_t>(this->events[at + 2u]) << 16u) |
            (static_cast<std::uint32_t>(this->events[at + 3u]) << 24u));
    }
    std::int8_t Stocks(std::size_t port) const
    {
        return static_cast<std::int8_t>(this->events[this->events.size() - 4u + port]);
    }

    // Offset of the MatchStart payload, found through the first port's player name.
    // MatchStart is followed immediately by SessionSettings (docs/RMGR_SPEC.md 4.1).
    std::size_t MatchStartPayload(const std::string& firstName) const
    {
        const auto it = std::search(this->events.begin(), this->events.end(),
                                    firstName.begin(), firstName.end());
        return it == this->events.end() ? 0u : static_cast<std::size_t>(it - this->events.begin());
    }
    std::string PlayerName(std::size_t start, std::size_t port) const
    {
        const char* raw = reinterpret_cast<const char*>(this->events.data() + start + port * 32u);
        return std::string(raw, strnlen(raw, 32u));
    }
    std::uint8_t SessionSetting(std::size_t matchStart, std::size_t offset) const
    {
        // Past the 132-byte MatchStart payload comes the SessionSettings code, then its payload.
        return this->events[matchStart + 132u + 1u + offset];
    }
};

std::uint64_t ReadLe(const std::vector<std::uint8_t>& bytes, std::size_t at, std::size_t width)
{
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < width; ++i) { v |= static_cast<std::uint64_t>(bytes[at + i]) << (8u * i); }
    return v;
}

std::string FixedString(const std::vector<std::uint8_t>& bytes, std::size_t at, std::size_t width)
{
    const char* raw = reinterpret_cast<const char*>(bytes.data() + at);
    return std::string(raw, strnlen(raw, width));
}

RmgrContents ReadRmgr(const std::filesystem::path& path)
{
    RmgrContents out;
    out.path = path;
    std::ifstream f(path, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() < rmgk::replay::kHeaderSize || std::memcmp(bytes.data(), "RMGR", 4) != 0 ||
        bytes[4] != rmgk::replay::kContainerVersion)
    {
        return out;
    }
    out.gameFamily = FixedString(bytes, 8u, 16u);
    out.goodName = FixedString(bytes, 24u, 64u);
    out.clientName = FixedString(bytes, 88u, 32u);
    out.recordedAtEpochMillis = ReadLe(bytes, 120u, 8u);
    std::copy_n(bytes.begin() + (rmgk::replay::kHeaderSize - rmgk::replay::kFileIdSize), out.fileId.size(), out.fileId.begin());
    const std::size_t uncompressedLen = static_cast<std::size_t>(ReadLe(bytes, 128u, 4u));
    const std::size_t compressedLen = static_cast<std::size_t>(ReadLe(bytes, 132u, 4u));
    if (rmgk::replay::kHeaderSize + compressedLen != bytes.size()) { return out; }
    out.events.resize(uncompressedLen);
    uLongf destLen = static_cast<uLongf>(uncompressedLen);
    if (uncompress(out.events.data(), &destLen, bytes.data() + rmgk::replay::kHeaderSize,
                   static_cast<uLong>(compressedLen)) != Z_OK || destLen != uncompressedLen)
    {
        return out;
    }
    out.ok = true;
    return out;
}

std::vector<RmgrContents> ReadAllRmgr(const std::filesystem::path& dir)
{
    std::vector<RmgrContents> files;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
    {
        if (entry.path().extension() == ".rmgr") { files.push_back(ReadRmgr(entry.path())); }
    }
    std::sort(files.begin(), files.end(), [](const RmgrContents& a, const RmgrContents& b) {
        return a.recordedAtEpochMillis < b.recordedAtEpochMillis;
    });
    return files;
}

std::size_t CountRmgrFiles(const std::filesystem::path& dir)
{
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
    {
        if (entry.path().extension() == ".rmgr") { ++count; }
    }
    return count;
}

// Waits for the background writer to publish at least `count` files.
bool WaitForRmgrFiles(const std::filesystem::path& dir, std::size_t count)
{
    for (int i = 0; i < 500; ++i)
    {
        if (CountRmgrFiles(dir) >= count) { return true; }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

void FlushWriter()
{
    rmgk::replay::FlushPendingWrites(std::chrono::seconds(10));
}

std::uint64_t NowMillis()
{
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

// Records one offline match start-to-end through the per-frame hook and returns its file.
RmgrContents RecordOfflineMatch(
    const std::filesystem::path& dir, bool loadedFromState, bool netplaySession = true)
{
    using namespace rmgk::replay;
    OnEmulationStart(true, dir, netplaySession);
    if (loadedFromState)
    {
        OnStateLoaded(true);
        SetupMinimalVanillaNaMatch(0x10u, 0u); // the state is of a menu, before the match
        OnFrameSlow();
    }
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnFrameSlow();
    SetupMinimalVanillaNaMatch(0x16u, 5u);
    OnFrameSlow();
    OnEmulationStop();
    FlushWriter();
    std::vector<RmgrContents> files = ReadAllRmgr(dir);
    return files.empty() ? RmgrContents{} : std::move(files.back());
}

void TestMd5WhitelistAndRomGating()
{
    using namespace rmgk::replay;

    // 1. All 6 confirmed MD5s match (both uppercase and lowercase) and map to canonical GoodNames.
    CHECK(LookupSupportedRomGoodNameByMd5("2B2D6B295106C54216B7FC7A2F14346E") ==
          std::optional<std::string_view>("SmashRemix2.0.1"));
    CHECK(LookupSupportedRomGoodNameByMd5("2b2d6b295106c54216b7fc7a2f14346e") ==
          std::optional<std::string_view>("SmashRemix2.0.1"));
    CHECK(LookupSupportedRomGoodNameByMd5("43571020FA5DDB138BBD7F64A8C9C0D4") ==
          std::optional<std::string_view>("SmashRemix2.0.0"));
    CHECK(LookupSupportedRomGoodNameByMd5("18EC45DD6C723AAB1F2D6577C68164F2") ==
          std::optional<std::string_view>("SmashRemix1.5.2"));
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
    {
        const auto logs = SnapshotLogs();
        CHECK(logs.size() == 1u);
        if (logs.size() == 1u)
        {
            CHECK(logs[0].type == CoreDebugMessageType::Info);
            CHECK(logs[0].message.find("watching for a match") != std::string::npos);
        }
    }
    OnEmulationStop();
    CHECK(!IsReplayArmed());

    // 6. No ROM settings available -> disarmed without a message.
    ClearLogs();
    g_MockRomAvailable = false;
    OnEmulationStart(true, dir.path);
    CHECK(!IsReplayArmed());
    CHECK(SnapshotLogs().empty());
    g_MockRomAvailable = true;

    // 7. Per-frame hooks and lifecycle hooks on a disarmed session do nothing and do not crash.
    OnRollbackSessionStart();
    OnRollbackSessionReset(true);
    OnStateLoaded(true);
    OnRollbackFrameFast(0);
    OnRollbackLoadFast(0);
    OnRollbackConfirmedFast(0);
    CHECK(!IsReplayArmed());
    OnEmulationStop();
    CHECK(CountRmgrFiles(dir.path) == 0u);
}

void TestRecordingGate()
{
    using rmgk::replay::ShouldRecordSession;
    CHECK(ShouldRecordSession(true, true, false));
    CHECK(!ShouldRecordSession(false, true, false));
    CHECK(!ShouldRecordSession(true, false, false));
    CHECK(!ShouldRecordSession(true, true, true));
    CHECK(!ShouldRecordSession(false, false, true));
}

void TestRollbackContractsAndEndToEndWrite()
{
    using namespace rmgk::replay;

    TempDirGuard dir("rollback_e2e");
    UseSmash64UsRom();
    SetPlayerNames("Alice", "Bob");

    // 1. OnRollbackSessionStart() and OnRollbackSessionReset(true) both prepare rollback
    // mode, so rollback frames never hit the lazy allocation fallback warning.
    ClearLogs();
    OnEmulationStart(true, dir.path, true);
    CHECK(IsReplayArmed());

    OnRollbackSessionStart();
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnRollbackFrameFast(0);
    SetupMinimalVanillaNaMatch(0x16u, 5u);
    OnRollbackFrameFast(1);
    OnRollbackConfirmedFast(1);

    // Continue rollback after reset: spare slabs are refilled, no lazy warning.
    OnRollbackSessionReset(true);
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnRollbackFrameFast(0);
    SetupMinimalVanillaNaMatch(0x16u, 5u);
    OnRollbackFrameFast(1);
    OnRollbackConfirmedFast(1);
    CHECK(CountWarningsContaining("BeginRollbackMode") == 0);
    OnEmulationStop();
    CHECK(!IsReplayArmed());
    FlushWriter();
    {
        const auto files = ReadAllRmgr(dir.path);
        CHECK(files.size() == 2u);
        if (files.size() == 2u) { CHECK(files[0].fileId != files[1].fileId); }
        for (const RmgrContents& file : files)
        {
            CHECK(file.ok);
            if (!file.ok) { continue; }
            CHECK((file.fileId[6] >> 4) == 4u && (file.fileId[8] & 0xC0u) == 0x80u);
            CHECK(file.gameFamily == "smash64");
            CHECK(file.goodName == "Super Smash Bros. (U) [!]");
            CHECK(file.clientName == "RMG-K test");
            CHECK(file.recordedAtEpochMillis != 0u);
            CHECK(file.HasMatchTail());
            if (!file.HasMatchTail()) { continue; }
            CHECK(file.EndReason() == 1u); // normal end
            CHECK(file.Stocks(0) != -1);
            CHECK(file.Stocks(1) == -1 && file.Stocks(2) == -1 && file.Stocks(3) == -1);
            const std::size_t start = file.MatchStartPayload("Alice");
            CHECK(start > 0u);
            if (start > 0u)
            {
                CHECK(file.PlayerName(start, 0) == "Alice");
                CHECK(file.PlayerName(start, 1) == "Bob");
                CHECK(file.PlayerName(start, 2).empty());
            }
            CHECK(file.path.filename().string().find("-Alice-Bob") != std::string::npos);
        }
    }

    // 2. Omitting OnRollbackSessionStart() on a fresh session warns once on lazy init.
    TempDirGuard lazyDir("rollback_lazy");
    ClearLogs();
    OnEmulationStart(true, lazyDir.path, true);
    CHECK(IsReplayArmed());
    SetupMinimalVanillaNaMatch(0x16u, 1u);
    OnRollbackFrameFast(0);
    OnRollbackFrameFast(1);
    CHECK(CountWarningsContaining("BeginRollbackMode") == 1);

    // 3. OnEmulationStop aborts the active match, disarms, and leaves one valid file.
    OnEmulationStop();
    CHECK(!IsReplayArmed());
    FlushWriter();
    CHECK(CountRmgrFiles(lazyDir.path) == 1u);
}

void TestOfflineFramePath()
{
    using namespace rmgk::replay;

    // The offline and Kaillera path records through OnFrameSlow() without any rollback hook.
    TempDirGuard dir("offline");
    UseSmash64UsRom();
    SetPlayerNames("Alice", "Bob");
    const RmgrContents file = RecordOfflineMatch(dir.path, false);
    CHECK(file.ok);
    if (!file.ok || !file.HasMatchTail()) { return; }
    CHECK(file.EndReason() == 1u);
    CHECK(file.FinalFrame() == 0);
    CHECK(file.Stocks(0) != -1);
    CHECK(file.path.filename().string().find("-Alice-Bob") != std::string::npos);
    const std::size_t start = file.MatchStartPayload("Alice");
    CHECK(start > 0u);
    if (start > 0u) { CHECK(file.PlayerName(start, 1) == "Bob"); }

    // A different name set reaches the stream and the filename (names come from the session).
    TempDirGuard dir2("offline_names");
    SetPlayerNames("Carol", "", "Dave");
    const RmgrContents second = RecordOfflineMatch(dir2.path, false);
    CHECK(second.ok);
    CHECK(second.path.filename().string().find("-Carol-Dave") != std::string::npos);
    const std::size_t start2 = second.MatchStartPayload("Carol");
    CHECK(start2 > 0u);
    if (start2 > 0u)
    {
        CHECK(second.PlayerName(start2, 1).empty());
        CHECK(second.PlayerName(start2, 2) == "Dave");
    }
}

void TestOfflineSessionIgnoresStalePlayerNames()
{
    // recording_player_names is left over from earlier netplay or playback; an offline
    // session must record zeroed names and use the unnamed filename.
    TempDirGuard dir("offline_names");
    UseSmash64UsRom();
    SetPlayerNames("Alice", "Bob");
    const RmgrContents file = RecordOfflineMatch(dir.path, false, false);
    CHECK(file.ok);
    CHECK(file.path.filename().string().find("Alice") == std::string::npos);
    CHECK(file.path.filename().string().find("Bob") == std::string::npos);
    CHECK(file.MatchStartPayload("Alice") == 0u);
    CHECK(file.MatchStartPayload("Bob") == 0u);
    SetPlayerNames("");
}

void TestAbortedMatchReadsRdramAfterStop()
{
    using namespace rmgk::replay;

    // execute() has already returned when OnEmulationStop() runs, so the core no longer
    // reports a live RDRAM view; the aborted match must still get its real port results.
    TempDirGuard dir("abort_after_stop");
    UseSmash64UsRom();
    SetPlayerNames("Alice");

    for (const bool rollback : {false, true})
    {
        OnEmulationStart(true, dir.path, true);
        if (rollback) { OnRollbackSessionStart(); }
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        if (rollback) { OnRollbackFrameFast(0); } else { OnFrameSlow(); }
        g_MockRdramLive = false;
        OnEmulationStop();
        g_MockRdramLive = true;
        CHECK(!IsReplayArmed());
        FlushWriter();
        // Each file name has its own id, so both runs land in the same directory.
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    const auto files = ReadAllRmgr(dir.path);
    CHECK(files.size() == 2u);
    for (const RmgrContents& file : files)
    {
        CHECK(file.ok);
        if (!file.ok || !file.HasMatchTail()) { CHECK(false); continue; }
        CHECK(file.EndReason() == 0u); // aborted
        CHECK(file.FinalFrame() == 0); // stopped after the first ongoing frame
        CHECK(file.Stocks(0) != -1);
        CHECK(file.Stocks(1) == -1 && file.Stocks(2) == -1 && file.Stocks(3) == -1);
    }
}

void TestPluginEnvironmentInSessionSettings()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    SetPlayerNames("Alice");

    const int cases[] = {1, 0, -1};
    const std::uint8_t expected[] = {kFbEmulationOn, kFbEmulationOff, kFbEmulationUnknown};
    for (std::size_t i = 0; i < 3u; ++i)
    {
        g_MockFbEmulation = cases[i];
        TempDirGuard dir("plugin_env");
        const RmgrContents file = RecordOfflineMatch(dir.path, false);
        CHECK(file.ok);
        const std::size_t start = file.ok ? file.MatchStartPayload("Alice") : 0u;
        CHECK(start > 0u);
        if (start == 0u) { continue; }
        CHECK(FixedString(file.events, start + 132u + 1u + 0x10u, 32u) == "mupen64plus-video-GLideN64");
        CHECK(FixedString(file.events, start + 132u + 1u + 0x30u, 32u) == "mupen64plus-rsp-hle");
        CHECK(file.SessionSetting(start, 0x50u) == expected[i]);
    }
    g_MockFbEmulation = 1;
}

void TestSaveSourceInSessionSettings()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    SetPlayerNames("Alice");

    struct Case
    {
        int saveType;
        bool loadedFromState;
        int runningSource;
        bool disableSaveLoading;
        std::uint8_t expected;
    };
    const Case cases[] = {
        {0, false, 0, false, 0}, // the player's own save files
        {0, false, 2, false, 2}, // a save the session supplied
        {0, false, -1, true, 1}, // source unknown, save loading disabled: blank
        {0, false, -1, false, 0}, // source unknown, own save files
        {0, true, 2, false, 3},  // an emulator state replaced the save memory
        {5, false, 0, false, 1}, // ROM without a save is always "blank"
        {5, true, 0, false, 1},
    };
    for (const Case& c : cases)
    {
        g_MockRom.SaveType = c.saveType;
        g_MockSaveSource = c.runningSource;
        g_MockDisableSaveLoading = c.disableSaveLoading;
        TempDirGuard dir("save_source");
        const RmgrContents file = RecordOfflineMatch(dir.path, c.loadedFromState);
        CHECK(file.ok);
        const std::size_t start = file.ok ? file.MatchStartPayload("Alice") : 0u;
        CHECK(start > 0u);
        if (start == 0u) { continue; }
        CHECK(file.SessionSetting(start, 0x0Fu) == c.expected);
        CHECK(file.SessionSetting(start, 0x0Du) == c.saveType);
    }
    g_MockSaveSource = 0;
    g_MockDisableSaveLoading = false;

    // A state load from a previous session does not leak into the next one.
    g_MockRom.SaveType = 0;
    {
        TempDirGuard first("save_source_reset_first");
        TempDirGuard second("save_source_reset_second");
        (void)RecordOfflineMatch(first.path, true);
        const RmgrContents next = RecordOfflineMatch(second.path, false);
        const std::size_t start = next.ok ? next.MatchStartPayload("Alice") : 0u;
        CHECK(start > 0u);
        if (start > 0u) { CHECK(next.SessionSetting(start, 0x0Fu) == 0u); }
    }
}

// A match is recorded from its start or not at all.
void TestStateLoadDropsMatchInProgress()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    SetPlayerNames("Alice");
    const auto frame = [](std::uint8_t screen, std::uint8_t status) {
        SetupMinimalVanillaNaMatch(screen, status);
        OnFrameSlow();
    };

    // 1. A savestate loaded mid-match, into the same or another match: neither half is
    // written, the next match is, and its save memory is still the player's own.
    {
        TempDirGuard dir("state_load");
        OnEmulationStart(true, dir.path, true);
        frame(0x16u, 1u);
        frame(0x16u, 1u);
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnStateLoaded(false);
        frame(0x16u, 1u);
        frame(0x16u, 5u);
        frame(0x18u, 0u);
        frame(0x16u, 0u);
        frame(0x16u, 1u);
        frame(0x16u, 1u);
        frame(0x16u, 5u);
        OnEmulationStop();
        FlushWriter();
        const auto files = ReadAllRmgr(dir.path);
        CHECK(files.size() == 1u);
        if (files.size() == 1u && files[0].HasMatchTail())
        {
            CHECK(files[0].EndReason() == 1u && files[0].FinalFrame() == 1);
            CHECK(files[0].SessionSetting(files[0].MatchStartPayload("Alice"), 0x0Fu) == 0u);
        }
    }

    // 2. A match that had already ended when the state was loaded keeps its file.
    {
        TempDirGuard dir("state_load_after");
        OnEmulationStart(true, dir.path, true);
        OnRollbackSessionStart();
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnRollbackFrameFast(0);
        SetupMinimalVanillaNaMatch(0x16u, 5u);
        OnRollbackFrameFast(1);
        OnStateLoaded(true);
        OnEmulationStop();
        FlushWriter();
        CHECK(CountRmgrFiles(dir.path) == 1u);
    }

    // 3. A late joiner: the state arrives mid-match, then a rollback session starts. The match
    // they joined has no file, through a rollback too; the next one does.
    {
        TempDirGuard dir("late_join");
        ClearLogs();
        OnEmulationStart(true, dir.path, true);
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnStateLoaded(true);
        OnRollbackSessionStart();
        const auto rollbackFrame = [](int n, std::uint8_t screen, std::uint8_t status) {
            SetupMinimalVanillaNaMatch(screen, status);
            OnRollbackFrameFast(n);
        };
        rollbackFrame(0, 0x16u, 1u);
        rollbackFrame(1, 0x16u, 1u);
        OnRollbackLoadFast(0);
        rollbackFrame(1, 0x16u, 1u);
        rollbackFrame(2, 0x16u, 5u);
        rollbackFrame(3, 0x18u, 0u);
        rollbackFrame(4, 0x16u, 0u);
        rollbackFrame(5, 0x16u, 1u);
        rollbackFrame(6, 0x16u, 5u);
        OnRollbackConfirmedFast(6);
        CHECK(CountWarningsContaining("BeginRollbackMode") == 0);
        OnEmulationStop();
        FlushWriter();
        const auto files = ReadAllRmgr(dir.path);
        CHECK(files.size() == 1u);
        if (files.size() == 1u && files[0].HasMatchTail())
        {
            CHECK(files[0].FinalFrame() == 0);
            CHECK(files[0].SessionSetting(files[0].MatchStartPayload("Alice"), 0x0Fu) == 3u);
        }
    }
}

// Every match of a session goes in Replays/<year>/<session>, whoever plays it; the next
// session gets its own folder, and a session without a match gets none.
void TestSessionFolders()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    TempDirGuard dir("session_folders");
    const auto playMatch = []() {
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnFrameSlow();
        SetupMinimalVanillaNaMatch(0x16u, 5u);
        OnFrameSlow();
        SetupMinimalVanillaNaMatch(0x18u, 0u);
        OnFrameSlow();
    };

    SetPlayerNames("Alice");
    OnEmulationStart(true, dir.path, true);
    OnEmulationStop();
    FlushWriter();
    CHECK(std::filesystem::is_empty(dir.path));

    OnEmulationStart(true, dir.path, true);
    playMatch();
    SetPlayerNames("Bob");
    playMatch();
    OnEmulationStop();
    SetPlayerNames("Carol");
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    OnEmulationStart(true, dir.path, true);
    playMatch();
    OnEmulationStop();
    FlushWriter();

    std::size_t aliceFolder = 0;
    std::size_t carolFolder = 0;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir.path))
    {
        if (entry.path().extension() != ".rmgr") { continue; }
        const std::filesystem::path session = entry.path().parent_path();
        CHECK(session.parent_path().parent_path() == dir.path);
        const std::string name = session.filename().string();
        // The name carries the start of the id in the file's header.
        const auto id = ReadRmgr(entry.path()).fileId;
        char idText[10]{};
        std::snprintf(idText, sizeof(idText), "-%02x%02x%02x%02x", id[0], id[1], id[2], id[3]);
        CHECK(entry.path().stem().string().ends_with(idText));
        CHECK(session.parent_path().filename().string() == name.substr(0, 4));
        if (name.ends_with("-Alice")) { ++aliceFolder; }
        if (name.ends_with("-Carol")) { ++carolFolder; }
    }
    CHECK(aliceFolder == 2u);
    CHECK(carolFolder == 1u);
    SetPlayerNames("Alice");
}

void TestRomPatches()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    SetPlayerNames("Alice");
    const auto record = [](const std::filesystem::path& path, SessionRomPatches patches) {
        OnEmulationStart(true, path, true, std::move(patches));
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnFrameSlow();
        SetupMinimalVanillaNaMatch(0x16u, 5u);
        OnFrameSlow();
        OnEmulationStop();
        FlushWriter();
        return ReadAllRmgr(path);
    };
    // MatchStart (133) and SessionSettings (82) come first; these sessions have no cheats or save.
    const auto patchEvents = [](const RmgrContents& file) {
        const std::size_t at = file.MatchStartPayload("Alice") - 1u + 133u + 82u;
        std::vector<std::vector<std::uint8_t>> out;
        for (std::size_t i = at; i + 301u <= file.events.size() && file.events[i] == 0x10u; i += 301u)
        {
            out.emplace_back(file.events.begin() + static_cast<std::ptrdiff_t>(i),
                             file.events.begin() + static_cast<std::ptrdiff_t>(i + 301u));
        }
        return out;
    };

    TempDirGuard patched("patched");
    const auto files = record(patched.path, {{{1u, 0x42u}, {4u, 0x43u}}, {{"stage-list", "STG-abc", 7u}, {"j-gameplay", "", 9u}}});
    CHECK(files.size() == 1u);
    if (files.size() == 1u)
    {
        const auto events = patchEvents(files[0]);
        CHECK(events.size() == 4u);
        if (events.size() == 4u)
        {
            // Fixes are numbered by bit: 1 is fix 0, 4 is fix 2.
            CHECK(events[0][1] == 1u && events[0][2] == 0u && events[0][5] == 0x42u);
            CHECK(events[1][1] == 1u && events[1][2] == 2u && events[1][5] == 0x43u);
            CHECK(events[2][1] == 2u && events[2][5] == 7u);
            CHECK(std::memcmp(events[2].data() + 13u, "stage-list", 11u) == 0);
            CHECK(std::memcmp(events[2].data() + 45u, "STG-abc", 8u) == 0);
            CHECK(events[3][1] == 2u && events[3][5] == 9u && std::memcmp(events[3].data() + 13u, "j-gameplay", 11u) == 0);
        }
    }

    // The next session's ROM is unpatched, and nothing carries over.
    TempDirGuard plain("unpatched");
    const auto plainFiles = record(plain.path, {});
    CHECK(plainFiles.size() == 1u);
    if (plainFiles.size() == 1u) { CHECK(patchEvents(plainFiles[0]).empty()); }

    // A custom pack's option can change anything, so the session isn't recorded.
    TempDirGuard custom("custom_option");
    ClearLogs();
    OnEmulationStart(true, custom.path, true, {{}, {{"custom-mine", "", 1u}}});
    CHECK(!IsReplayArmed());
    CHECK(SnapshotLogs().size() == 1u);
    OnEmulationStop();
}

void TestRollbackLoadAndConfirmHooks()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    SetPlayerNames("Alice");

    // A match that finished on frame 2 stays queued until the rollback window confirms it.
    {
        TempDirGuard dir("confirm");
        OnEmulationStart(true, dir.path, true);
        OnRollbackSessionStart();
        SetupMinimalVanillaNaMatch(0x16u, 7u);
        OnRollbackFrameFast(0);
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnRollbackFrameFast(1);
        SetupMinimalVanillaNaMatch(0x16u, 5u);
        OnRollbackFrameFast(2);
        OnRollbackConfirmedFast(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(CountRmgrFiles(dir.path) == 0u);
        OnRollbackConfirmedFast(2);
        CHECK(WaitForRmgrFiles(dir.path, 1u));
        OnEmulationStop();
        FlushWriter();
        CHECK(CountRmgrFiles(dir.path) == 1u);
    }

    // Rolling back to before the match's first frame throws the speculative match away.
    {
        TempDirGuard dir("load");
        OnEmulationStart(true, dir.path, true);
        OnRollbackSessionStart();
        SetupMinimalVanillaNaMatch(0x16u, 7u);
        OnRollbackFrameFast(0);
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnRollbackFrameFast(1);
        SetupMinimalVanillaNaMatch(0x16u, 5u);
        OnRollbackFrameFast(2);
        OnRollbackLoadFast(0);
        OnRollbackConfirmedFast(5);
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(CountRmgrFiles(dir.path) == 0u);
        OnEmulationStop();
        FlushWriter();
        CHECK(CountRmgrFiles(dir.path) == 0u);
    }
}

void TestRollbackTimestamps()
{
    using namespace rmgk::replay;

    UseSmash64UsRom();
    SetPlayerNames("Alice");

    // Re-simulating a frame after a rollback keeps the first simulation's timestamp,
    // so the recording's time (and file name) does not depend on how often it ran.
    {
        TempDirGuard dir("ts_resim");
        OnEmulationStart(true, dir.path, true);
        OnRollbackSessionStart();
        SetupMinimalVanillaNaMatch(0x16u, 7u);
        OnRollbackFrameFast(0);
        const std::uint64_t before = NowMillis();
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnRollbackFrameFast(1);
        const std::uint64_t after = NowMillis();
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        OnRollbackLoadFast(0);
        SetupMinimalVanillaNaMatch(0x16u, 1u);
        OnRollbackFrameFast(1);
        OnEmulationStop();
        FlushWriter();
        const auto files = ReadAllRmgr(dir.path);
        CHECK(files.size() == 1u);
        if (files.size() == 1u)
        {
            CHECK(files[0].recordedAtEpochMillis >= before);
            CHECK(files[0].recordedAtEpochMillis <= after);
        }
    }

    // A reset starts a new session whose frame numbers begin again at 0: they get fresh
    // timestamps instead of the previous session's.
    {
        TempDirGuard dir("ts_reset");
        OnEmulationStart(true, dir.path, true);
        OnRollbackSessionStart();
        for (int session = 0; session < 2; ++session)
        {
            SetupMinimalVanillaNaMatch(0x16u, 7u);
            OnRollbackFrameFast(0);
            SetupMinimalVanillaNaMatch(0x16u, 1u);
            OnRollbackFrameFast(1);
            SetupMinimalVanillaNaMatch(0x16u, 5u);
            OnRollbackFrameFast(2);
            OnRollbackSessionReset(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
        OnEmulationStop();
        FlushWriter();
        const auto files = ReadAllRmgr(dir.path);
        CHECK(files.size() == 2u);
        if (files.size() == 2u)
        {
            CHECK(files[1].recordedAtEpochMillis >= files[0].recordedAtEpochMillis + 40u);
        }
    }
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
bool CoreSettingsGetBoolValue(SettingsID id)
{
    return id == SettingsID::Core_DisableSaveFileLoading && g_MockDisableSaveLoading;
}
bool CorePluginsGetCurrent(CorePluginType type, CorePlugin& plugin)
{
    if (type == CorePluginType::Gfx) { plugin = {"mupen64plus-video-GLideN64.dll", "GLideN64", type}; return true; }
    if (type == CorePluginType::Rsp) { plugin = {"C:\\RMG\\Plugin\\RSP\\mupen64plus-rsp-hle.dll", "HLE", type}; return true; }
    return false;
}
int CorePluginsGetGfxFrameBufferEmulation() { return g_MockFbEmulation; }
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
    if (!g_MockRdramLive) { return RdramView(); }
    return RdramView(g_MockRdram.data(), g_MockRdram.size() * sizeof(std::uint32_t));
}

RdramView CoreGetRdramViewAfterStop(std::size_t byteSize) noexcept
{
    if (byteSize == 0) { return RdramView(); }
    return RdramView(g_MockRdram.data(), std::min(byteSize, g_MockRdram.size() * sizeof(std::uint32_t)));
}
} // namespace rmgk::replay

int main()
{
    TestMd5WhitelistAndRomGating();
    TestRecordingGate();
    TestRollbackContractsAndEndToEndWrite();
    TestOfflineFramePath();
    TestOfflineSessionIgnoresStalePlayerNames();
    TestAbortedMatchReadsRdramAfterStop();
    TestSaveSourceInSessionSettings();
    TestPluginEnvironmentInSessionSettings();
    TestStateLoadDropsMatchInProgress();
    TestSessionFolders();
    TestRomPatches();
    TestRollbackLoadAndConfirmHooks();
    TestRollbackTimestamps();

    if (g_Failures != 0)
    {
        std::fprintf(stderr, "test_replay_session: %d check(s) failed\n", g_Failures);
        return EXIT_FAILURE;
    }

    std::printf("test_replay_session: all checks passed\n");
    return EXIT_SUCCESS;
}
