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

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>
#include <windows.h>
#else
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1u << 0)
#endif
#endif
#endif

namespace rmgk::replay
{
namespace
{
constexpr int kMaxTempCreateAttempts = 128;
constexpr int kMaxSuffixAttempts = 10000;

#ifdef _WIN32
using OsError = DWORD;
using FileHandle = HANDLE;
constexpr OsError kOsOk = ERROR_SUCCESS;
constexpr int kMaxWinRenameAttempts = 10;
#else
using OsError = int;
using FileHandle = int;
constexpr OsError kOsOk = 0;
#endif

std::atomic<std::uint64_t> g_TempCounter{0};

std::string FormatError(std::string_view prefix, OsError code)
{
    return std::string(prefix) + ": " +
           std::system_category().message(static_cast<int>(code)) +
           " (code " + std::to_string(code) + ")";
}

#ifndef _WIN32
void AppendWarning(std::string& warningOut, const std::string& msg)
{
    if (!warningOut.empty()) { warningOut += "; "; }
    warningOut += msg;
}
#endif

void RemoveQuietly(const std::filesystem::path& path) noexcept
{
    if (path.empty()) { return; }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

std::filesystem::path MakeUniqueTempPath(
    const std::filesystem::path& dir, const std::filesystem::path& stem)
{
#ifdef _WIN32
    const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    const std::uint64_t seq = g_TempCounter.fetch_add(1u, std::memory_order_relaxed);
    std::filesystem::path name = stem;
    name += "." + std::to_string(pid) + "-" + std::to_string(seq) + ".tmp";
    return dir.empty() ? name : (dir / name);
}

std::filesystem::path CandidatePath(const std::filesystem::path& dir,
                                    const std::filesystem::path& stem,
                                    const std::filesystem::path& ext,
                                    int suffix)
{
    std::filesystem::path name = stem;
    if (suffix > 1) { name += "-" + std::to_string(suffix); }
    name += ext;
    return dir.empty() ? name : (dir / name);
}

bool IsExistsError(OsError err) noexcept
{
#ifdef _WIN32
    return err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS;
#else
    return err == EEXIST;
#endif
}

#ifdef _WIN32
OsError OpenExclusive(const std::filesystem::path& path, FileHandle& handleOut) noexcept
{
    handleOut = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    return (handleOut != INVALID_HANDLE_VALUE) ? kOsOk : GetLastError();
}

OsError WriteAll(FileHandle handle, std::span<const std::uint8_t> buf) noexcept
{
    const std::uint8_t* ptr = buf.data();
    std::size_t len = buf.size();
    while (len > 0)
    {
        const DWORD chunk = static_cast<DWORD>(
            std::min<std::size_t>(len, std::numeric_limits<DWORD>::max()));
        DWORD written = 0;
        if (!WriteFile(handle, ptr, chunk, &written, nullptr) || written == 0)
        {
            return GetLastError();
        }
        ptr += written;
        len -= written;
    }
    return kOsOk;
}

OsError SyncAndClose(FileHandle handle, bool doSync) noexcept
{
    OsError err = (doSync && FlushFileBuffers(handle) == 0) ? GetLastError() : kOsOk;
    if (CloseHandle(handle) == 0 && err == kOsOk) { err = GetLastError(); }
    return err;
}

// Windows antivirus scanners and search indexers can briefly hold a freshly-closed
// temp file open, causing transient ERROR_SHARING_VIOLATION / ERROR_LOCK_VIOLATION;
// retry those with exponential backoff (~1s total). ERROR_ACCESS_DENIED on an already
// existing path (e.g. a directory) is a name collision, so advance to the next suffix.
OsError MoveNoReplace(const std::filesystem::path& tempPath, const std::filesystem::path& dst)
{
    auto delay = std::chrono::milliseconds(2);
    for (int attempt = 0; attempt < kMaxWinRenameAttempts; ++attempt)
    {
        if (MoveFileExW(tempPath.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH) != 0)
        {
            return kOsOk;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED &&
            GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES)
        {
            return ERROR_ALREADY_EXISTS;
        }
        if ((err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) &&
            attempt + 1 < kMaxWinRenameAttempts)
        {
            std::this_thread::sleep_for(delay);
            delay *= 2;
            continue;
        }
        return err;
    }
    return ERROR_SHARING_VIOLATION;
}
#else
// Virtual, FUSE, and some network mounts return EINVAL/ENOTSUP/EROFS when fsync
// is unsupported on the underlying filesystem rather than a media I/O error.
bool IsSyncIgnorable(int err) noexcept
{
    return err == EINVAL || err == ENOTSUP || err == EOPNOTSUPP || err == EROFS;
}

int SyncFd(int fd) noexcept
{
#ifdef __APPLE__
    if (::fcntl(fd, F_FULLFSYNC) == 0) { return 0; }
    if (errno != ENOTSUP && errno != EINVAL) { return errno; }
#endif
    return (::fsync(fd) == 0) ? 0 : errno;
}

OsError OpenExclusive(const std::filesystem::path& path, FileHandle& handleOut) noexcept
{
    handleOut = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    return (handleOut >= 0) ? kOsOk : errno;
}

OsError WriteAll(FileHandle fd, std::span<const std::uint8_t> buf) noexcept
{
    const std::uint8_t* ptr = buf.data();
    std::size_t len = buf.size();
    while (len > 0)
    {
        const ssize_t n = ::write(fd, ptr, len);
        if (n < 0)
        {
            if (errno == EINTR) { continue; }
            return errno;
        }
        if (n == 0) { return EIO; }
        ptr += static_cast<std::size_t>(n);
        len -= static_cast<std::size_t>(n);
    }
    return kOsOk;
}

OsError SyncAndClose(FileHandle fd, bool doSync) noexcept
{
    OsError err = kOsOk;
    if (doSync)
    {
        const int syncErr = SyncFd(fd);
        if (syncErr != 0 && !IsSyncIgnorable(syncErr)) { err = syncErr; }
    }
    if (::close(fd) != 0 && err == kOsOk) { err = errno; }
    return err;
}

// Hard-link publish is tried first because link() is portable across POSIX systems
// and older kernels. Filesystems without hard links (vfat/exFAT/SMB) return EPERM
// or ENOTSUP, so fall back to atomic no-overwrite rename; EINVAL from renameat2
// likewise indicates the filesystem does not support RENAME_NOREPLACE.
int RenameNoReplace(const std::filesystem::path& src, const std::filesystem::path& dst) noexcept
{
#if defined(__linux__) && defined(SYS_renameat2)
    return (::syscall(SYS_renameat2, AT_FDCWD, src.c_str(), AT_FDCWD, dst.c_str(),
                      static_cast<unsigned int>(RENAME_NOREPLACE)) == 0)
               ? 0
               : errno;
#elif defined(__APPLE__)
    return (::renamex_np(src.c_str(), dst.c_str(), RENAME_EXCL) == 0) ? 0 : errno;
#else
    (void)src;
    (void)dst;
    return ENOSYS;
#endif
}

// Best-effort directory sync so the new directory entry survives a crash; the
// file is already published, so failures are surfaced as a single warning.
void SyncParentDirectory(const std::filesystem::path& dir, std::string& warningOut)
{
    const std::filesystem::path syncDir = dir.empty() ? std::filesystem::path(".") : dir;
    const int dirFd = ::open(syncDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const int err = (dirFd < 0) ? errno : SyncFd(dirFd);
    if (dirFd >= 0) { (void)::close(dirFd); }
    if (err != 0 && !IsSyncIgnorable(err))
    {
        AppendWarning(warningOut, FormatError("failed syncing parent directory", err));
    }
}
#endif

// Creates a unique temp file (retrying on collision without touching existing files),
// writes head+body, syncs, and checks close. Sets tempPathOut only once created.
OsError CreateAndWriteTempFile(const std::filesystem::path& dir,
                               const std::filesystem::path& stem,
                               std::span<const std::uint8_t> head,
                               std::span<const std::uint8_t> body,
                               std::filesystem::path& tempPathOut)
{
    FileHandle handle{};
    OsError err = kOsOk;
    for (int attempt = 0; attempt < kMaxTempCreateAttempts; ++attempt)
    {
        std::filesystem::path candidate = MakeUniqueTempPath(dir, stem);
        err = OpenExclusive(candidate, handle);
        if (err == kOsOk)
        {
            tempPathOut = std::move(candidate);
            break;
        }
        if (!IsExistsError(err)) { return err; }
    }
    if (tempPathOut.empty()) { return err; }

    err = WriteAll(handle, head);
    if (err == kOsOk) { err = WriteAll(handle, body); }
    const OsError closeErr = SyncAndClose(handle, err == kOsOk);
    return (err != kOsOk) ? err : closeErr;
}

PublishResult PublishTempWithoutOverwrite(const std::filesystem::path& tempPath,
                                          const std::filesystem::path& dir,
                                          const std::filesystem::path& stem,
                                          const std::filesystem::path& ext)
{
    std::string warning;
    for (int suffix = 1; suffix < kMaxSuffixAttempts; ++suffix)
    {
        const std::filesystem::path dst = CandidatePath(dir, stem, ext, suffix);
#ifdef _WIN32
        const OsError err = MoveNoReplace(tempPath, dst);
        if (err == kOsOk) { return {dst, {}, {}}; }
        if (IsExistsError(err)) { continue; }
        return {std::nullopt, FormatError("failed publishing file", err), {}};
#else
        if (::link(tempPath.c_str(), dst.c_str()) == 0)
        {
            if (::unlink(tempPath.c_str()) != 0)
            {
                AppendWarning(warning, FormatError("failed removing temporary file", errno));
            }
            SyncParentDirectory(dir, warning);
            return {dst, {}, std::move(warning)};
        }
        const int linkErr = errno;
        if (linkErr == EEXIST) { continue; }
        if (linkErr != EPERM && linkErr != ENOTSUP && linkErr != EOPNOTSUPP && linkErr != ENOSYS)
        {
            return {std::nullopt, FormatError("failed publishing file", linkErr), {}};
        }
        const int renameErr = RenameNoReplace(tempPath, dst);
        if (renameErr == 0)
        {
            SyncParentDirectory(dir, warning);
            return {dst, {}, std::move(warning)};
        }
        if (renameErr == EEXIST) { continue; }
        return {std::nullopt,
                FormatError("filesystem does not support no-overwrite publish", renameErr), {}};
#endif
    }
    return {std::nullopt, "exhausted filename collision suffixes", {}};
}
} // namespace

PublishResult PublishFile(
    const std::filesystem::path& dir,
    const std::filesystem::path& stem,
    const std::filesystem::path& ext,
    std::span<const std::uint8_t> head,
    std::span<const std::uint8_t> body)
{
    if (stem.empty()) { return {std::nullopt, "empty filename stem", {}}; }
    if (!dir.empty())
    {
        std::error_code dirEc;
        std::filesystem::create_directories(dir, dirEc);
        if (dirEc)
        {
            return {std::nullopt,
                    "failed to create directory: " + dirEc.message() + " (code " +
                        std::to_string(dirEc.value()) + ")",
                    {}};
        }
    }

    std::filesystem::path tempPath;
    if (const OsError err = CreateAndWriteTempFile(dir, stem, head, body, tempPath); err != kOsOk)
    {
        RemoveQuietly(tempPath);
        return {std::nullopt, FormatError("failed writing temporary file", err), {}};
    }
    PublishResult res = PublishTempWithoutOverwrite(tempPath, dir, stem, ext);
    if (!res.path.has_value()) { RemoveQuietly(tempPath); }
    return res;
}
} // namespace rmgk::replay
