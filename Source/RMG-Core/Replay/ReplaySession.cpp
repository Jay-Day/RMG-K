#include "Replay/ReplaySession.hpp"

#include "Callback.hpp"
#include "Cheats.hpp"
#include "NetplaySave.hpp"
#include "Plugins.hpp"
#include "Replay/RdramView.hpp"
#include "Replay/RollbackRecorder.hpp"
#include "RomSettings.hpp"
#include "Settings.hpp"
#include "Version.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef RMGK_HAVE_P2P_TRANSPORT
extern char recording_player_names[4][32];
#endif

namespace rmgk::replay
{
namespace
{
constexpr std::size_t kFrameTimestampSlots = 64u;
// What every option id from a pack in the user's config folder starts with (GameOptions.hpp).
constexpr std::string_view kCustomOptionPrefix = "custom-";
constexpr std::array<std::size_t, 3> kMaxSaveBytes = {2048u, 32768u, 131072u};

struct SupportedRomEntry
{
    std::string_view md5Upper;
    std::string_view canonicalGoodName;
};

// Whitelisted N64-native big-endian (.z64) ROM MD5s verified against mupen64plus-core's
// rom.c hashing. Restricting by MD5 prevents recording modified builds (such as +EXTRA)
// that share a GoodName but shift RDRAM addresses. 19XXTE J is omitted until confirmed.
constexpr std::array<SupportedRomEntry, 6> kSupportedRoms = {{
    {"2B2D6B295106C54216B7FC7A2F14346E", "SmashRemix2.0.1"},
    {"43571020FA5DDB138BBD7F64A8C9C0D4", "SmashRemix2.0.0"},
    {"18EC45DD6C723AAB1F2D6577C68164F2", "SmashRemix1.5.2"},
    {"F7C52568A31AADF26E14DC2B6416B2ED", "Super Smash Bros. (U) [!]"},
    {"66DB457B130D31A286A23D6E4DD9726E", "Nintendo All-Star! Dairantou Smash Brothers (J) [!]"},
    {"C963D69990F4D7755D83E052E8158330", "19XX TE 1.6"},
}};

bool AsciiEqualsIgnoreCase(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) { return false; }
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'a' && ca <= 'z') { ca = static_cast<unsigned char>(ca - ('a' - 'A')); }
        if (cb >= 'a' && cb <= 'z') { cb = static_cast<unsigned char>(cb - ('a' - 'A')); }
        if (ca != cb) { return false; }
    }
    return true;
}

std::uint64_t NowEpochMillis() noexcept
{
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

SessionSettingsData ReadSessionSettings(const CoreRomSettings& rom, bool loadedFromState) noexcept
{
    SessionSettingsData s{};
    try
    {
        std::uint32_t cpo = static_cast<std::uint32_t>(CoreSettingsGetIntValue(SettingsID::Core_CountPerOp));
        s.countPerOp = (cpo == 0u) ? static_cast<std::uint32_t>(rom.CountPerOp) : cpo;
        s.countPerOpDenomPot = std::min<std::uint32_t>(
            static_cast<std::uint32_t>(CoreSettingsGetIntValue(SettingsID::Core_CountPerOpDenomPot)), 31u);
        const std::int32_t si = CoreSettingsGetIntValue(SettingsID::Core_SiDmaDuration);
        s.siDmaDuration = (si < 0) ? rom.SiDMADuration : si;
        const bool noExtra = rom.DisableExtraMem || CoreSettingsGetBoolValue(SettingsID::Core_DisableExtraMem);
        s.expansionPak = noExtra ? 0u : 1u;
        s.saveType = static_cast<std::uint8_t>(rom.SaveType);
        s.randomizeInterrupt = CoreSettingsGetBoolValue(SettingsID::Core_RandomizeInterrupt) ? 1u : 0u;
        if (s.saveType == 5u) { s.saveSource = 1u; }
        else if (loadedFromState) { s.saveSource = 3u; }
        else
        {
            const int src = CoreGetRunningSaveSource();
            s.saveSource = (src >= 0)
                ? static_cast<std::uint8_t>(src)
                : (CoreSettingsGetBoolValue(SettingsID::Core_DisableSaveFileLoading) ? 1u : 0u);
        }
    }
    catch (...) {}
    // After the settings above and on their own, so a failure here can't leave
    // them half read (a thrown saveSource would read as a definite "own save").
    try
    {
        CorePlugin plugin;
        if (CorePluginsGetCurrent(CorePluginType::Gfx, plugin)) { s.gfxPlugin = MakePluginId(plugin.File); }
        if (CorePluginsGetCurrent(CorePluginType::Rsp, plugin)) { s.rspPlugin = MakePluginId(plugin.File); }
        s.frameBufferEmulation = FrameBufferEmulationByte(CorePluginsGetGfxFrameBufferEmulation());
    }
    catch (...) {}
    return s;
}

// Posts a warning without ever throwing; used on paths that must not unwind.
void WarnNoThrow(std::string_view message) noexcept
{
    try { CoreAddCallbackMessage(CoreDebugMessageType::Warning, std::string(message)); }
    catch (...) {}
}

struct SessionState
{
    std::mutex mutex;
    std::unique_ptr<smash64::RollbackRecorder> recorder;
    std::unique_ptr<AsyncFileWriter> writer;
    CoreRomSettings romSettings{};
    bool loadedFromState = false;
    std::filesystem::path outputDir;
    std::uint64_t startedAtEpochMillis = 0; // names the folder this session's files share
    std::array<std::array<char, 32>, 4> playerNamesScratch{};
    bool netplaySession = false;
    std::vector<CoreAppliedCheatCode> rawCheatsScratch;
    std::vector<smash64::AppliedCheatView> cheatViewsScratch;
    std::uint64_t appliedCheatsGen = 0;
    CoreNetplaySaveData saveScratch{};
    std::array<RawSaveView, 3> saveViewsScratch{};
    SessionRomPatches romPatches;
    // Views into romPatches, built once when the session starts.
    std::vector<RomPatchView> romPatchViews;
    // Deterministic canonical timestamp per rollback frame so re-simulation across a match
    // open keeps recordedAtEpochMillis (and the output filename) identical.
    struct FrameTimestamp { int frame = -1; std::uint64_t epochMillis = 0; };
    std::array<FrameTimestamp, kFrameTimestampSlots> frameTimestamps{};
    // Size of the last live RDRAM view, so a session that stops after the core's run loop
    // has returned can still read the final game state.
    std::size_t lastRdramBytes = 0;

    RdramView LiveRdram() noexcept
    {
        RdramView view = CoreGetRdramView();
        if (view.IsValid()) { this->lastRdramBytes = view.ByteSize(); }
        return view;
    }

    RdramView RdramForStop() noexcept
    {
        RdramView view = CoreGetRdramView();
        return view.IsValid() ? view : CoreGetRdramViewAfterStop(this->lastRdramBytes);
    }

    void ResetFrameTimestamps() noexcept { this->frameTimestamps.fill(FrameTimestamp{}); }

    std::uint64_t TimestampForRollbackFrame(int gekkoFrame) noexcept
    {
        FrameTimestamp& slot = this->frameTimestamps[static_cast<std::size_t>(gekkoFrame) % kFrameTimestampSlots];
        if (slot.frame != gekkoFrame) { slot.frame = gekkoFrame; slot.epochMillis = NowEpochMillis(); }
        return slot.epochMillis;
    }

    void SyncCheatViewsFromRaw() noexcept
    {
        try
        {
            this->cheatViewsScratch.clear();
            for (const CoreAppliedCheatCode& c : this->rawCheatsScratch)
            {
                this->cheatViewsScratch.push_back({c.CheatIndex, c.Address, c.Value});
            }
        }
        catch (...) { this->cheatViewsScratch.clear(); }
    }

    // Refreshes applied cheats during WaitingForMatch/Idle frames via non-blocking try_lock
    // so live UI cheat edits take effect on the next match without racing or blocking.
    void RefreshCheatsIfIdleOrWaiting() noexcept
    {
        if (!this->recorder) { return; }
        const auto phase = this->recorder->CurrentPhase();
        if (phase != smash64::Smash64Recorder::Phase::WaitingForMatch &&
            phase != smash64::Smash64Recorder::Phase::Idle) { return; }
        if (CoreGetAppliedCheatsGeneration() == this->appliedCheatsGen) { return; }
        std::uint64_t gen = 0;
        if (CoreTryCopyAppliedCheatCodes(this->rawCheatsScratch, gen))
        {
            this->appliedCheatsGen = gen;
            this->SyncCheatViewsFromRaw();
        }
    }

    smash64::MatchOpenMetadataView BuildMetadataView() noexcept
    {
        // The idle-frame refresh can lose a try_lock race with the UI; a recording must
        // not miss a cheat change, so catch up with a blocking copy as the match opens.
        const std::uint64_t cheatsGen = CoreGetAppliedCheatsGeneration();
        if (cheatsGen != this->appliedCheatsGen)
        {
            try
            {
                CoreGetAppliedCheatCodes(this->rawCheatsScratch);
                this->appliedCheatsGen = cheatsGen;
                this->SyncCheatViewsFromRaw();
            }
            catch (...) {}
        }
        smash64::MatchOpenMetadataView view{};
        for (std::size_t p = 0; p < 4u; ++p)
        {
            this->playerNamesScratch[p].fill('\0');
#ifdef RMGK_HAVE_P2P_TRANSPORT
            // recording_player_names is filled by netplay and playback and never cleared,
            // so an offline session must not read it.
            if (this->netplaySession)
            {
                std::memcpy(this->playerNamesScratch[p].data(), recording_player_names[p], 31u);
            }
#endif
            const void* nul = std::memchr(this->playerNamesScratch[p].data(), '\0', 32u);
            const std::size_t len = nul
                ? static_cast<std::size_t>(static_cast<const char*>(nul) - this->playerNamesScratch[p].data())
                : 32u;
            view.playerNames[p] = std::string_view(this->playerNamesScratch[p].data(), len);
        }
        view.sessionSettings = ReadSessionSettings(this->romSettings, this->loadedFromState);
        view.cheats = this->cheatViewsScratch;
        std::uint32_t saveGen = 0;
        if (CoreGetRunningSaveData(this->saveScratch, saveGen))
        {
            this->saveViewsScratch[0] = {SaveKind::Eeprom, this->saveScratch.Kinds[0]};
            this->saveViewsScratch[1] = {SaveKind::Sram, this->saveScratch.Kinds[1]};
            this->saveViewsScratch[2] = {SaveKind::FlashRam, this->saveScratch.Kinds[2]};
            view.saveDataAvailable = true;
            view.saveData = this->saveViewsScratch;
        }
        view.romPatches = this->romPatchViews;
        return view;
    }
};

SessionState& Session() noexcept { static SessionState s; return s; }
} // namespace

std::optional<std::string_view> LookupSupportedRomGoodNameByMd5(std::string_view md5Hex) noexcept
{
    for (const SupportedRomEntry& entry : kSupportedRoms)
    {
        if (AsciiEqualsIgnoreCase(md5Hex, entry.md5Upper)) { return entry.canonicalGoodName; }
    }
    return std::nullopt;
}

void OnEmulationStart(
    bool enabled, std::filesystem::path outputDir, bool netplaySession,
    SessionRomPatches romPatches) noexcept
{
    g_ReplayArmed.store(false, std::memory_order_relaxed);
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.recorder && s.recorder->CurrentPhase() != smash64::Smash64Recorder::Phase::Idle)
    {
        s.recorder->StopSession(s.RdramForStop());
    }
    s.loadedFromState = false;
    s.lastRdramBytes = 0;
    s.ResetFrameTimestamps();
    if (!enabled) { return; }

    try
    {
        CoreRomSettings romSettings{};
        if (!CoreGetCurrentRomSettings(romSettings)) { return; }
        const auto canonicalGoodName = LookupSupportedRomGoodNameByMd5(romSettings.MD5);
        if (!canonicalGoodName)
        {
            CoreAddCallbackMessage(
                CoreDebugMessageType::Info,
                "Replay: recording is unavailable for this ROM (" + romSettings.GoodName +
                    ", MD5 " + romSettings.MD5 + ")");
            return;
        }
        for (const SessionRomPatches::Option& option : romPatches.options)
        {
            if (option.id.starts_with(kCustomOptionPrefix))
            {
                CoreAddCallbackMessage(
                    CoreDebugMessageType::Info,
                    "Replay: recording is unavailable with a custom game option (" + option.id + ")");
                return;
            }
        }
        s.romPatchViews.clear();
        s.romPatches = std::move(romPatches);
        for (const SessionRomPatches::GameFix& fix : s.romPatches.gameFixes)
        {
            s.romPatchViews.push_back(
                {RomPatchKind::GameFix, fix.hash, {}, {}, static_cast<std::uint8_t>(std::countr_zero(fix.bit))});
        }
        for (const SessionRomPatches::Option& option : s.romPatches.options)
        {
            s.romPatchViews.push_back({RomPatchKind::GameOption, option.hash, option.id, option.param, 0u});
        }
        s.romSettings = std::move(romSettings);
        s.netplaySession = netplaySession;
        s.outputDir = std::move(outputDir);
        s.startedAtEpochMillis = NowEpochMillis();
        if (!s.recorder) { s.recorder = std::make_unique<smash64::RollbackRecorder>(); }
        // The writer outlives emulation sessions: matches queued when a session stops are
        // written in the background, and FlushPendingWrites() drains it at shutdown.
        if (!s.writer) { s.writer = std::make_unique<AsyncFileWriter>(); }
        if (!s.writer->Start()) { return; }

        for (std::size_t k = 0; k < 3u; ++k) { s.saveScratch.Kinds[k].reserve(kMaxSaveBytes[k]); }
        s.rawCheatsScratch.reserve(64u);
        s.cheatViewsScratch.reserve(64u);
        s.appliedCheatsGen = CoreGetAppliedCheatsGeneration();
        CoreGetAppliedCheatCodes(s.rawCheatsScratch);
        s.SyncCheatViewsFromRaw();

        smash64::SessionConfig cfg{
            true, std::string(*canonicalGoodName), std::string("RMG-K ") + CoreGetVersion()};
        s.recorder->StartSession(
            std::move(cfg),
            [&s]() noexcept { return s.BuildMetadataView(); },
            [&s](smash64::FinishedMatch match) noexcept {
                try
                {
                    if (!s.writer)
                    {
                        WarnNoThrow("Replay: recording has stopped, dropping match");
                        return;
                    }
                    WriteJob job;
                    job.outputDir = s.outputDir;
                    job.sessionStartedAtEpochMillis = s.startedAtEpochMillis;
                    job.playerNames = match.playerNames;
                    job.header = std::move(match.header);
                    job.events = std::move(match.events);
                    (void)s.writer->Enqueue(std::move(job));
                }
                catch (...) { WarnNoThrow("Replay: failed to queue match for writing"); }
            },
            [](std::string_view msg) { WarnNoThrow(msg); });
        if (s.recorder->CurrentPhase() != smash64::Smash64Recorder::Phase::Idle)
        {
            g_ReplayArmed.store(true, std::memory_order_release);
            CoreAddCallbackMessage(
                CoreDebugMessageType::Info, "Replay: enabled, watching for a match");
        }
    }
    catch (...) { g_ReplayArmed.store(false, std::memory_order_relaxed); }
}

void OnEmulationStop() noexcept
{
    g_ReplayArmed.store(false, std::memory_order_relaxed);
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    // Aborts a match still being recorded; its file is queued on the writer, which keeps
    // draining in the background so stopping never waits on disk I/O.
    if (s.recorder) { s.recorder->StopSession(s.RdramForStop()); }
    s.loadedFromState = false;
    s.lastRdramBytes = 0;
    s.ResetFrameTimestamps();
}

void OnFrameSlow() noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.recorder) { return; }
    s.RefreshCheatsIfIdleOrWaiting();
    s.recorder->StepFrame(s.LiveRdram(), NowEpochMillis());
}

void OnRollbackFrameSlow(int gekkoFrame) noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.recorder || gekkoFrame < 0) { return; }
    s.RefreshCheatsIfIdleOrWaiting();
    s.recorder->OnRollbackFrame(gekkoFrame, s.LiveRdram(), s.TimestampForRollbackFrame(gekkoFrame));
}

void OnRollbackLoadSlow(int loadFrame) noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.recorder) { s.recorder->OnRollbackLoad(loadFrame, s.LiveRdram()); }
}

void OnRollbackConfirmedSlow(int confirmedFrame) noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.recorder) { s.recorder->OnRollbackConfirmed(confirmedFrame); }
}

void OnRollbackSessionStart() noexcept
{
    if (!IsReplayArmed()) { return; }
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.recorder)
    {
        s.recorder->OnRollbackSessionReset();
        s.recorder->BeginRollbackMode();
    }
    s.ResetFrameTimestamps();
}

void OnRollbackSessionReset(bool continueRollback) noexcept
{
    if (!IsReplayArmed()) { return; }
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.recorder)
    {
        s.recorder->OnRollbackSessionReset();
        if (continueRollback) { s.recorder->BeginRollbackMode(); }
    }
    s.ResetFrameTimestamps();
}

void OnStateLoaded(bool replacedSaveMemory) noexcept
{
    if (!IsReplayArmed()) { return; }
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (replacedSaveMemory) { s.loadedFromState = true; }
    if (s.recorder) { s.recorder->OnStateLoaded(s.LiveRdram()); }
}

void FlushPendingWrites(std::chrono::milliseconds timeout) noexcept
{
    g_ReplayArmed.store(false, std::memory_order_relaxed);
    std::unique_ptr<AsyncFileWriter> writer;
    {
        SessionState& s = Session();
        std::lock_guard<std::mutex> lock(s.mutex);
        writer = std::move(s.writer);
    }
    if (!writer) { return; }

    // Shutdown() joins an in-flight write without a limit, which can take forever on a
    // stalled network share. Run it on its own thread and give up waiting after the
    // timeout; the thread keeps the writer alive until its write ends or the process exits.
    struct Drain
    {
        std::mutex mutex;
        std::condition_variable doneCv;
        bool done = false;
        std::unique_ptr<AsyncFileWriter> writer;
    };
    std::shared_ptr<Drain> drain;
    try
    {
        drain = std::make_shared<Drain>();
        drain->writer = std::move(writer);
        std::thread([drain, timeout]() noexcept {
            drain->writer->Shutdown(timeout);
            std::lock_guard<std::mutex> lock(drain->mutex);
            drain->done = true;
            drain->doneCv.notify_all();
        }).detach();
    }
    catch (...)
    {
        if (drain && drain->writer) { drain->writer->Shutdown(timeout); }
        return;
    }

    constexpr std::chrono::seconds kJoinGrace{1};
    std::unique_lock<std::mutex> lock(drain->mutex);
    if (!drain->doneCv.wait_for(lock, timeout + kJoinGrace, [&drain]() { return drain->done; }))
    {
        lock.unlock();
        // The drain thread outlives this call; keep it from logging after we return.
        drain->writer->Silence();
        WarnNoThrow("Replay: gave up waiting for a pending write to finish");
    }
}
} // namespace rmgk::replay
