#ifndef CORE_REPLAY_REPLAYSESSION_HPP
#define CORE_REPLAY_REPLAYSESSION_HPP

#include "Replay/AsyncFileWriter.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string_view>

namespace rmgk::replay
{
// Returns the canonical Smash 64 GoodName for a whitelisted ROM MD5 (32-char hex,
// case-insensitive, computed over N64-native big-endian bytes as in mupen64plus-core),
// or std::nullopt for unsupported/modified ROMs.
std::optional<std::string_view> LookupSupportedRomGoodNameByMd5(std::string_view md5Hex) noexcept;

// Armed only while recording is enabled for a whitelisted Smash 64 ROM and the background
// writer is running. Checked inline via a single relaxed atomic load so disarmed builds
// add one load and branch with zero function calls or locks on per-frame hooks.
inline std::atomic<bool> g_ReplayArmed{false};

inline bool IsReplayArmed() noexcept
{
    return g_ReplayArmed.load(std::memory_order_relaxed);
}

void OnFrameSlow() noexcept;
void OnRollbackFrameSlow(int gekkoFrame) noexcept;
void OnRollbackLoadSlow(int loadFrame) noexcept;
void OnRollbackConfirmedSlow(int confirmedFrame) noexcept;

inline void OnRollbackFrameFast(int gekkoFrame) noexcept
{
    if (!IsReplayArmed()) [[likely]] { return; }
    OnRollbackFrameSlow(gekkoFrame);
}

inline void OnRollbackLoadFast(int loadFrame) noexcept
{
    if (!IsReplayArmed()) [[likely]] { return; }
    OnRollbackLoadSlow(loadFrame);
}

inline void OnRollbackConfirmedFast(int confirmedFrame) noexcept
{
    if (!IsReplayArmed()) [[likely]] { return; }
    OnRollbackConfirmedSlow(confirmedFrame);
}

// Decides whether a starting emulation session may record. Recording needs the experimental
// feature setting and the session's own choice (the room's toggle, or outside a netplay room
// the offline setting), and never happens while this client is only watching a recording
// (spectating a live match or playing back a .krec).
constexpr bool ShouldRecordSession(
    bool featureEnabled, bool sessionEnabled, bool watchingRecording) noexcept
{
    return featureEnabled && sessionEnabled && !watchingRecording;
}

// Session lifecycle hooks called from Emulation.cpp, Callback.cpp, and rmgk_gekko.cpp.
// outputDir is where .rmgr files are written; the caller passes an absolute path so the
// writer never depends on the working directory. netplaySession is true for Kaillera and
// online rollback sessions; only those carry player names, offline sessions record zeroed ones.
void OnEmulationStart(
    bool enabled, std::filesystem::path outputDir, bool netplaySession = false) noexcept;
void OnEmulationStop() noexcept;
void OnRollbackSessionStart() noexcept;
// Flushes unconfirmed rollback matches on session reset. Pass continueRollback = true
// when another rollback session will immediately keep recording so spare slabs are refilled.
void OnRollbackSessionReset(bool continueRollback) noexcept;
void MarkLoadedFromState() noexcept;
// Writes out everything still queued and stops the background writer. Waits at most timeout
// (plus a short grace period) so a stalled disk cannot hang application shutdown.
void FlushPendingWrites(std::chrono::milliseconds timeout) noexcept;
} // namespace rmgk::replay

#endif // CORE_REPLAY_REPLAYSESSION_HPP
