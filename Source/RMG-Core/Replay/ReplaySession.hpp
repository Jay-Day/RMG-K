#ifndef CORE_REPLAY_REPLAYSESSION_HPP
#define CORE_REPLAY_REPLAYSESSION_HPP

#include "Replay/AsyncFileWriter.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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

// The changes RMG-K made to the ROM for this session, after it was identified by MD5: the
// game fixes that are on, and the game options of a lobby match.
struct SessionRomPatches
{
    struct GameFix
    {
        std::uint32_t bit = 0; // one of the CoreGameFix* bits
        std::uint64_t hash = 0;
    };
    struct Option
    {
        std::string id;
        std::string param; // a stage list's share code, or empty
        std::uint64_t hash = 0;
    };
    std::vector<GameFix> gameFixes;
    std::vector<Option> options;
};

// Session lifecycle hooks called from Emulation.cpp, Callback.cpp, and rmgk_gekko.cpp.
// outputDir is where .rmgr files are written; the caller passes an absolute path so the
// writer never depends on the working directory. netplaySession is true for Kaillera and
// online rollback sessions; only those carry player names, offline sessions record zeroed ones.
// A session with an option from a custom pack isn't recorded: its patches can be anything,
// so nothing says the game's memory still is where the recorder reads it.
void OnEmulationStart(
    bool enabled, std::filesystem::path outputDir, bool netplaySession = false,
    SessionRomPatches romPatches = {}) noexcept;
void OnEmulationStop() noexcept;
void OnRollbackSessionStart() noexcept;
// Flushes unconfirmed rollback matches on session reset. Pass continueRollback = true
// when another rollback session will immediately keep recording so spare slabs are refilled.
void OnRollbackSessionReset(bool continueRollback) noexcept;
// A savestate, or the state a late joiner starts from, replaced the game's memory. Rollback's
// own loads go to OnRollbackLoadFast instead. replacedSaveMemory is true when the state had the
// cartridge's save memory in it: rollback states do, savestate files don't.
void OnStateLoaded(bool replacedSaveMemory) noexcept;
// Writes out everything still queued and stops the background writer. Waits at most timeout
// (plus a short grace period) so a stalled disk cannot hang application shutdown.
void FlushPendingWrites(std::chrono::milliseconds timeout) noexcept;
} // namespace rmgk::replay

#endif // CORE_REPLAY_REPLAYSESSION_HPP
