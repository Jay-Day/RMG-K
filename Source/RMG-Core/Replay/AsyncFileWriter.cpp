#include "Replay/AsyncFileWriter.hpp"

#include "Callback.hpp"
#include "Replay/FilePublish.hpp"

#include <zlib.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace rmgk::replay
{
namespace
{
std::string SafePathUtf8(const std::filesystem::path& path) noexcept
{
    try
    {
        const std::u8string u8 = path.u8string();
        return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
    }
    catch (...) { return "<unprintable path>"; }
}

void Warn(std::string_view message, const std::filesystem::path& path = {}) noexcept
{
    try
    {
        std::string full(message);
        if (!path.empty())
        {
            full += ": ";
            full += SafePathUtf8(path);
        }
        CoreAddCallbackMessage(CoreDebugMessageType::Warning, std::move(full));
    }
    catch (...) {}
}

void WarnShutdownTimeout(std::size_t unwritten, bool hadInFlight) noexcept
{
    try
    {
        std::string msg = "Replay: shutdown timed out";
        if (unwritten > 0) { msg += ", dropped " + std::to_string(unwritten) + " queued match(es)"; }
        if (hadInFlight) { msg += " (waited for in-flight write to finish)"; }
        CoreAddCallbackMessage(CoreDebugMessageType::Warning, std::move(msg));
    }
    catch (...) {}
}

// Guarantees a thread handle is never left joinable on return (which would std::terminate
// on destruction): joins unless called on the worker itself, and detaches if join throws.
void FinishThread(std::thread& t) noexcept
{
    if (!t.joinable()) { return; }
    if (t.get_id() == std::this_thread::get_id())
    {
        try { t.detach(); } catch (...) {}
        return;
    }
    try { t.join(); }
    catch (...)
    {
        if (t.joinable())
        {
            try { t.detach(); } catch (...) {}
        }
    }
}

// Streaming zlib deflate (Z_BEST_COMPRESSION) directly from detached slabs into compressedOut.
bool CompressJobStream(const WriteJob& job, std::vector<std::uint8_t>& compressedOut,
                       std::uint32_t& uncompressedSizeOut)
{
    constexpr std::size_t kMaxU32 = std::numeric_limits<std::uint32_t>::max();
    if (job.events.buffer.size > kMaxU32) { return false; }
    uncompressedSizeOut = static_cast<std::uint32_t>(job.events.buffer.size);

    z_stream zs{};
    if (deflateInit(&zs, Z_BEST_COMPRESSION) != Z_OK) { return false; }

    const uLong bound = deflateBound(&zs, static_cast<uLong>(job.events.buffer.size));
    if (bound > kMaxU32)
    {
        deflateEnd(&zs);
        return false;
    }

    compressedOut.resize(static_cast<std::size_t>(bound));
    zs.next_out = reinterpret_cast<Bytef*>(compressedOut.data());
    zs.avail_out = static_cast<uInt>(bound);

    bool ok = true;
    job.events.buffer.ForEachSlice([&](const std::uint8_t* ptr, std::size_t len) {
        if (!ok || len == 0) { return; }
        assert(len <= std::numeric_limits<uInt>::max());
        zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(ptr));
        zs.avail_in = static_cast<uInt>(len);
        const int rc = deflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK || zs.avail_in != 0) { ok = false; }
    });
    if (ok)
    {
        zs.next_in = nullptr;
        zs.avail_in = 0;
        ok = (deflate(&zs, Z_FINISH) == Z_STREAM_END) && zs.total_out <= kMaxU32;
    }
    const std::size_t produced = static_cast<std::size_t>(zs.total_out);
    deflateEnd(&zs);
    if (!ok)
    {
        compressedOut.clear();
        return false;
    }
    compressedOut.resize(produced);
    return true;
}

// Cap each player name at 24 bytes to keep filenames short.
constexpr std::size_t kMaxPlayerNameBytes = 24u;
// How much of the file's id goes in its name. These bytes are all random (UUIDv4 fixes
// bits only in bytes 6 and 8).
constexpr std::size_t kFileNameIdBytes = 4u;

std::string SanitizePlayerName(const std::array<char, 32>& raw, std::size_t maxBytes)
{
    const void* nul = std::memchr(raw.data(), '\0', raw.size());
    const std::size_t len = nul
        ? static_cast<std::size_t>(static_cast<const char*>(nul) - raw.data())
        : raw.size();
    std::size_t capped = std::min<std::size_t>(len, maxBytes);
    // Never end on part of a multi-byte UTF-8 character: if the cut lands inside one, drop
    // the whole character.
    if (capped < len)
    {
        while (capped > 0u && (static_cast<unsigned char>(raw[capped]) & 0xC0u) == 0x80u)
        {
            --capped;
        }
    }
    std::string out(raw.data(), capped);
    for (char& c : out)
    {
        const auto uc = static_cast<unsigned char>(c);
        // Replace filename-illegal characters and ASCII control bytes (0x01-0x1F) with '_'.
        // Control bytes in a player name could otherwise make Windows CreateFileW fail and
        // drop the match.
        if (uc < 0x20u || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|')
        {
            c = '_';
        }
    }
    return out;
}

std::string FormatLocalTime(std::uint64_t epochMillis, const char* format)
{
    const std::time_t time = static_cast<std::time_t>(epochMillis / 1000u);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    char text[16]{};
    std::strftime(text, sizeof(text), format, &local);
    return text;
}

std::string BuildStem(
    std::uint64_t epochMillis,
    const std::array<std::array<char, 32>, 4>& playerNames,
    std::size_t maxNameBytes)
{
    std::string stem = FormatLocalTime(epochMillis, "%Y%m%d-%H%M%S");
    for (const auto& name : playerNames)
    {
        const std::string sanitized = SanitizePlayerName(name, maxNameBytes);
        if (!sanitized.empty())
        {
            stem += '-';
            stem += sanitized;
        }
    }
    return stem;
}

// The longest session folder name that leaves room for any match's file. Windows limits a
// path to 259 characters, and both the folder and the file can hold four player names.
std::size_t MaxSessionFolderBytes([[maybe_unused]] const std::filesystem::path& outputDir) noexcept
{
#ifdef _WIN32
    constexpr std::size_t kMaxPathChars = 259u;
    constexpr std::size_t kYearChars = 5u;                                        // a separator and the year
    // See BuildReplayFileStem.
    constexpr std::size_t kMaxStemChars =
        15u + 4u * (1u + kMaxPlayerNameBytes) + 1u + 2u * kFileNameIdBytes;
    constexpr std::size_t kMaxTempSuffixChars = 24u;                              // ".<pid>-<count>.tmp"
    constexpr std::size_t kSeparators = 2u;                                       // around the folder
    const std::size_t used = outputDir.native().size() + kYearChars + kSeparators +
        kMaxStemChars + kMaxTempSuffixChars;
    return (used < kMaxPathChars) ? (kMaxPathChars - used) : 0u;
#else
    return std::numeric_limits<std::size_t>::max();
#endif
}

// Convert a UTF-8 filename component into a filesystem path without ANSI code-page garbling
// on Windows, mirroring FilePublish's wide-character Win32 path handling. Invalid UTF-8
// bytes become U+FFFD on Windows (never throwing) and stay verbatim on POSIX byte paths.
std::filesystem::path Utf8ComponentToPath(std::string_view utf8)
{
#ifdef _WIN32
    if (utf8.empty()) { return {}; }
    const int srcLen = static_cast<int>(
        std::min<std::size_t>(utf8.size(), static_cast<std::size_t>(std::numeric_limits<int>::max())));
    const int wideLen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, nullptr, 0);
    if (wideLen <= 0) { return std::filesystem::path(std::string(utf8)); }
    std::wstring wide(static_cast<std::size_t>(wideLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, wide.data(), wideLen);
    return std::filesystem::path(std::move(wide));
#else
    return std::filesystem::path(std::string(utf8));
#endif
}

// Cheap target for warnings raised on the emulation thread, where formatting the file stem
// (local time conversion, string building) is not acceptable: the explicit path, or else
// the output directory.
std::filesystem::path QueueTargetForLog(const WriteJob& job) noexcept
{
    return job.targetPath.empty() ? job.outputDir : job.targetPath;
}

// Full file path a job is (or would be) written to; runs on the worker thread only.
std::filesystem::path DescribeJobTarget(const WriteJob& job) noexcept
{
    if (!job.targetPath.empty()) { return job.targetPath; }
    if (job.outputDir.empty()) { return {}; }
    try
    {
        std::filesystem::path name =
            Utf8ComponentToPath(BuildReplayFileStem(
                job.header.recordedAtEpochMillis, job.playerNames, job.header.fileId));
        name += ".rmgr";
        return job.outputDir / name;
    }
    catch (...) { return job.outputDir; }
}
} // namespace

std::string BuildReplayFileStem(
    std::uint64_t recordedAtEpochMillis,
    const std::array<std::array<char, 32>, 4>& playerNames,
    const std::array<std::uint8_t, kFileIdSize>& fileId)
{
    std::string stem = BuildStem(recordedAtEpochMillis, playerNames, kMaxPlayerNameBytes);
    stem += '-';
    for (std::size_t i = 0; i < kFileNameIdBytes; ++i)
    {
        constexpr char kHex[] = "0123456789abcdef";
        stem += kHex[fileId[i] >> 4];
        stem += kHex[fileId[i] & 0x0Fu];
    }
    return stem;
}

std::string BuildSessionFolderName(
    std::uint64_t sessionStartedAtEpochMillis,
    const std::array<std::array<char, 32>, 4>& playerNames,
    std::size_t maxBytes)
{
    for (std::size_t nameBytes = kMaxPlayerNameBytes;; --nameBytes)
    {
        std::string name = BuildStem(sessionStartedAtEpochMillis, playerNames, nameBytes);
        while (name.back() == ' ' || name.back() == '.') { name.pop_back(); }
        if (name.size() <= maxBytes || nameBytes == 0u) { return name; }
    }
}

AsyncFileWriter::AsyncFileWriter(std::size_t maxQueuedJobs, std::function<void()> testOnJobStart)
    : testOnJobStart_(std::move(testOnJobStart))
    , ring_(std::max<std::size_t>(1u, maxQueuedJobs))
{
}

AsyncFileWriter::~AsyncFileWriter() noexcept { this->Shutdown(); }

// Silence() takes noticeMutex_, so once it returns no message is being logged or will be.
void AsyncFileWriter::Silence() noexcept
{
    try
    {
        std::lock_guard<std::mutex> lock(this->noticeMutex_);
        this->quiet_ = true;
    }
    catch (...) {}
}

void AsyncFileWriter::Notify(std::string_view message, const std::filesystem::path& path) const noexcept
{
    try
    {
        std::lock_guard<std::mutex> lock(this->noticeMutex_);
        if (!this->quiet_) { Warn(message, path); }
    }
    catch (...) {}
}

bool AsyncFileWriter::Start() noexcept
{
    try
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->stopping_)
        {
            this->Notify("Replay: cannot start writer after shutdown");
            return false;
        }
        if (this->started_) { return true; }
        this->worker_ = std::thread(&AsyncFileWriter::WorkerLoop, this);
        this->started_ = true;
        return true;
    }
    catch (...)
    {
        this->Notify("Replay: failed to start background writer thread");
        return false;
    }
}

bool AsyncFileWriter::Enqueue(WriteJob job) noexcept
{
    // If Enqueue rejects a job, its DetachedStream frees on the caller thread (rare error path).
    auto reject = [&](std::string_view reason) noexcept {
        this->Notify(reason, QueueTargetForLog(job));
        return false;
    };
    if (job.targetPath.empty() && job.outputDir.empty())
    {
        return reject("Replay: cannot queue match with empty output path");
    }
    if (job.events.buffer.failed) { return reject("Replay: refusing to write failed event stream"); }
    if (job.events.buffer.size == 0) { return reject("Replay: refusing to write empty event stream"); }
    if (!job.events.hasMatchEnd)
    {
        return reject("Replay: refusing to write incomplete event stream without MatchEnd");
    }
    try
    {
        std::unique_lock<std::mutex> lock(this->mutex_);
        if (this->stopping_)
        {
            lock.unlock();
            return reject("Replay: writer shutting down, dropping match");
        }
        if (!this->started_)
        {
            lock.unlock();
            return reject("Replay: background writer not started, dropping match");
        }
        if (this->ringCount_ >= this->ring_.size())
        {
            const std::size_t cap = this->ring_.size();
            lock.unlock();
            this->Notify("Replay: write queue full (" + std::to_string(cap) + " pending), dropping match",
                 QueueTargetForLog(job));
            return false;
        }
        const std::size_t tail = (this->ringHead_ + this->ringCount_) % this->ring_.size();
        this->ring_[tail] = std::move(job);
        ++this->ringCount_;
        this->workCv_.notify_one();
        return true;
    }
    catch (...) { return reject("Replay: failed to queue match for background write"); }
}

void AsyncFileWriter::Shutdown(std::chrono::milliseconds timeout) noexcept
{
    // Clamp timeout so steady_clock::now() + timeout cannot overflow wait_for.
    constexpr auto kMaxTimeout = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::hours(24));
    const auto clamped = std::clamp(timeout, std::chrono::milliseconds::zero(), kMaxTimeout);

    // Hoisted above try so an exception while locking or joining never unwinds a joinable thread.
    std::thread toJoin;
    std::size_t unwritten = 0;
    bool hadInFlight = false;
    bool shutdownErr = false;
    try
    {
        // Serialize shutdown callers under joinMutex_ so concurrent Shutdown()
        // calls all wait until the drain and worker join have completed.
        std::lock_guard<std::mutex> joinLock(this->joinMutex_);
        {
            std::unique_lock<std::mutex> lock(this->mutex_);
            this->stopping_ = true;
            this->workCv_.notify_all();
            const bool onWorker = (this->worker_.get_id() == std::this_thread::get_id());
            const bool drained = !onWorker && this->doneCv_.wait_for(lock, clamped, [this]() {
                return this->ringCount_ == 0 && !this->writing_;
            });
            if (!drained)
            {
                unwritten = this->ringCount_;
                hadInFlight = this->writing_;
                for (std::size_t i = 0; i < this->ringCount_; ++i)
                {
                    this->ring_[(this->ringHead_ + i) % this->ring_.size()] = WriteJob{};
                }
                this->ringHead_ = 0;
                this->ringCount_ = 0;
                this->abandonQueued_ = true;
                this->workCv_.notify_all();
            }
            toJoin = std::move(this->worker_);
        }
        // Finish the worker while still holding joinMutex_ so concurrent Shutdown() calls
        // all wait for the in-flight write, and before building any warning strings.
        FinishThread(toJoin);
    }
    catch (...)
    {
        shutdownErr = true;
        // Ensure the worker sees stopping_ before joining even if acquiring joinMutex_ failed.
        try
        {
            std::lock_guard<std::mutex> lock(this->mutex_);
            this->stopping_ = true;
            this->abandonQueued_ = true;
            this->workCv_.notify_all();
            if (!toJoin.joinable() && this->worker_.joinable()) { toJoin = std::move(this->worker_); }
        }
        catch (...)
        {
            if (!toJoin.joinable() && this->worker_.joinable()) { toJoin = std::move(this->worker_); }
        }
    }
    FinishThread(toJoin);
    if (shutdownErr) { this->Notify("Replay: unexpected error during writer shutdown"); }
    else if (unwritten > 0 || hadInFlight)
    {
        try
        {
            std::lock_guard<std::mutex> lock(this->noticeMutex_);
            if (!this->quiet_) { WarnShutdownTimeout(unwritten, hadInFlight); }
        }
        catch (...) {}
    }
}

void AsyncFileWriter::WorkerLoop()
{
    while (true)
    {
        WriteJob job;
        {
            std::unique_lock<std::mutex> lock(this->mutex_);
            this->workCv_.wait(lock, [this]() {
                return this->stopping_ || this->ringCount_ > 0;
            });
            if (this->abandonQueued_ || this->ringCount_ == 0)
            {
                if (this->stopping_) { return; }
                continue;
            }
            job = std::move(this->ring_[this->ringHead_]);
            this->ring_[this->ringHead_] = WriteJob{};
            this->ringHead_ = (this->ringHead_ + 1u) % this->ring_.size();
            --this->ringCount_;
            this->writing_ = true;
        }

        try
        {
            if (this->testOnJobStart_) { this->testOnJobStart_(); }
            job.outputDir = this->SessionDirectory(job);
            WriteJobToDisk(job);
        }
        catch (...) { this->Notify("Replay: unexpected error writing replay", DescribeJobTarget(job)); }

        {
            std::lock_guard<std::mutex> lock(this->mutex_);
            this->writing_ = false;
            if (this->ringCount_ == 0 || this->abandonQueued_) { this->doneCv_.notify_all(); }
        }
    }
}

std::filesystem::path AsyncFileWriter::SessionDirectory(const WriteJob& job)
{
    if (!job.targetPath.empty() || job.sessionStartedAtEpochMillis == 0u) { return job.outputDir; }
    // Named once per session: later matches may have other players but share the folder.
    if (job.sessionStartedAtEpochMillis != this->folderSession_)
    {
        this->sessionFolder_ =
            std::filesystem::path(FormatLocalTime(job.sessionStartedAtEpochMillis, "%Y")) /
            Utf8ComponentToPath(BuildSessionFolderName(
                job.sessionStartedAtEpochMillis, job.playerNames, MaxSessionFolderBytes(job.outputDir)));
        this->folderSession_ = job.sessionStartedAtEpochMillis;
    }
    return job.outputDir / this->sessionFolder_;
}

bool AsyncFileWriter::WriteJobToDisk(const WriteJob& job)
{
    const std::filesystem::path dir =
        !job.targetPath.empty() ? job.targetPath.parent_path() : job.outputDir;
    const std::filesystem::path stem =
        !job.targetPath.empty()
            ? job.targetPath.stem()
            : Utf8ComponentToPath(BuildReplayFileStem(
                job.header.recordedAtEpochMillis, job.playerNames, job.header.fileId));
    const std::filesystem::path ext =
        !job.targetPath.empty() ? job.targetPath.extension() : std::filesystem::path(".rmgr");
    std::filesystem::path fileName = stem;
    fileName += ext;
    const std::filesystem::path logTarget =
        !job.targetPath.empty() ? job.targetPath : (dir.empty() ? fileName : (dir / fileName));

    std::vector<std::uint8_t> compressed;
    std::uint32_t uncompressedLen = 0;
    if (!CompressJobStream(job, compressed, uncompressedLen))
    {
        this->Notify("Replay: failed to compress replay", logTarget);
        return false;
    }

    const auto headerBytes = SerializeHeader(
        job.header, uncompressedLen, static_cast<std::uint32_t>(compressed.size()));
    const PublishResult res = PublishFile(dir, stem, ext, headerBytes, compressed);
    if (!res.path.has_value())
    {
        this->Notify("Replay: failed writing replay (" + res.error + ")", logTarget);
        return false;
    }
    if (!res.warning.empty())
    {
        this->Notify("Replay: replay published with warning (" + res.warning + ")", *res.path);
    }
    return true;
}
} // namespace rmgk::replay
