/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/FilePublish.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace
{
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

std::vector<std::uint8_t> ReadFileBytes(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(
        std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct TempDirGuard
{
    std::filesystem::path path;

    explicit TempDirGuard(const std::string& tag)
    {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        this->path = std::filesystem::temp_directory_path() /
                     ("rmgk_pub_" + tag + "_" + std::to_string(now));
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

// Must run first in main() so g_TempCounter starts at 0 and collides with planted names.
void TestRealTempCollisionPreservesExisting()
{
    using namespace rmgk::replay;

    TempDirGuard dir("tmpcoll");
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    std::vector<std::filesystem::path> planted;
    for (int seq = 0; seq < 3; ++seq)
    {
        const std::filesystem::path p =
            dir.path / ("match." + std::to_string(pid) + "-" + std::to_string(seq) + ".tmp");
        std::ofstream f(p, std::ios::binary);
        f << "keep-temp-" << seq;
        planted.push_back(p);
    }

    const std::array<std::uint8_t, 4> data = {'R', 'M', 'G', 'R'};
    const auto res = PublishFile(dir.path, "match", ".rmgr", data);
    CHECK(res.path.has_value() && res.error.empty());
    if (res.path.has_value())
    {
        CHECK(res.path->filename() == "match.rmgr");
        const auto bytes = ReadFileBytes(*res.path);
        CHECK(bytes.size() == data.size() && std::memcmp(bytes.data(), data.data(), data.size()) == 0);
    }
    for (std::size_t i = 0; i < planted.size(); ++i)
    {
        const std::string expected = "keep-temp-" + std::to_string(i);
        const auto got = ReadFileBytes(planted[i]);
        CHECK(got.size() == expected.size() &&
              std::memcmp(got.data(), expected.data(), expected.size()) == 0);
    }
}

void TestSuffixSelectionAndHeadBody()
{
    using namespace rmgk::replay;

    TempDirGuard dir("suffix");
    const std::array<std::uint8_t, 4> head = {'R', 'M', 'G', 'R'};
    const std::array<std::uint8_t, 3> body = {0xAA, 0xBB, 0xCC};

    const auto r1 = PublishFile(dir.path / "nested", "match", ".rmgr", head, body);
    CHECK(r1.path.has_value() && r1.error.empty());
    if (r1.path.has_value())
    {
        CHECK(r1.path->filename() == "match.rmgr");
        const auto bytes1 = ReadFileBytes(*r1.path);
        const std::array<std::uint8_t, 7> expected = {'R', 'M', 'G', 'R', 0xAA, 0xBB, 0xCC};
        CHECK(bytes1.size() == expected.size() &&
              std::memcmp(bytes1.data(), expected.data(), expected.size()) == 0);
    }

    const auto r2 = PublishFile(dir.path / "nested", "match", ".rmgr", head);
    CHECK(r2.path.has_value() && r2.error.empty());
    if (r2.path.has_value()) { CHECK(r2.path->filename() == "match-2.rmgr"); }

    const auto r3 = PublishFile(dir.path / "nested", "match", ".rmgr", head);
    CHECK(r3.path.has_value() && r3.error.empty());
    if (r3.path.has_value()) { CHECK(r3.path->filename() == "match-3.rmgr"); }

    // Existing directory at target name must be treated as a collision and move to -2.
    std::filesystem::create_directories(dir.path / "dircoll.rmgr");
    const auto rDirColl = PublishFile(dir.path, "dircoll", ".rmgr", head);
    CHECK(rDirColl.path.has_value() && rDirColl.error.empty());
    if (rDirColl.path.has_value()) { CHECK(rDirColl.path->filename() == "dircoll-2.rmgr"); }

    // Non-ASCII path stem preserved via std::filesystem::path without narrow round-trip.
    const std::filesystem::path unicodeStem(u8"match_テスト");
    const auto rUni = PublishFile(dir.path / "nested", unicodeStem, ".rmgr", head);
    CHECK(rUni.path.has_value() && rUni.error.empty());

    // Empty stem rejected cleanly.
    const auto badStem = PublishFile(dir.path, {}, ".rmgr", head);
    CHECK(!badStem.path.has_value() && !badStem.error.empty());
}

void TestPreExistingTempAndFailureCleanup()
{
    using namespace rmgk::replay;

    TempDirGuard dir("cleanup");
    const std::array<std::uint8_t, 4> data = {1, 2, 3, 4};

    // 1. Parent path blocked by a regular file returns error with OS code and leaves no stray file.
    const std::filesystem::path blocker = dir.path / "not_a_dir";
    {
        std::ofstream f(blocker, std::ios::binary);
        f << "x";
    }
    const auto badDir = PublishFile(blocker, "fail", ".rmgr", data);
    CHECK(!badDir.path.has_value() && badDir.error.find("(code ") != std::string::npos);

#ifndef _WIN32
    // 2. Unwritable directory fails cleanly with zero stray .tmp files (skipped if running as root).
    if (::geteuid() != 0)
    {
        const std::filesystem::path roDir = dir.path / "readonly";
        std::filesystem::create_directories(roDir);
        PermGuard permGuard{roDir, std::filesystem::perms::owner_all};
        std::filesystem::permissions(
            roDir, std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
        const auto roRes = PublishFile(roDir, "cant_write", ".rmgr", data);
        CHECK(!roRes.path.has_value() && roRes.error.find("(code ") != std::string::npos);
        CHECK(std::filesystem::is_empty(roDir));
    }
#endif
}

void TestRacingWriters()
{
    using namespace rmgk::replay;

    TempDirGuard dir("race");
    constexpr int kPerThread = 200;

    auto worker = [&](int baseId) {
        for (int i = 0; i < kPerThread; ++i)
        {
            const std::uint32_t id = static_cast<std::uint32_t>(baseId + i);
            const std::array<std::uint8_t, 4> payload = {
                static_cast<std::uint8_t>(id & 0xFFu),
                static_cast<std::uint8_t>((id >> 8) & 0xFFu),
                static_cast<std::uint8_t>((id >> 16) & 0xFFu),
                static_cast<std::uint8_t>((id >> 24) & 0xFFu),
            };
            const auto res = PublishFile(dir.path, "race", ".rmgr", payload);
            CHECK(res.path.has_value() && res.error.empty());
        }
    };

    std::thread t1(worker, 0);
    std::thread t2(worker, kPerThread);
    t1.join();
    t2.join();

    std::set<std::uint32_t> seenIds;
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
            const auto bytes = ReadFileBytes(entry.path());
            CHECK(bytes.size() == 4u);
            if (bytes.size() == 4u)
            {
                const std::uint32_t id = static_cast<std::uint32_t>(bytes[0]) |
                                         (static_cast<std::uint32_t>(bytes[1]) << 8) |
                                         (static_cast<std::uint32_t>(bytes[2]) << 16) |
                                         (static_cast<std::uint32_t>(bytes[3]) << 24);
                seenIds.insert(id);
            }
        }
    }
    CHECK(tmpCount == 0);
    CHECK(rmgrCount == 2 * kPerThread);
    CHECK(seenIds.size() == static_cast<std::size_t>(2 * kPerThread));
}
} // namespace

int main()
{
    TestRealTempCollisionPreservesExisting();
    TestSuffixSelectionAndHeadBody();
    TestPreExistingTempAndFailureCleanup();
    TestRacingWriters();

    if (g_Failures.load() != 0)
    {
        std::fprintf(stderr, "test_file_publish: %d check(s) failed\n", g_Failures.load());
        return EXIT_FAILURE;
    }

    std::printf("test_file_publish: all checks passed\n");
    return EXIT_SUCCESS;
}
