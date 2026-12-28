#include "Callback.hpp"
#include "Replay/AsyncFileWriter.hpp"
#include "Replay/RmgrWriter.hpp"

#include <zlib.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace
{
std::mutex g_WarnMutex;
std::vector<std::string> g_Warnings;

void ClearWarnings()
{
    std::lock_guard<std::mutex> lock(g_WarnMutex);
    g_Warnings.clear();
}

std::vector<std::string> GetWarnings()
{
    std::lock_guard<std::mutex> lock(g_WarnMutex);
    return g_Warnings;
}

bool HasWarningContaining(const char* needle)
{
    for (const std::string& msg : GetWarnings())
    {
        if (msg.find(needle) != std::string::npos) { return true; }
    }
    return false;
}

std::atomic<int> g_Failures{0};

void Check(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_Failures;
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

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

std::vector<std::uint8_t> ReadFileBytes(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(
        std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool DecompressRmgrFile(const std::filesystem::path& path, std::vector<std::uint8_t>& outStream)
{
    const auto fileBytes = ReadFileBytes(path);
    if (fileBytes.size() < rmgk::replay::kHeaderSize) { return false; }
    if (std::memcmp(fileBytes.data(), "RMGR", 4) != 0) { return false; }
    if (fileBytes[0x04] != rmgk::replay::kContainerVersion) { return false; }
    const std::uint32_t uncompLen = ReadLe32(fileBytes.data() + 0x80);
    const std::uint32_t compLen = ReadLe32(fileBytes.data() + 0x84);
    if (fileBytes.size() != rmgk::replay::kHeaderSize + compLen) { return false; }
    outStream.resize(uncompLen);
    uLongf destLen = uncompLen;
    return uncompress(outStream.data(), &destLen,
                      fileBytes.data() + rmgk::replay::kHeaderSize, compLen) == Z_OK &&
           destLen == uncompLen;
}

struct TempDirGuard
{
    std::filesystem::path path;

    explicit TempDirGuard(const std::string& tag)
    {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        this->path = std::filesystem::temp_directory_path() /
                     ("rmgk_aw_" + tag + "_" + std::to_string(now));
        std::filesystem::create_directories(this->path);
    }

    ~TempDirGuard()
    {
        std::error_code ec;
        std::filesystem::remove_all(this->path, ec);
    }
};

#ifndef _WIN32
struct PermGuard
{
    std::filesystem::path path;
    std::filesystem::perms restore;

    ~PermGuard()
    {
        std::error_code ec;
        std::filesystem::permissions(this->path, this->restore, ec);
    }
};
#endif

// Synchronization gate used to pause the worker deterministically on its first job.
struct WorkerGate
{
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;

    void OnJobStart()
    {
        std::unique_lock<std::mutex> lock(this->mutex);
        if (!this->entered)
        {
            this->entered = true;
            this->cv.notify_all();
            this->cv.wait(lock, [this]() { return this->released; });
        }
    }

    void WaitEntered()
    {
        std::unique_lock<std::mutex> lock(this->mutex);
        this->cv.wait(lock, [this]() { return this->entered; });
    }

    void Release()
    {
        std::lock_guard<std::mutex> lock(this->mutex);
        this->released = true;
        this->cv.notify_all();
    }
};

rmgk::replay::RmgrWriter::DetachedStream MakeValidStream(std::int32_t finalFrame)
{
    rmgk::replay::RmgrWriter w;
    CHECK(w.WriteEventPayloads({}));
    CHECK(w.WriteMatchEnd({finalFrame, rmgk::replay::MatchEndReason::Normal}));
    return w.Detach();
}

void TestDeflateRoundTrip()
{
    using namespace rmgk::replay;

    TempDirGuard dir("roundtrip");
    ClearWarnings();

    RmgrWriter w;
    CHECK(w.WriteEventPayloads({}));
    MatchStartData start;
    start.playerNames = {"Alice", "Bob", "", ""};
    start.slotType = {SlotType::Human, SlotType::Human, SlotType::Empty, SlotType::Empty};
    CHECK(w.WriteMatchStart(start));
    CHECK(w.WriteSessionSettings({1u, 0u, -1, 1u, 2u, 0u, 1u}));
    CHECK(w.WriteCheatCode({0, 0u, 0x80112233u, 0x00001234u}));
    CHECK(w.WriteSaveData({SaveKind::Eeprom, std::vector<std::uint8_t>(512u, 0x5Au)}, 0));
    CHECK(w.WriteSaveData({SaveKind::Sram, {0x04, 0x03, 0x02, 0x01, 0x08, 0x07, 0x06, 0x05}}, 0));
    for (int f = 0; f < 28000; ++f)
    {
        CHECK(w.WriteInputFrame({f, 0u, static_cast<std::uint16_t>(f & 0xFFFF), 10, -10}));
    }
    CHECK(w.WriteMatchEnd({27999, MatchEndReason::Normal}));
    const std::vector<std::uint8_t> expectedStream = w.CopyBytes();

    WriteJob job;
    job.targetPath = dir.path / "sub" / "match.rmgr";
    job.header.goodName = "Super Smash Bros. (U) [!]";
    job.header.clientName = "RMG-K test";
    job.header.recordedAtEpochMillis = 1796157856283ull;
    for (std::size_t i = 0; i < job.header.fileId.size(); ++i)
    {
        job.header.fileId[i] = static_cast<std::uint8_t>(0x10u + i);
    }
    const auto expectedFileId = job.header.fileId;
    job.events = w.Detach();

    {
        AsyncFileWriter writer;
        CHECK(writer.Start());
        CHECK(writer.Enqueue(std::move(job)));
        // milliseconds::max() must clamp cleanly without overflowing wait_for.
        writer.Shutdown(std::chrono::milliseconds::max());
    }
    CHECK(GetWarnings().empty());

    std::vector<std::uint8_t> decompressed;
    CHECK(DecompressRmgrFile(dir.path / "sub" / "match.rmgr", decompressed));
    CHECK(decompressed == expectedStream);

    const auto published = ReadFileBytes(dir.path / "sub" / "match.rmgr");
    CHECK(published.size() >= 0x88u + 16u);
    if (published.size() >= 0x88u + 16u)
    {
        CHECK(std::memcmp(published.data() + 0x88, expectedFileId.data(), 16) == 0);
    }
}

void TestValidationLifecycleAndConcurrentShutdown()
{
    using namespace rmgk::replay;

    TempDirGuard dir("lifecycle");

    // 1. Enqueue before Start() warns and rejects.
    ClearWarnings();
    {
        AsyncFileWriter writer;
        CHECK(!writer.Enqueue({dir.path / "early.rmgr", {}, MakeValidStream(1)}));
        CHECK(HasWarningContaining("not started"));
    }

    // 2. Empty, failed, and MatchEnd-less streams rejected with warnings.
    {
        WorkerGate gate;
        AsyncFileWriter writer(AsyncFileWriter::kDefaultMaxQueuedJobs,
                               [&gate]() { gate.OnJobStart(); });
        CHECK(writer.Start());

        ClearWarnings();
        CHECK(!writer.Enqueue({dir.path / "empty.rmgr", {}, {}}));
        CHECK(HasWarningContaining("empty event stream"));

        ClearWarnings();
        RmgrWriter bad;
        CHECK(!bad.WriteInputFrame({0, 99u, 0u, 0, 0}));
        CHECK(!writer.Enqueue({dir.path / "failed.rmgr", {}, bad.Detach()}));
        CHECK(HasWarningContaining("failed event stream"));

        ClearWarnings();
        RmgrWriter noEnd;
        CHECK(noEnd.WriteEventPayloads({}));
        CHECK(!writer.Enqueue({dir.path / "no_end.rmgr", {}, noEnd.Detach()}));
        CHECK(HasWarningContaining("MatchEnd"));

        // 3. Concurrent Shutdown() calls serialize and both wait for the in-flight write to publish.
        const std::filesystem::path target = dir.path / "concurrent_shutdown.rmgr";
        CHECK(writer.Enqueue({target, {}, MakeValidStream(42)}));
        gate.WaitEntered();

        bool t1SawFile = false;
        bool t2SawFile = false;
        std::thread t1([&]() {
            writer.Shutdown(std::chrono::seconds(10));
            t1SawFile = std::filesystem::exists(target);
        });
        std::thread t2([&]() {
            writer.Shutdown(std::chrono::seconds(10));
            t2SawFile = std::filesystem::exists(target);
        });
        gate.Release();
        t1.join();
        t2.join();
        CHECK(t1SawFile && t2SawFile);

        // 4. Enqueue and Start() after Shutdown() warn and reject (one-shot shutdown).
        ClearWarnings();
        CHECK(!writer.Start());
        CHECK(HasWarningContaining("after shutdown"));
        ClearWarnings();
        CHECK(!writer.Enqueue({dir.path / "after.rmgr", {}, MakeValidStream(99)}));
        CHECK(HasWarningContaining("shutting down"));
    }
}

void TestFailureCleanupAndReadOnlyDir()
{
    using namespace rmgk::replay;

    TempDirGuard dir("cleanup");

    // 1. Uncreatable parent directory warns with OS detail and leaves no target file.
    ClearWarnings();
    const std::filesystem::path blocker = dir.path / "not_a_dir";
    {
        std::ofstream f(blocker, std::ios::binary);
        f << "x";
    }
    {
        AsyncFileWriter writer;
        CHECK(writer.Start());
        CHECK(writer.Enqueue({blocker / "fail.rmgr", {}, MakeValidStream(1)}));
        writer.Shutdown(std::chrono::seconds(5));
    }
    CHECK(!GetWarnings().empty());
    CHECK(!std::filesystem::exists(blocker / "fail.rmgr"));

#ifndef _WIN32
    // 2. Unwritable directory fails cleanly with zero stray .tmp files (skipped if running as root).
    if (::geteuid() != 0)
    {
        ClearWarnings();
        const std::filesystem::path roDir = dir.path / "readonly";
        std::filesystem::create_directories(roDir);
        PermGuard permGuard{roDir, std::filesystem::perms::owner_all};
        std::filesystem::permissions(
            roDir, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
        {
            AsyncFileWriter writer;
            CHECK(writer.Start());
            CHECK(writer.Enqueue({roDir / "cant_write.rmgr", {}, MakeValidStream(2)}));
            writer.Shutdown(std::chrono::seconds(5));
        }
        CHECK(!GetWarnings().empty());
        CHECK(std::filesystem::is_empty(roDir));
    }
#endif
}

void TestTwoWritersRacing()
{
    using namespace rmgk::replay;

    TempDirGuard dir("race");
    ClearWarnings();
    const std::filesystem::path sharedTarget = dir.path / "race.rmgr";
    constexpr int kPerWriter = 100;

    {
        AsyncFileWriter w1(kPerWriter);
        AsyncFileWriter w2(kPerWriter);
        CHECK(w1.Start() && w2.Start());

        auto enqueueBatch = [&](AsyncFileWriter& writer, int baseId) {
            for (int i = 0; i < kPerWriter; ++i)
            {
                CHECK(writer.Enqueue({sharedTarget, {}, MakeValidStream(baseId + i)}));
            }
        };

        std::thread t1(enqueueBatch, std::ref(w1), 0);
        std::thread t2(enqueueBatch, std::ref(w2), kPerWriter);
        t1.join();
        t2.join();

        w1.Shutdown(std::chrono::seconds(30));
        w2.Shutdown(std::chrono::seconds(30));
    }

    CHECK(GetWarnings().empty());
    std::set<std::int32_t> seenIds;
    int rmgrCount = 0;
    int tmpCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(dir.path))
    {
        if (entry.path().extension() == ".tmp")
        {
            ++tmpCount;
            continue;
        }
        if (entry.path().extension() == ".rmgr")
        {
            ++rmgrCount;
            std::vector<std::uint8_t> stream;
            CHECK(DecompressRmgrFile(entry.path(), stream));
            const std::size_t endPayloadPos = stream.size() - kMatchEndPayloadSize;
            CHECK(stream.size() >= kMatchEndPayloadSize + 1u);
            CHECK(stream[endPayloadPos - 1u] == static_cast<std::uint8_t>(CoreEventCode::MatchEnd));
            seenIds.insert(ReadLeS32(stream.data() + endPayloadPos));
        }
    }
    CHECK(tmpCount == 0);
    CHECK(rmgrCount == 2 * kPerWriter);
    CHECK(seenIds.size() == static_cast<std::size_t>(2 * kPerWriter));
}

void TestDeterministicOverflowAndShutdownTimeout()
{
    using namespace rmgk::replay;

    TempDirGuard dir("det");

    // 1. Deterministic queue overflow: hold 1 job in flight, fill ring of size 2, 4th rejects.
    ClearWarnings();
    {
        WorkerGate gate;
        AsyncFileWriter writer(2u, [&gate]() { gate.OnJobStart(); });
        CHECK(writer.Start());

        CHECK(writer.Enqueue({dir.path / "ov_0.rmgr", {}, MakeValidStream(0)}));
        gate.WaitEntered();

        CHECK(writer.Enqueue({dir.path / "ov_1.rmgr", {}, MakeValidStream(1)}));
        CHECK(writer.Enqueue({dir.path / "ov_2.rmgr", {}, MakeValidStream(2)}));
        CHECK(!writer.Enqueue({dir.path / "ov_3.rmgr", {}, MakeValidStream(3)}));
        CHECK(HasWarningContaining("queue full"));

        gate.Release();
        writer.Shutdown(std::chrono::seconds(10));
    }
    CHECK(std::filesystem::exists(dir.path / "ov_0.rmgr"));
    CHECK(std::filesystem::exists(dir.path / "ov_1.rmgr"));
    CHECK(std::filesystem::exists(dir.path / "ov_2.rmgr"));
    CHECK(!std::filesystem::exists(dir.path / "ov_3.rmgr"));

    // 2. Deterministic Shutdown(1ms) timeout: drops queued jobs 1 & 2, still finishes in-flight job 0.
    ClearWarnings();
    {
        WorkerGate gate;
        AsyncFileWriter writer(4u, [&gate]() { gate.OnJobStart(); });
        CHECK(writer.Start());

        CHECK(writer.Enqueue({dir.path / "to_0.rmgr", {}, MakeValidStream(10)}));
        gate.WaitEntered();

        CHECK(writer.Enqueue({dir.path / "to_1.rmgr", {}, MakeValidStream(11)}));
        CHECK(writer.Enqueue({dir.path / "to_2.rmgr", {}, MakeValidStream(12)}));

        std::atomic<bool> shutdownReturned{false};
        std::thread shutThread([&]() {
            writer.Shutdown(std::chrono::milliseconds(1));
            shutdownReturned.store(true);
        });

        // Wait well past 1ms while job 0 is blocked; Shutdown must wait for job 0 before returning.
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CHECK(!shutdownReturned.load());

        gate.Release();
        shutThread.join();
        CHECK(shutdownReturned.load());
        CHECK(HasWarningContaining("dropped 2 queued"));
        CHECK(HasWarningContaining("in-flight"));
    }
    CHECK(std::filesystem::exists(dir.path / "to_0.rmgr"));
    CHECK(!std::filesystem::exists(dir.path / "to_1.rmgr"));
    CHECK(!std::filesystem::exists(dir.path / "to_2.rmgr"));
}

void TestWorkerFileNamingAndCollisionSuffixes()
{
    using namespace rmgk::replay;

    struct ScopedTz
    {
        bool hadPrev = false;
        std::string prev;
        explicit ScopedTz(const char* tz)
        {
            if (const char* cur = std::getenv("TZ"))
            {
                hadPrev = true;
                prev = cur;
            }
#ifdef _WIN32
            _putenv_s("TZ", tz);
            _tzset();
#else
            setenv("TZ", tz, 1);
            tzset();
#endif
        }
        ~ScopedTz()
        {
#ifdef _WIN32
            _putenv_s("TZ", hadPrev ? prev.c_str() : "");
            _tzset();
#else
            if (hadPrev) { setenv("TZ", prev.c_str(), 1); }
            else { unsetenv("TZ"); }
            tzset();
#endif
        }
    };

    auto makeNames = [](const char* p0, const char* p1, const char* p2, const char* p3) {
        std::array<std::array<char, 32>, 4> out{};
        const char* src[4] = {p0, p1, p2, p3};
        for (std::size_t i = 0; i < 4u; ++i)
        {
            if (src[i] != nullptr)
            {
                const std::size_t n = std::min<std::size_t>(std::strlen(src[i]), 31u);
                std::memcpy(out[i].data(), src[i], n);
            }
        }
        return out;
    };

    // Pin TZ to UTC+9 (POSIX "JST-9", no DST) with fixed epoch 1700000000123 ms
    // (2023-11-14 22:13:20 UTC == 2023-11-15 07:13:20 JST) and assert literal strings so a
    // gmtime_r mutant fails even when CI runs under TZ=UTC.
    ScopedTz tzGuard("JST-9");
    const std::uint64_t epochMs = 1700000000123ULL;

    // Every stem ends in the first 8 hex digits of the file's id.
    std::array<std::uint8_t, kFileIdSize> fileId{0x3Fu, 0x9Au, 0x0Cu, 0x71u, 0xFFu};
    CHECK(BuildReplayFileStem(epochMs, makeNames("Alice", "Bob", "", ""), fileId) ==
          "20231115-071320-Alice-Bob-3f9a0c71");
    CHECK(BuildReplayFileStem(epochMs, makeNames("", "", "", ""), fileId) ==
          "20231115-071320-3f9a0c71");
    // The stem without its id, for the checks of the rest below.
    const auto nameStem = [&](const std::array<std::array<char, 32>, 4>& names) {
        const std::string stem = BuildReplayFileStem(epochMs, names, fileId);
        CHECK(stem.ends_with("-3f9a0c71"));
        return stem.substr(0, stem.size() - 9u);
    };

    // 1. Empty names -> literal local-time date only.
    CHECK(nameStem(makeNames("", "", "", "")) == "20231115-071320");

    // 2. Normal 2P names.
    CHECK(nameStem(makeNames("Alice", "Bob", "", "")) ==
          "20231115-071320-Alice-Bob");

    // 3. Sparse ports + illegal filename chars replaced with '_' + 24-byte cap.
    const auto tricky = makeNames(
        "A/B\\C:D*E?F\"G<H>I|J",
        "",
        "123456789012345678901234EXTRA",
        "P4");
    CHECK(nameStem(tricky) ==
          "20231115-071320-A_B_C_D_E_F_G_H_I_J-123456789012345678901234-P4");

    // Names of 31 and 32 bytes (a full field has no terminator) are both capped at 24 bytes.
    {
        std::array<std::array<char, 32>, 4> full{};
        full[0].fill('a');
        full[1].fill('b');
        full[1][31] = '\0';
        CHECK(nameStem(full) ==
              "20231115-071320-" + std::string(24u, 'a') + "-" + std::string(24u, 'b'));
    }

    // 4. Control characters 0x01-0x1F sanitized to '_'.
    CHECK(nameStem(makeNames("A\x01\t\n\x1F" "B", "", "", "")) ==
          "20231115-071320-A____B");

    // 5. Invalid UTF-8 bytes preserved verbatim.
    CHECK(nameStem(makeNames("\xFF\xFE" "raw", "", "", "")) ==
          std::string("20231115-071320-\xFF\xFE" "raw"));

    // 6. The 24-byte cap never splits a multi-byte UTF-8 character: a character that would
    // straddle byte 24 is dropped whole, one that ends exactly at byte 24 is kept.
    const std::string multiCut = std::string(23u, 'a') + "\xE3\x81\x82"; // 23 'a' + 3-byte Hiragana 'a'
    CHECK(nameStem(makeNames(multiCut.c_str(), "", "", "")) ==
          "20231115-071320-" + std::string(23u, 'a'));
    const std::string multiCut2 = std::string(22u, 'a') + "\xE3\x81\x82";
    CHECK(nameStem(makeNames(multiCut2.c_str(), "", "", "")) ==
          "20231115-071320-" + std::string(22u, 'a'));
    const std::string multiFit = std::string(21u, 'a') + "\xE3\x81\x82" + "zz";
    CHECK(nameStem(makeNames(multiFit.c_str(), "", "", "")) ==
          "20231115-071320-" + std::string(21u, 'a') + "\xE3\x81\x82");

    // Session folder names: full when they fit, names cut evenly when they don't (never inside
    // a UTF-8 character), the date alone as a last resort, and no space or dot at the end.
    {
        const std::size_t noLimit = std::numeric_limits<std::size_t>::max();
        const auto pair = makeNames("Alice", "Bob", "", "");
        CHECK(BuildSessionFolderName(epochMs, pair, noLimit) == "20231115-071320-Alice-Bob");
        CHECK(BuildSessionFolderName(epochMs, pair, 25u) == "20231115-071320-Alice-Bob");
        CHECK(BuildSessionFolderName(epochMs, pair, 24u) == "20231115-071320-Alic-Bob");
        CHECK(BuildSessionFolderName(epochMs, pair, 19u) == "20231115-071320-A-B");
        CHECK(BuildSessionFolderName(epochMs, pair, 18u) == "20231115-071320");
        CHECK(BuildSessionFolderName(epochMs, pair, 0u) == "20231115-071320");
        CHECK(BuildSessionFolderName(epochMs, makeNames("Mr. X. .", "", "", ""), noLimit) ==
              "20231115-071320-Mr. X");
        CHECK(BuildSessionFolderName(
                  epochMs, makeNames("\xE3\x81\x82\xE3\x81\x82", "", "", ""), 21u) ==
              "20231115-071320-\xE3\x81\x82");
    }

    // With a session start, the file goes in <year>/<session>. The year is the session's, so
    // a match played after midnight on New Year's Eve stays with the rest of its session.
    {
        TempDirGuard sessionDir("worker_session_folder");
        const std::uint64_t newYearMs = 1704034800000ULL; // 2024-01-01 00:00:00 JST
        AsyncFileWriter writer;
        CHECK(writer.Start());
        for (int i = 0; i < 2; ++i)
        {
            WriteJob job;
            job.outputDir = sessionDir.path;
            job.playerNames = makeNames(i == 0 ? "Alice" : "Bob", "", "", "");
            job.sessionStartedAtEpochMillis = newYearMs - 60000u;
            job.header.recordedAtEpochMillis = newYearMs - 30000u + static_cast<std::uint64_t>(i) * 60000u;
            job.events = MakeValidStream(i);
            CHECK(writer.Enqueue(std::move(job)));
        }
        writer.Shutdown(std::chrono::seconds(10));
        const std::filesystem::path folder = sessionDir.path / "2023" / "20231231-235900-Alice";
        CHECK(std::filesystem::exists(folder / "20231231-235930-Alice-00000000.rmgr"));
        CHECK(std::filesystem::exists(folder / "20240101-000030-Bob-00000000.rmgr"));
    }

    // 7. End-to-end worker resolution from outputDir + playerNames with "-2", "-3" collision suffixes,
    // plus targetPath precedence over outputDir, plus the outputDir in warnings on reject/overflow.
    TempDirGuard dir("worker_naming");
    TempDirGuard targetDir("worker_target");
    const auto names = makeNames("Isai", "Boom", "", "");
    const std::string expectedStem = "20231115-071320-Isai-Boom-00000000";
    {
        AsyncFileWriter writer;
        CHECK(writer.Start());
        for (int i = 0; i < 3; ++i)
        {
            WriteJob job;
            job.outputDir = dir.path;
            job.playerNames = names;
            job.header.familyVersion = 5u;
            job.header.gameFamily = "smash64";
            job.header.goodName = "Super Smash Bros. (U) [!]";
            job.header.clientName = "RMG-K test";
            job.header.recordedAtEpochMillis = epochMs;
            job.events = MakeValidStream(i);
            CHECK(writer.Enqueue(std::move(job)));
        }

        // targetPath takes precedence when both targetPath and outputDir are set, even
        // when they name different directories.
        WriteJob bothJob;
        bothJob.targetPath = targetDir.path / "explicit_override.rmgr";
        bothJob.outputDir = dir.path;
        bothJob.playerNames = names;
        bothJob.header.recordedAtEpochMillis = epochMs;
        bothJob.events = MakeValidStream(99);
        CHECK(writer.Enqueue(std::move(bothJob)));

        // Non-ASCII UTF-8 player name publishes cleanly (exercises wide path conversion on Windows).
        WriteJob utf8Job;
        utf8Job.outputDir = dir.path;
        utf8Job.playerNames = makeNames("\xE3\x82\xBD\xE3\x83\x8B\xE3\x83\x83\xE3\x82\xAF", "", "", "");
        utf8Job.header.recordedAtEpochMillis = epochMs;
        utf8Job.events = MakeValidStream(100);
        CHECK(writer.Enqueue(std::move(utf8Job)));

        writer.Shutdown(std::chrono::seconds(10));
    }
    CHECK(std::filesystem::exists(dir.path / (expectedStem + ".rmgr")));
    CHECK(std::filesystem::exists(dir.path / (expectedStem + "-2.rmgr")));
    CHECK(std::filesystem::exists(dir.path / (expectedStem + "-3.rmgr")));
    CHECK(std::filesystem::exists(targetDir.path / "explicit_override.rmgr"));
    CHECK(!std::filesystem::exists(dir.path / "explicit_override.rmgr"));
    {
        const std::string utf8Name = "20231115-071320-\xE3\x82\xBD\xE3\x83\x8B\xE3\x83\x83\xE3\x82\xAF-00000000.rmgr";
        const std::u8string u8(reinterpret_cast<const char8_t*>(utf8Name.data()), utf8Name.size());
        CHECK(std::filesystem::exists(dir.path / std::filesystem::path(u8)));
    }

    // Rejecting an outputDir job (unstarted writer) names the output directory in the warning.
    ClearWarnings();
    {
        AsyncFileWriter unstarted;
        WriteJob bad;
        bad.outputDir = dir.path;
        bad.playerNames = names;
        bad.header.recordedAtEpochMillis = epochMs;
        bad.events = MakeValidStream(7);
        CHECK(!unstarted.Enqueue(std::move(bad)));
        // The warning names the output directory; the stem is only built on the worker.
        CHECK(HasWarningContaining(dir.path.string().c_str()));
    }
}
} // namespace

void CoreAddCallbackMessage(CoreDebugMessageType /*type*/, std::string message)
{
    std::lock_guard<std::mutex> lock(g_WarnMutex);
    g_Warnings.push_back(std::move(message));
}

int main()
{
    TestDeflateRoundTrip();
    TestValidationLifecycleAndConcurrentShutdown();
    TestFailureCleanupAndReadOnlyDir();
    TestTwoWritersRacing();
    TestDeterministicOverflowAndShutdownTimeout();
    TestWorkerFileNamingAndCollisionSuffixes();

    if (g_Failures.load() != 0)
    {
        std::fprintf(stderr, "test_async_file_writer: %d check(s) failed\n", g_Failures.load());
        return EXIT_FAILURE;
    }

    std::printf("test_async_file_writer: all checks passed\n");
    return EXIT_SUCCESS;
}
