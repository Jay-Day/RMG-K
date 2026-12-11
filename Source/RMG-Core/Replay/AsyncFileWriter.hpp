/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef CORE_REPLAY_ASYNCFILEWRITER_HPP
#define CORE_REPLAY_ASYNCFILEWRITER_HPP

#include "Replay/RmgrFormat.hpp"
#include "Replay/RmgrWriter.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rmgk::replay
{
// Builds the ".rmgr" filename stem ("YYYYMMDD-HHMMSS[-Player1...]") in local time,
// capping each player name at 24 bytes (for .krec parity) and replacing filename-illegal
// characters and ASCII control bytes (0x01-0x1F) with '_'.
// Invoked on AsyncFileWriter's worker thread so filename formatting never touches the
// emulation thread.
std::string BuildReplayFileStem(
    std::uint64_t recordedAtEpochMillis,
    const std::array<std::array<char, 32>, 4>& playerNames);

// Completed match payload moved off the emulation thread to AsyncFileWriter so
// zlib compression, filename formatting, and disk I/O never stall frame pacing.
// Either targetPath (explicit full path) or outputDir (worker formats stem + ".rmgr")
// must be non-empty. When both are set, targetPath takes precedence over outputDir.
struct WriteJob
{
    std::filesystem::path targetPath;
    HeaderInfo header;
    RmgrWriter::DetachedStream events;
    std::filesystem::path outputDir{};
    std::array<std::array<char, 32>, 4> playerNames{};
};

// Persistent single-thread worker that deflate-compresses and atomically publishes
// completed .rmgr files without allocating, blocking, or throwing on the emulation thread.
// Call Start() when a session begins; Enqueue() never spawns a thread or allocates queue nodes.
class AsyncFileWriter
{
  public:
    static constexpr std::size_t kDefaultMaxQueuedJobs = 8;
    static constexpr std::chrono::seconds kDefaultShutdownTimeout{10};

    // Pre-allocates a fixed ring holding at most maxQueuedJobs waiting matches (plus at most
    // 1 match in flight on the worker) so Enqueue() performs zero heap allocations.
    // testOnJobStart is for tests only: invoked on the worker right before compressing each job.
    explicit AsyncFileWriter(
        std::size_t maxQueuedJobs = kDefaultMaxQueuedJobs,
        std::function<void()> testOnJobStart = {});

    // Invokes Shutdown() with the default timeout so no worker thread outlives the object.
    ~AsyncFileWriter() noexcept;

    AsyncFileWriter(const AsyncFileWriter&) = delete;
    AsyncFileWriter& operator=(const AsyncFileWriter&) = delete;

    // Starts the background worker once; returns false and warns if already shut down or thread creation fails.
    bool Start() noexcept;

    // Moves a completed match into the pre-allocated ring without heap allocation; rejects with a
    // warning if not started, shutting down, full, empty, failed, or missing MatchEnd (spec §3.4).
    bool Enqueue(WriteJob job) noexcept;

    // One-shot shutdown; concurrent calls serialize and wait for completion. Stops accepting new jobs,
    // waits up to timeout (clamped to [0, 24h]) for queued jobs to drain, drops unwritten queued jobs
    // on expiry, and always joins after any in-flight write finishes (never detaches).
    void Shutdown(std::chrono::milliseconds timeout = kDefaultShutdownTimeout) noexcept;

  private:
    void WorkerLoop();
    static bool WriteJobToDisk(const WriteJob& job);

    std::function<void()> testOnJobStart_; // tests only
    std::mutex mutex_;
    std::mutex joinMutex_;
    std::condition_variable workCv_;
    std::condition_variable doneCv_;
    std::vector<WriteJob> ring_;
    std::size_t ringHead_ = 0;
    std::size_t ringCount_ = 0;
    bool started_ = false;
    bool writing_ = false;
    bool stopping_ = false;
    bool abandonQueued_ = false;
    std::thread worker_;
};
} // namespace rmgk::replay

#endif // CORE_REPLAY_ASYNCFILEWRITER_HPP
