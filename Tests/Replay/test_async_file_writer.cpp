/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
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

    // Match prototype BuildFileName local-time format, 24-char cap, and sanitize set (/\:*?"<>| -> _).
    const std::uint64_t epochMs = 1700000000123ULL;
    const std::time_t now = static_cast<std::time_t>(epochMs / 1000u);
    std::tm localNow{};
#ifdef _WIN32
    localtime_s(&localNow, &now);
#else
    localtime_r(&now, &localNow);
#endif
    char dateBuf[16]{};
    std::strftime(dateBuf, sizeof(dateBuf), "%Y%m%d-%H%M%S", &localNow);
    const std::string dateStr(dateBuf);

    // 1. Empty names -> date only.
    CHECK(BuildReplayFileStem(epochMs, makeNames("", "", "", "")) == dateStr);

    // 2. Normal 2P names (matching prototype).
    CHECK(BuildReplayFileStem(epochMs, makeNames("Alice", "Bob", "", "")) == dateStr + "-Alice-Bob");

    // 3. Sparse ports + illegal filename chars replaced with '_' + 24-char cap.
    const auto tricky = makeNames(
        "A/B\\C:D*E?F\"G<H>I|J",
        "",
        "123456789012345678901234EXTRA",
        "P4");
    CHECK(BuildReplayFileStem(epochMs, tricky) ==
          dateStr + "-A_B_C_D_E_F_G_H_I_J-123456789012345678901234-P4");

    // 4. End-to-end worker resolution from outputDir + playerNames with "-2", "-3" collision suffixes!
    TempDirGuard dir("worker_naming");
    const auto names = makeNames("Isai", "Boom", "", "");
    const std::string expectedStem = dateStr + "-Isai-Boom";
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
        writer.Shutdown(std::chrono::seconds(10));
    }
    CHECK(std::filesystem::exists(dir.path / (expectedStem + ".rmgr")));
    CHECK(std::filesystem::exists(dir.path / (expectedStem + "-2.rmgr")));
    CHECK(std::filesystem::exists(dir.path / (expectedStem + "-3.rmgr")));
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
