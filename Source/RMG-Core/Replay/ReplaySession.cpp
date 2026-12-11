/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "Replay/ReplaySession.hpp"

#include "Callback.hpp"
#include "Cheats.hpp"
#include "NetplaySave.hpp"
#include "Replay/RdramView.hpp"
#include "Replay/RollbackRecorder.hpp"
#include "RomSettings.hpp"
#include "Settings.hpp"
#include "Version.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#ifdef RMGK_HAVE_P2P_TRANSPORT
extern char recording_player_names[4][32];
#endif

namespace rmgk::replay
{
namespace
{
constexpr std::size_t kFrameTimestampSlots = 64u;
constexpr std::array<std::size_t, 3> kMaxSaveBytes = {2048u, 32768u, 131072u};

struct SupportedRomEntry
{
    std::string_view md5Upper;
    std::string_view canonicalGoodName;
};

// Whitelisted N64-native big-endian (.z64) ROM MD5s verified against mupen64plus-core's
// rom.c hashing. Restricting by MD5 prevents recording modified builds (such as +EXTRA)
// that share a GoodName but shift RDRAM addresses. 19XXTE J is omitted until confirmed.
constexpr std::array<SupportedRomEntry, 4> kSupportedRoms = {{
    {"2B2D6B295106C54216B7FC7A2F14346E", "SmashRemix2.0.1"},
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
    return s;
}

struct SessionState
{
    std::mutex mutex;
    std::unique_ptr<smash64::RollbackRecorder> recorder;
    std::unique_ptr<AsyncFileWriter> writer;
    CoreRomSettings romSettings{};
    bool loadedFromState = false;
    // Bare relative path, resolved against CWD — mirrors krec's own "records" directory
    // convention (Source/n02/n02_client.cpp) so .rmgr files land beside .krec files.
    std::filesystem::path outputDir{"replays"};
    std::array<std::array<char, 32>, 4> playerNamesScratch{};
    std::vector<CoreAppliedCheatCode> rawCheatsScratch;
    std::vector<smash64::AppliedCheatView> cheatViewsScratch;
    std::uint64_t appliedCheatsGen = 0;
    CoreNetplaySaveData saveScratch{};
    std::array<RawSaveView, 3> saveViewsScratch{};
    // Deterministic canonical timestamp per rollback frame so re-simulation across a match
    // open keeps recordedAtEpochMillis (and the output filename) identical.
    struct FrameTimestamp { int frame = -1; std::uint64_t epochMillis = 0; };
    std::array<FrameTimestamp, kFrameTimestampSlots> frameTimestamps{};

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
        smash64::MatchOpenMetadataView view{};
        for (std::size_t p = 0; p < 4u; ++p)
        {
            this->playerNamesScratch[p].fill('\0');
#ifdef RMGK_HAVE_P2P_TRANSPORT
            std::memcpy(this->playerNamesScratch[p].data(), recording_player_names[p], 31u);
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

void OnEmulationStart(bool enabled, std::filesystem::path outputDir) noexcept
{
    g_ReplayArmed.store(false, std::memory_order_relaxed);
    std::unique_ptr<AsyncFileWriter> staleWriter;
    {
        SessionState& s = Session();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.recorder && s.recorder->CurrentPhase() != smash64::Smash64Recorder::Phase::Idle)
        {
            s.recorder->StopSession(CoreGetRdramView());
        }
        staleWriter = std::move(s.writer);
        s.loadedFromState = false;
        s.ResetFrameTimestamps();
    }
    if (staleWriter) { staleWriter->Shutdown(); }
    if (!enabled) { return; }

    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    CoreRomSettings romSettings{};
    if (!CoreGetCurrentRomSettings(romSettings)) { return; }
    s.romSettings = romSettings;
    const auto canonicalGoodName = LookupSupportedRomGoodNameByMd5(romSettings.MD5);
    if (!canonicalGoodName)
    {
        CoreAddCallbackMessage(
            CoreDebugMessageType::Info,
            "Replay: recording is unavailable for this ROM (" + romSettings.GoodName +
                ", MD5 " + romSettings.MD5 + ")");
        return;
    }
    try
    {
        s.outputDir = outputDir.empty() ? std::filesystem::path("replays") : std::move(outputDir);
        if (!s.recorder) { s.recorder = std::make_unique<smash64::RollbackRecorder>(); }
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
                if (!s.writer) { return; }
                WriteJob job;
                job.outputDir = s.outputDir;
                job.playerNames = match.playerNames;
                job.header = std::move(match.header);
                job.events = std::move(match.events);
                (void)s.writer->Enqueue(std::move(job));
            },
            [](std::string_view msg) { CoreAddCallbackMessage(CoreDebugMessageType::Warning, std::string(msg)); });
        if (s.recorder->CurrentPhase() != smash64::Smash64Recorder::Phase::Idle)
        {
            g_ReplayArmed.store(true, std::memory_order_release);
        }
    }
    catch (...) { g_ReplayArmed.store(false, std::memory_order_relaxed); }
}

void OnEmulationStop() noexcept
{
    g_ReplayArmed.store(false, std::memory_order_relaxed);
    std::unique_ptr<AsyncFileWriter> writerToShutdown;
    {
        SessionState& s = Session();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.recorder) { s.recorder->StopSession(CoreGetRdramView()); }
        s.loadedFromState = false;
        s.ResetFrameTimestamps();
        writerToShutdown = std::move(s.writer);
    }
    if (writerToShutdown) { writerToShutdown->Shutdown(); }
}

void OnFrameSlow() noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.recorder) { return; }
    s.RefreshCheatsIfIdleOrWaiting();
    s.recorder->StepFrame(CoreGetRdramView(), NowEpochMillis());
}

void OnRollbackFrameSlow(int gekkoFrame) noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.recorder || gekkoFrame < 0) { return; }
    s.RefreshCheatsIfIdleOrWaiting();
    s.recorder->OnRollbackFrame(gekkoFrame, CoreGetRdramView(), s.TimestampForRollbackFrame(gekkoFrame));
}

void OnRollbackLoadSlow(int loadFrame) noexcept
{
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.recorder) { s.recorder->OnRollbackLoad(loadFrame, CoreGetRdramView()); }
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

void MarkLoadedFromState() noexcept
{
    if (!IsReplayArmed()) { return; }
    SessionState& s = Session();
    std::lock_guard<std::mutex> lock(s.mutex);
    s.loadedFromState = true;
}

void FlushPendingWrites(std::chrono::milliseconds timeout) noexcept
{
    std::unique_ptr<AsyncFileWriter> writerToFlush;
    {
        SessionState& s = Session();
        std::lock_guard<std::mutex> lock(s.mutex);
        writerToFlush = std::move(s.writer);
    }
    if (writerToFlush) { writerToFlush->Shutdown(timeout); }
}
} // namespace rmgk::replay
