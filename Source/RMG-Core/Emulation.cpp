/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#define CORE_INTERNAL
#include "MediaLoader.hpp"
#include "RomSettings.hpp"
#include "Emulation.hpp"
#include "RomHeader.hpp"
#include "Settings.hpp"
#include "SaveState.hpp"
#include "Library.hpp"
#include "Netplay.hpp"
#include "Kaillera.hpp"
#include "Debugger.hpp"
#include "Plugins.hpp"
#include "Cheats.hpp"
#include "NetplaySave.hpp"
#include "NetplayControllers.hpp"
#include "GameOptions.hpp"
#include "GameFixes.hpp"
#include "Error.hpp"
#include "File.hpp"
#include "Rom.hpp"
#include "SpeedLimiter.hpp"
#include "SpeedFactor.hpp"
#include "Callback.hpp"
#include "Compression.hpp"
#include "Directories.hpp"
#include "Replay/ReplaySession.hpp"
#include "rmgk_gekko.hpp"
#ifdef RMGK_HAVE_P2P_TRANSPORT
#include "n02_client.h"
#endif

#include "m64p/Api.hpp"

#include "ScriptingHooks.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <vector>

// Windows/POSIX dynamic loading
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

static void setRollbackLoggingEnvironment(void)
{
    const bool pifLogging = CoreSettingsGetBoolValue(SettingsID::Rollback_VerbosePifInputLogging);
    const bool glideLogging = CoreSettingsGetBoolValue(SettingsID::Rollback_VerboseGlideInputLogging);
    const bool emulationLogging = CoreSettingsGetBoolValue(SettingsID::Rollback_EmulationDiagnostics);
#ifdef _WIN32
    _putenv_s("RMGK_VERBOSE_PIF_INPUT_LOGGING", pifLogging ? "1" : "0");
    _putenv_s("RMGK_VERBOSE_GLIDE_INPUT_LOGGING", glideLogging ? "1" : "0");
    _putenv_s("RMGK_EMULATION_DIAGNOSTICS", emulationLogging ? "1" : "0");
#else
    setenv("RMGK_VERBOSE_PIF_INPUT_LOGGING", pifLogging ? "1" : "0", 1);
    setenv("RMGK_VERBOSE_GLIDE_INPUT_LOGGING", glideLogging ? "1" : "0", 1);
    setenv("RMGK_EMULATION_DIAGNOSTICS", emulationLogging ? "1" : "0", 1);
#endif
}

// Forward declarations for PIF structures
extern "C" {
    struct pif;
    struct pif_channel {
        void* jbd;
        const void* ijbd;
        uint8_t* tx;
        uint8_t* tx_buf;
        uint8_t* rx;
        uint8_t* rx_buf;
    };
    enum {
        PIF_CHANNELS_COUNT = 5,
        PIF_CONTROLLER_CHANNELS_COUNT = 4
    };

    struct pif {
        uint8_t* base;
        uint8_t* ram;
        struct pif_channel channels[PIF_CHANNELS_COUNT];
    };

    // Joybus command constants
    enum {
        JCMD_STATUS = 0x00,
        JCMD_CONTROLLER_READ = 0x01,
        JCMD_PAK_READ = 0x02,
        JCMD_PAK_WRITE = 0x03,
        JCMD_EEPROM_READ = 0x04,
        JCMD_EEPROM_WRITE = 0x05,
        JCMD_RESET = 0xff
    };

    typedef void (*pif_sync_callback_t)(struct pif*);
}

static bool parse_gekko_address(const std::string& address, std::string& remoteAddress, int& remotePort, int& frameDelay, int& predictionWindow)
{
    // GEKKO| (P2P / n02-transport) carries a single remote peer.
    // Format: GEKKO|remoteIp|remotePort|delay[|prediction]
    constexpr const char* prefix = "GEKKO|";
    if (address.rfind(prefix, 0) != 0)
    {
        return false;
    }

    const size_t remoteStart = std::char_traits<char>::length(prefix);
    const size_t portSeparator = address.find('|', remoteStart);
    if (portSeparator == std::string::npos)
    {
        return false;
    }
    const size_t delaySeparator = address.find('|', portSeparator + 1);
    if (delaySeparator == std::string::npos)
    {
        return false;
    }
    const size_t predictionSeparator = address.find('|', delaySeparator + 1);

    remoteAddress = address.substr(remoteStart, portSeparator - remoteStart);
    try
    {
        remotePort = std::stoi(address.substr(portSeparator + 1, delaySeparator - portSeparator - 1));
        if (predictionSeparator == std::string::npos)
        {
            frameDelay = std::stoi(address.substr(delaySeparator + 1));
            predictionWindow = 7;
        }
        else
        {
            frameDelay = std::stoi(address.substr(delaySeparator + 1, predictionSeparator - delaySeparator - 1));
            predictionWindow = std::stoi(address.substr(predictionSeparator + 1));
        }
    }
    catch (...)
    {
        return false;
    }

    return !remoteAddress.empty() && remotePort > 0 && remotePort <= 65535 && frameDelay >= 0 && predictionWindow >= 1;
}

// LOBBY| carries N-1 remote peers, each with its own slot and endpoint, so
// 3-/4-player rollback sessions can wire each remote actor to a distinct peer.
// Format: LOBBY|<delay>|<prediction>|<slot>,<ip>,<port>|<slot>,<ip>,<port>...
static bool parse_lobby_address(const std::string& address, int& frameDelay, int& predictionWindow,
    std::vector<LobbyRemotePeer>& remotes, int& seats, int& joinEpoch, std::vector<LobbyLocalSeat>& extraLocals, uint64_t& matchId)
{
    remotes.clear();
    seats = 0;
    joinEpoch = -1;
    extraLocals.clear();
    matchId = 0;

    constexpr const char* prefix = "LOBBY|";
    if (address.rfind(prefix, 0) != 0)
    {
        return false;
    }

    // Tokenize on '|' starting after the prefix.
    std::vector<std::string> tokens;
    size_t pos = std::char_traits<char>::length(prefix);
    while (pos <= address.size())
    {
        const size_t next = address.find('|', pos);
        if (next == std::string::npos)
        {
            tokens.push_back(address.substr(pos));
            break;
        }
        tokens.push_back(address.substr(pos, next - pos));
        pos = next + 1;
    }

    // Need at least: delay, prediction, and one peer entry or option.
    if (tokens.size() < 3)
    {
        return false;
    }

    try
    {
        frameDelay = std::stoi(tokens[0]);
        predictionWindow = std::stoi(tokens[1]);
    }
    catch (...)
    {
        return false;
    }
    if (frameDelay < 0 || predictionWindow < 1)
    {
        return false;
    }

    for (size_t i = 2; i < tokens.size(); i++)
    {
        const std::string& tok = tokens[i];
        // Options ride as key=value tokens among the peers: seats=<ports the
        // match emulates>, join=<epoch> for a late joiner, and one
        // local=<slot>:<controller> per other player on this PC.
        const size_t equals = tok.find('=');
        if (equals != std::string::npos)
        {
            const std::string key = tok.substr(0, equals);
            try
            {
                if (key == "match") {
                    matchId = std::stoull(tok.substr(equals + 1));
                    continue;
                }
                if (key == "local")
                {
                    const size_t colon = tok.find(':', equals);
                    if (colon == std::string::npos)
                        return false;
                    LobbyLocalSeat seat{};
                    seat.slot = std::stoi(tok.substr(equals + 1, colon - equals - 1));
                    seat.controller = std::stoi(tok.substr(colon + 1));
                    extraLocals.push_back(seat);
                    continue;
                }
                const int value = std::stoi(tok.substr(equals + 1));
                if (key == "seats" && value >= 2 && value <= 4)
                    seats = value;
                else if (key == "join" && value >= 0)
                    joinEpoch = value;
            }
            catch (...)
            {
                return false;
            }
            continue;
        }
        const size_t firstComma = tok.find(',');
        if (firstComma == std::string::npos)
        {
            return false;
        }
        const size_t secondComma = tok.find(',', firstComma + 1);
        if (secondComma == std::string::npos)
        {
            return false;
        }
        LobbyRemotePeer peer{};
        try
        {
            peer.slot = std::stoi(tok.substr(0, firstComma));
            peer.ip = tok.substr(firstComma + 1, secondComma - firstComma - 1);
            if (peer.ip == "ice")
            {
                peer.userId = std::stoull(tok.substr(secondComma + 1));
                if (peer.userId == 0)
                    return false;
            }
            else
            {
                const int parsedPort = std::stoi(tok.substr(secondComma + 1));
                if (parsedPort <= 0 || parsedPort > 65535 || peer.ip.empty())
                    return false;
                peer.port = static_cast<unsigned short>(parsedPort);
            }
            if (peer.slot < 1 || peer.slot > 4)
                return false;
        }
        catch (...)
        {
            return false;
        }
        remotes.push_back(std::move(peer));
    }

    // No peers is a match played on this PC alone: several players here, or a
    // host alone until someone is added, which only a match open to late
    // joiners allows.
    return !remotes.empty() || !extraLocals.empty() || seats > 0;
}

// Size a lobby session by the highest occupied SEAT, not the player count.
// Seats are N64 controller ports and the lobby lets them be sparse — two
// players in P1 and P3 is a 3-port session with one empty port, not a 2-port
// one. Using the count here made the slot-3 player fail its own
// `slot > players` check. A match that can take late joiners emulates every
// seat the room has (seats=), so the session needn't grow for one. An empty
// seat has no controller plugged in until someone takes it, or an idle one in
// a match with older clients (CoreNetplayControllers::PluggedPorts).
static int lobby_total_seats(int player, int seats, const std::vector<LobbyRemotePeer>& remotes,
    const std::vector<LobbyLocalSeat>& extraLocals)
{
    int totalSeats = std::max(player, seats);
    for (const auto& remote : remotes)
    {
        totalSeats = std::max(totalSeats, remote.slot);
    }
    for (const auto& seat : extraLocals)
    {
        totalSeats = std::max(totalSeats, seat.slot);
    }
    return totalSeats;
}

// The controllers a session emulates in place of the input plugin's
// (NetplayControllers.hpp), or none for the input plugin's as always:
//  - local rollback testing: this PC's own paks, controller N on port N,
//    less those the ROM database rules out
//  - a lobby match or late join: the ones its manifest staged, as given;
//    none from a host before them
//  - a direct (GEKKO) session: two ports without paks
//  - a live replay: the ones its match's manifest staged
//  - a replay file: its record, or no paks when the file only says it was
//    made with them; none for an older file
// Kaillera server games and offline play keep the input plugin's. Fails
// only on a replay file whose record can't be read.
static bool session_controllers_for(const std::string& address, int player, bool localRollbackEnabled,
    std::optional<CoreNetplayControllers>& controllers)
{
    controllers.reset();

    if (localRollbackEnabled)
    {
        CoreRomSettings romSettings;
        const std::string romMd5 = CoreGetCurrentRomSettings(romSettings) ? romSettings.MD5 : std::string();
        CoreNetplayControllers local;
        local.Ports = 4;
        for (int i = 0; i < 4; i++)
        {
            local.Paks[static_cast<size_t>(i)] = CoreGetLocalNetplayPak(i, romMd5);
        }
        // as a lobby host leaves them out (NetplayControllers.hpp)
        if (!CoreApplyRomDatabaseToOpenRomControllers(local))
        {
            local.Paks.fill(CoreNetplayPak::None);
        }
        controllers = local;
        return true;
    }

#ifdef NETPLAY
    if (address.rfind("GEKKO|", 0) == 0)
    {
        CoreNetplayControllers direct;
        direct.Ports = 2;
        controllers = direct;
        return true;
    }

    CoreNetplayControllers staged;
    if (address.rfind("LOBBY|", 0) == 0)
    {
        int frameDelay = 0;
        int predictionWindow = 0;
        std::vector<LobbyRemotePeer> remotes;
        int seats = 0;
        int joinEpoch = -1;
        uint64_t matchId = 0;
        std::vector<LobbyLocalSeat> extraLocals;
        if (CoreGetNetplayControllers(staged) &&
            parse_lobby_address(address, frameDelay, predictionWindow, remotes, seats, joinEpoch, extraLocals, matchId))
        {
            // every peer sizes the session alike (start_lobby_session)
            staged.Ports = std::clamp(lobby_total_seats(player, seats, remotes, extraLocals), 1, 4);
            controllers = staged;
        }
        return true;
    }

#ifdef RMGK_HAVE_P2P_TRANSPORT
    if (address == "KAILLERA" && CoreIsKailleraPlaybackMode())
    {
        const int ports = std::clamp(CoreGetKailleraNumPlayers(), 1, 4);
        if (n02::playbackIsStream())
        {
            if (CoreGetNetplayControllers(staged))
            {
                staged.Ports = ports;
                controllers = staged;
            }
            return true;
        }
        if (!n02::playbackKnowsControllers())
        {
            return true;
        }
        CoreNetplayControllers recorded;
        const std::string record = n02::playbackControllers();
        if (!record.empty() && !CoreDeserializeNetplayControllers(record, recorded))
        {
            return false;
        }
        recorded.Ports = ports;
        controllers = recorded;
        return true;
    }
#endif // RMGK_HAVE_P2P_TRANSPORT
#endif // NETPLAY

    (void)address;
    (void)player;
    return true;
}

//
// Local Variables
//

// Frame counter for Kaillera sync (updated via frame callback)
static int s_CurrentFrame = 0;

static bool pif_channel_has_command(const pif_channel& channel)
{
    return channel.tx != nullptr &&
           channel.rx != nullptr &&
           channel.tx_buf != nullptr &&
           channel.rx_buf != nullptr;
}

// Snapshot of controller channel data captured on each PIF read.
// Populated by SnapshotPifChannels; consumed by CoreGetControllerState.
struct PifControllerSnapshot {
    bool valid = false;
    bool connected = false;
    uint8_t data[4] = {};  // [buttons_hi][buttons_lo][x][y]
};
static PifControllerSnapshot s_ControllerSnapshot[PIF_CONTROLLER_CHANNELS_COUNT] = {};

static void SnapshotPifChannels(struct pif* pif)
{
    for (int i = 0; i < PIF_CONTROLLER_CHANNELS_COUNT; i++) {
        const pif_channel& ch = pif->channels[i];
        const bool has = pif_channel_has_command(ch);
        // Bit 0x80 of the rx length byte is the JoyBus "device not present" error flag.
        // It is set by the core when no controller is connected on this channel.
        const bool connected = has && (*ch.rx & 0x80) == 0;
        s_ControllerSnapshot[i].connected = connected;
        if (connected && ch.tx_buf[0] == JCMD_CONTROLLER_READ) {
            s_ControllerSnapshot[i].valid = true;
            s_ControllerSnapshot[i].data[0] = ch.rx_buf[0];
            s_ControllerSnapshot[i].data[1] = ch.rx_buf[1];
            s_ControllerSnapshot[i].data[2] = ch.rx_buf[2];
            s_ControllerSnapshot[i].data[3] = ch.rx_buf[3];
        } else {
            s_ControllerSnapshot[i].valid = false;
        }
    }
}

#ifdef SCRIPTING_ENABLED
static void ScriptingPifCallback(struct pif* pif)
{
    SnapshotPifChannels(pif);
}
#endif
// Set by the video extension while M64CMD_EXECUTE runs (on the emulation
// thread, or a plugin thread it waits for) and read once it returns.
static std::string s_EmulationStartError;

#ifdef NETPLAY
// Maximum players supported by Kaillera
#define MAX_PLAYERS 8

// Cache for preventing duplicate syncs within same frame
static int s_LastSyncFrame = -1;
static uint32_t s_CachedSyncBuffer[MAX_PLAYERS] = {0};
static int s_CachedNumReceived = 0;

// Track whether we've already synced since the last frame advance
// This is more reliable than comparing frame numbers due to callback timing
static bool s_SyncedThisFrame = false;

// The game sets each command's tx/rx lengths in PIF RAM, and a netplay host can
// patch the game's code, so check them before writing a fixed-size response
// into rx_buf (mirrors upstream mupen64plus-core 305d57a for netplay.c).
static bool pif_channel_has_lengths(const pif_channel& channel, uint8_t tx, uint8_t rx)
{
    return (*channel.tx & 0x3f) == tx &&
           (*channel.rx & 0x3f) == rx;
}
#endif
#if defined(NETPLAY) && defined(RMGK_HAVE_P2P_TRANSPORT)
// A replay's port swaps move the paks as in its match: between the same two
// frames (frameEnd). A no-op when they're there already. atInput only makes up
// for a swap that no frame's end came to, such as right after a loaded state.
static void apply_playback_pak_map(bool frameEnd)
{
    CoreNetplayControllers controllers;
    if (!CoreIsKailleraPlaybackMode() || !CoreGetSessionControllers(controllers))
    {
        return;
    }
    const int map = frameEnd ? n02::playbackPakMapAtFrameEnd() : n02::playbackPakMapAtInput();
    if (map >= 0)
    {
        CoreSetSessionPakMap(map);
    }
}
#endif

// Frame callback function
static void FrameCallback(unsigned int frameIndex)
{
    s_CurrentFrame = frameIndex;
    CoreDebugOnFrame();
#if defined(NETPLAY) && defined(RMGK_HAVE_P2P_TRANSPORT)
    apply_playback_pak_map(true);
#endif
#ifdef NETPLAY
    // lockstep frame buffer copies without a GekkoNet session (it returns at once otherwise)
    rmgk_gekko::fblock_offline_frame(frameIndex);
#endif
#ifdef NETPLAY
    // Reset sync flag at the start of each new frame
    // This ensures we sync exactly once per frame regardless of PIF polling timing
    s_SyncedThisFrame = false;
#endif

    // Check armed first (single relaxed atomic load) before querying GekkoNet so
    // disarmed sessions never touch rmgk_gekko::is_executing() on the per-frame path.
    // During GekkoNet rollback execution, rmgk_gekko drives OnRollbackFrameFast() directly.
    if (rmgk::replay::IsReplayArmed()) [[unlikely]]
    {
        if (!rmgk_gekko::is_executing())
        {
            rmgk::replay::OnFrameSlow();
        }
    }
    
    if (CoreGetScriptingHooks().onFrameUpdate) {
        // If the core exports debugger functions, sample the current PC once per frame.
        uint32_t pc = 0;
        {
            using ptr_DebugGetCPUDataPtr = void* (*)(m64p_dbg_cpu_data);
            static ptr_DebugGetCPUDataPtr getPtr = nullptr;
            static bool resolved = false;
            if (!resolved) {
                void* coreHandle = m64p::Core.GetHandle();
                if (coreHandle) {
#ifdef _WIN32
                    getPtr = (ptr_DebugGetCPUDataPtr)GetProcAddress((HMODULE)coreHandle, "DebugGetCPUDataPtr");
#else
                    getPtr = (ptr_DebugGetCPUDataPtr)dlsym(coreHandle, "DebugGetCPUDataPtr");
#endif
                }
                resolved = true;
            }
            if (getPtr) {
                // Read EPC (COP0 register 14): the address where the game was executing
                // when the VI interrupt fired. M64P_CPU_PC gives the interrupt handler's
                // PC (always OS kernel code), while EPC gives the interrupted game code.
                uint32_t* cp0 = static_cast<uint32_t*>(getPtr(M64P_CPU_REG_COP0));
                if (cp0) {
                    pc = cp0[14]; // CP0_EPC_REG
                }
            }
        }
        CoreGetScriptingHooks().onFrameUpdate(pc);
    }
}

// Per-instruction PC callback (called from mupen64plus-core interpreter loop)
#ifdef SCRIPTING_ENABLED
static void ScriptingPCCallback(void* Context, uint32_t pc)
{
    (void)Context;
    if (CoreGetScriptingHooks().onPCUpdate)
        CoreGetScriptingHooks().onPCUpdate(pc);
}
#endif
// Spectate keyframe restore: a savestate the spectator must load before consuming any
// recorded input, so its replay starts from the broadcaster's snapshot (frame F) rather
// than boot. Staged from the UI thread (CoreStageSpectateKeyframe); loaded exactly once
// on the emulation thread in the PIF sync below — the rollback load is synchronous, so it
// must run on the emulation thread, not cross-thread from the UI.
static std::mutex          s_SpectateKeyframeMutex;
static std::vector<unsigned char> s_SpectateKeyframeBuf;
// emulation-thread-owned copy handed to the deferred load (see the staging code)
static std::vector<unsigned char> s_SpectateKeyframeLoadBuf;
static int                 s_SpectateKeyframeFrame = -1;
static bool                s_SpectateKeyframeStaged = false;
static bool                s_SpectateKeyframeLoaded = false;
// A replay file's join state is queued in the core, which says how the load went
// later (CoreEmulationStateLoaded). Both are touched only on the emulation thread.
static bool                s_ReplayJoinStateLoading = false;
static bool                s_ReplayJoinStateFailed = false;

// Spectate keyframe divergence probe (diagnostic): after loading a keyframe, hash the
// just-restored state (= the broadcaster's S(frame)) and the state at the start of each
// of the next frames the spectator replays, dumping them to <prefix>_spectate.log so
// they can be diffed against the broadcaster's per-frame host probe to find the first
// divergent frame. All probe state below is touched only on the emulation thread.
// -1 = inactive; 1..N = how many replayed frames still to hash.
static constexpr bool      kSpectateProbeEnabled = false;
static int                 s_SpectateProbeSeq = -1;
static int                 s_SpectateProbeFrameBase = -1;
static std::vector<unsigned char> s_SpectateProbeScratch;
// Diagnostic: hash of the spectator's state at the moment the deferred keyframe load was
// staged (pre-jump). Compared at seq 0 to tell "load never drained" (resaved==prejump)
// from "load landed" (resaved==kfbuf).
static uint64_t            s_SpectatePreJumpHash = 0;
// Companion to the state probe: logs the actual controller input the spectator APPLIES
// each frame after the keyframe load, so it can be diffed against the broadcaster's
// recorded krec input per frame. Tells us whether the boundary divergence is an input
// misalignment (inputs differ / are shifted) or hidden state (inputs identical but the
// state still forks). -1 = inactive; 0..N = frames applied since load.
static int                 s_SpectateInputProbeCount = -1;

#ifdef RMGK_HAVE_P2P_TRANSPORT
// Playback seeking. The UI starts a seek; the emulation thread ends it in the PIF
// sync right after the record before the target was played, so a jump lands on
// its record instead of wherever a UI timer next looks. Seeks run without the
// speed limiter and, when the graphics plugin can, without rendering. Rendering
// resumes a few records early so the first frame shown is a drawn one.
static constexpr int       kPlaybackSeekRenderLead = 5;
static std::mutex          s_PlaybackSeekMutex;
static std::atomic<int>    s_PlaybackSeekTarget{-1};
static std::atomic<bool>   s_PlaybackSeekSkipping{false};
static bool                s_PlaybackSeekLimiter = true; // speed limiter state to restore
static bool                s_PlaybackSeekPause = false;  // pause on arrival
static int                 s_PlaybackSeekStartRecord = 0;
static std::chrono::steady_clock::time_point s_PlaybackSeekStartTime;
static unsigned int        s_PlaybackSeekSkipped = 0;
static unsigned int        s_PlaybackSeekRendered = 0;

// renders again, adding up what the plugin skipped. Needs s_PlaybackSeekMutex.
static void stop_playback_seek_skipping(void)
{
    if (s_PlaybackSeekSkipping.exchange(false))
    {
        unsigned int skipped = 0;
        unsigned int rendered = 0;
        CorePluginsSetGfxSkipRendering(false, &skipped, &rendered);
        s_PlaybackSeekSkipped += skipped;
        s_PlaybackSeekRendered += rendered;
    }
}

static void finish_playback_seek(bool arrived)
{
    std::lock_guard<std::mutex> lock(s_PlaybackSeekMutex);
    if (s_PlaybackSeekTarget.exchange(-1) < 0)
    {
        return;
    }

    stop_playback_seek_skipping();
    CoreSetFrameOutput(CoreFrameOutput_All);
    CoreSetSpeedLimiterState(s_PlaybackSeekLimiter);

    if (arrived && s_PlaybackSeekPause)
    {
        CorePauseEmulation(); // takes effect at the next VI, the target record's frame
    }

    if (arrived)
    {
        const int records = n02::playbackGetCurrentFrame() - s_PlaybackSeekStartRecord;
        const double seconds = std::chrono::duration<double>(
            std::chrono::steady_clock::now() - s_PlaybackSeekStartTime).count();
        std::ostringstream stream;
        stream << "Playback jump: " << records << " records in " << std::fixed << std::setprecision(2)
               << seconds << " s (" << static_cast<int>(seconds > 0 ? records / seconds : 0)
               << " records/s), rendering skipped for " << s_PlaybackSeekSkipped << " of "
               << (s_PlaybackSeekSkipped + s_PlaybackSeekRendered) << " display lists";
        CoreAddCallbackMessage(CoreDebugMessageType::Info, stream.str());
    }
}

// emulation thread, after each record played
static void playback_seek_step(void)
{
    const int target = s_PlaybackSeekTarget.load();
    if (target < 0)
    {
        return;
    }

    const int played = n02::playbackGetCurrentFrame();
    if (played >= target)
    {
        finish_playback_seek(true);
    }
    else if (played >= target - kPlaybackSeekRenderLead && s_PlaybackSeekSkipping.load())
    {
        std::lock_guard<std::mutex> lock(s_PlaybackSeekMutex);
        stop_playback_seek_skipping();
    }
}
#endif // RMGK_HAVE_P2P_TRANSPORT

// The speed factor a krec playback started with, restored when it stops so a
// speed picked for the playback doesn't carry into the next session (the core
// keeps it across ROMs). -1 = not playing back.
static std::atomic<int> s_PlaybackSpeedRestore{-1};

// See CoreSetReplayRecordingForSession().
static std::atomic<bool> s_ReplayRecordingForSession{true};

// Whether the running playback is of a lobby match, from a file or live. It then
// needs what differs between a rollback match and a Kaillera game: the timing of
// PI and SI interrupts and the answer to the controller check.
static bool s_LobbyMatchPlayback = false;

// Kaillera PIF sync callback (called from mupen64plus-core after netplay sync)
static void KailleraPifSyncCallback(struct pif* pif)
{
#ifdef SCRIPTING_ENABLED
    SnapshotPifChannels(pif);
#endif
#ifdef NETPLAY
    if (rmgk_gekko::is_netplay_session_active()) {
        return;
    }

    if (!CoreHasInitKaillera()) {
        return;
    }

    int player_num = CoreGetKailleraPlayerNumber();
    int num_players = CoreGetKailleraNumPlayers();

    if (player_num < 1 || player_num > MAX_PLAYERS) {
        return; // Invalid player number
    }

    // Playback/spectate has no local player: every player's input comes from the krec.
    // In this mode we must NEVER read or inject this machine's physical controller —
    // doing so was overriding the recorded input with the viewer's idle joystick and
    // desyncing the replay. Live netplay (false) still submits the local controller.
    const bool inPlayback = CoreIsKailleraPlaybackMode();

    // A replay of a match that unplugs the ports without a player
    // (CoreNetplayControllers::PluggedPorts). Its inputs say which those are.
    CoreNetplayControllers sessionControllers;
    const bool hasSessionControllers = CoreGetSessionControllers(sessionControllers);
    const bool unplugsPorts = inPlayback && hasSessionControllers && sessionControllers.PluggedPorts != 0;

    // Check if this is a controller read command for channel 0 (local player)
    // We only want to sync on actual input reads, not status queries or other commands
    bool isControllerRead = (pif_channel_has_command(pif->channels[0]) &&
                             pif->channels[0].tx_buf[0] == JCMD_CONTROLLER_READ);
    // Such a match took its inputs at a read of any port: a game may leave out
    // port 1 once its controller is gone.
    for (int i = 1; unplugsPorts && !isControllerRead && i < sessionControllers.Ports; i++) {
        isControllerRead = pif_channel_has_command(pif->channels[i]) &&
                           pif->channels[i].tx_buf[0] == JCMD_CONTROLLER_READ;
    }

    // Only sync with Kaillera on controller read commands, and only once per frame
    // This prevents syncing on JCMD_STATUS which would send zero input
    if (isControllerRead && !s_SyncedThisFrame) {
        // First controller read this frame - read local input and sync with Kaillera
        s_SyncedThisFrame = true;  // Mark as synced BEFORE calling Kaillera

        // Spectate keyframe restore: the first controller read after a keyframe is
        // staged, jump to the broadcaster's snapshot before consuming any
        // recorded input. The load must NOT happen synchronously here — this runs inside
        // an SI DMA (dma_si_read -> update_pif_ram -> sync callback), and a full machine
        // load mid-SI / mid-dynarec-block leaves the half-finished SI completion and the
        // rest of the current block running on top of the restored state, desyncing at
        // F+1. Instead defer it: the core performs the load at its next safe interrupt
        // boundary (gen_interrupt), exactly like a normal savestate load, then the game
        // re-dispatches cleanly from the restored PC and consumes the first tail
        // record. The broadcaster captured this state after frame F, so that record is
        // F+1—not F. (One controller poll per frame is assumed: gen_interrupt fires between
        // this pre-load read and the next read, so the load is done by then.)
        {
            std::lock_guard<std::mutex> kfLock(s_SpectateKeyframeMutex);
            // Wait until the krec tail has actually arrived (>=1 indexed input record)
            // before loading. The server slices the tail to the first input after the
            // saved state, so frameIndex[0] is exactly that next record. Loading before
            // it arrives would leave nothing to realign the reader to.
#ifdef RMGK_HAVE_P2P_TRANSPORT
            // A late joiner's replay file starts from its state the same way (staged
            // in CoreStartEmulation). Only ever into a playback: never a live game.
            if (inPlayback && s_SpectateKeyframeStaged && !s_SpectateKeyframeLoaded &&
                !s_SpectateKeyframeBuf.empty() && n02::playbackGetTotalFrames() > 0) {
                // The deferred load keeps a raw pointer until gen_interrupt drains it,
                // outside this lock. Hand it a copy only this thread touches, so a new
                // keyframe arriving or CoreClearSpectateKeyframe() on the UI thread
                // can't free the buffer underneath it.
                s_SpectateKeyframeLoadBuf = s_SpectateKeyframeBuf;
                CoreRollbackState kfState{};
                kfState.buffer = s_SpectateKeyframeLoadBuf.data();
                kfState.len    = static_cast<int>(s_SpectateKeyframeLoadBuf.size());
                kfState.frame  = s_SpectateKeyframeFrame;
                const bool deferOk = CoreRollbackLoadGameStateDeferred(kfState);

                // Realign the krec reader to the first record after the snapshot. ROM boot
                // may poll controllers before the deferred load lands; seeking to zero
                // ensures none of those speculative reads shift the post-load input tail.
                // A replay file whose first record is still unplayed stays where it is,
                // so the chat ahead of that record still shows.
                const bool seekOk = (!n02::playbackIsStream() && n02::playbackGetCurrentFrame() == 0) ||
                                    n02::playbackSeekToFrame(0);
                if (!deferOk || !seekOk)
                {
                    CoreSetError("Could not align the live replay keyframe with its input tail");
                    n02::playbackStopStream();
                    return;
                }
                s_SpectateKeyframeLoaded = true;
                s_ReplayJoinStateLoading = !n02::playbackIsStream();

                if (kSpectateProbeEnabled)
                {
                    // Optional diagnostic: compare post-load state/input hashes with the
                    // broadcaster when investigating a deterministic divergence.
                    s_SpectateProbeFrameBase = s_SpectateKeyframeFrame;
                    s_SpectateProbeScratch.assign(s_SpectateKeyframeBuf.size() + 65536, 0);
                    s_SpectateProbeSeq = 0;
                    s_SpectatePreJumpHash = 0;
                    CoreRollbackState pj{};
                    if (CoreRollbackSaveGameStateInto(pj, s_SpectateProbeScratch.data(),
                                                      static_cast<int>(s_SpectateProbeScratch.size()),
                                                      s_SpectateKeyframeFrame)) {
                        s_SpectatePreJumpHash = rmgk_gekko::hash_bytes(pj.buffer,
                                                    static_cast<size_t>(pj.len));
                    }
                    std::ostringstream sc;
                    sc << "spectate_stage frame=" << s_SpectateKeyframeFrame
                       << " kflen=" << s_SpectateKeyframeBuf.size()
                       << " prejump_hash=" << std::hex << s_SpectatePreJumpHash << std::dec
                       << " tail_frames=" << n02::playbackGetTotalFrames()
                       << " defer_ok=" << (deferOk ? 1 : 0)
                       << " seek_ok=" << (seekOk ? 1 : 0);
                    rmgk_gekko::write_spectate_probe(sc.str());
                    s_SpectateInputProbeCount = 0;
                }
                else
                {
                    s_SpectateProbeSeq = -1;
                    s_SpectateProbeFrameBase = -1;
                    s_SpectateProbeScratch.clear();
                    s_SpectatePreJumpHash = 0;
                    s_SpectateInputProbeCount = -1;
                }

                // Don't consume a krec record on this pre-load read; clear the per-frame
                // sync flag so the first read after the deferred load consumes tail[0].
                s_SyncedThisFrame = false;
                return;
            }
#endif
        }

        // Divergence probe seq 1..N: each subsequent frame's first controller read runs
        // at the start of that frame, i.e. AFTER the previous frame fully advanced — so
        // re-saving here fingerprints the spectator's state at the start of replayed
        // frame (base + seq), comparable to the broadcaster's host probe for that frame.
        // A mismatch starting at base+1 means the very first replayed input is wrong
        // (boundary alignment); a mismatch only after many clean frames means a slow
        // reseed from state the savestate doesn't carry.
        if (s_SpectateProbeSeq >= 0 && s_SpectateProbeSeq <= 30) {
            const int probeFrame = s_SpectateProbeFrameBase + s_SpectateProbeSeq;
            CoreRollbackState probe{};
            if (CoreRollbackSaveGameStateInto(probe, s_SpectateProbeScratch.data(),
                                              static_cast<int>(s_SpectateProbeScratch.size()), probeFrame)) {
                const uint64_t h = rmgk_gekko::hash_bytes(probe.buffer, static_cast<size_t>(probe.len));
                std::ostringstream stream;
                stream << "spectate_probe side=spec frame=" << probeFrame
                       << " hash=" << std::hex << h << std::dec
                       << " len=" << probe.len;
                rmgk_gekko::write_spectate_probe(stream.str());

                // DECISIVE load-landed check: seq 0 is the first read after the deferred
                // keyframe load should have drained at gen_interrupt. If the load landed,
                // re-saving here reproduces the keyframe buffer byte-for-byte (Phase 1
                // idempotency), so resaved_hash == kfbuf_hash. If they differ, the load
                // never executed (the spectator is still on its own boot/replay timeline).
                if (s_SpectateProbeSeq == 0) {
                    uint64_t kfHash = 0; size_t kfLen = 0;
                    {
                        std::lock_guard<std::mutex> kfLock(s_SpectateKeyframeMutex);
                        kfLen = s_SpectateKeyframeBuf.size();
                        if (kfLen > 0)
                            kfHash = rmgk_gekko::hash_bytes(s_SpectateKeyframeBuf.data(), kfLen);
                    }
                    const char* verdict = (kfLen > 0 && kfHash == h) ? "landed"
                                        : (h == s_SpectatePreJumpHash)  ? "NOT_DRAINED"
                                        : "other";
                    std::ostringstream lc;
                    lc << "spectate_loadcheck frame=" << probeFrame
                       << " kfbuf_hash=" << std::hex << kfHash
                       << " resaved_hash=" << h
                       << " prejump_hash=" << s_SpectatePreJumpHash << std::dec
                       << " kflen=" << kfLen << " resavedlen=" << probe.len
                       << " verdict=" << verdict;
                    rmgk_gekko::write_spectate_probe(lc.str());
                }
            }
            s_SpectateProbeSeq++;
        }

        // Live netplay submits THIS client's local controller in slot 0 and gets back
        // all players' synced inputs. In playback/spectate slot 0 must stay zero so the
        // krec fully populates the buffer — reading the local controller here is what
        // drove the spectator's P1 with the viewer's joystick.
        uint32_t sync_buffer[MAX_PLAYERS] = {0};
        if (!inPlayback && pif_channel_has_command(pif->channels[0]) &&
            pif_channel_has_lengths(pif->channels[0], 1, 4)) {
            uint8_t* rx = pif->channels[0].rx_buf;
            sync_buffer[0] = (rx[0] << 24) | (rx[1] << 16) | (rx[2] << 8) | rx[3];
        }

        // Synchronize with Kaillera - this must be called exactly ONCE per emulator frame
        int ret = CoreModifyKailleraPlayValues(sync_buffer, sizeof(uint32_t), sizeof(sync_buffer));

        if (ret < 0) {
            // Game ended or network error. For live netplay we keep emulation
            // running so the user can manually exit; for krec playback there
            // are no more inputs to feed, so stop emulation here (the dialog
            // timer would otherwise only catch this while the dialog is open).
            const bool wasPlayback = CoreIsKailleraPlaybackMode();
            CoreMarkKailleraGameInactive();
            s_CachedNumReceived = 0;
            for (int i = 0; i < MAX_PLAYERS; i++) {
                s_CachedSyncBuffer[i] = 0;
            }
            if (wasPlayback) {
                CoreStopEmulation();
            }
            return;
        }

        if (ret == 0) {
            // No fresh synced input this frame. Live netplay: frame-delay buffering —
            // return and let the previous cached input stand. Playback/spectate: the
            // next krec record hasn't arrived yet (live edge); do NOT return, because the
            // viewer's physical controller is still sitting in PIF RAM and would drive
            // this frame. Fall through so the PIF write re-applies the last cached krec
            // input (or forced neutral) instead of the local controller.
            if (!inPlayback) {
                return;
            }
        } else {
            int num_received = ret / sizeof(uint32_t);

#ifdef RMGK_HAVE_P2P_TRANSPORT
            // The frame began with the paks where they belong, except right
            // after a loaded state.
            if (inPlayback) {
                apply_playback_pak_map(false);
            }
#endif
            if (unplugsPorts) {
                CoreSetSessionPluggedPorts(CoreTakeNetplayPluggedPorts(sync_buffer,
                    std::min(num_received, sessionControllers.Ports)));
            }

            // Cache synced results for subsequent polls this frame and for writing to PIF
            s_CachedNumReceived = num_received;
            for (int i = 0; i < MAX_PLAYERS; i++) {
                s_CachedSyncBuffer[i] = sync_buffer[i];
            }

            // Spectate input probe: log the input the spectator actually applies this
            // frame so it lines up with the broadcaster's recorded krec bytes.
            if (s_SpectateInputProbeCount >= 0 && s_SpectateInputProbeCount <= 30 && num_received > 0) {
                std::ostringstream istream;
                istream << "spectate_input side=spec frame=" << (s_SpectateProbeFrameBase + s_SpectateInputProbeCount)
#ifdef RMGK_HAVE_P2P_TRANSPORT
                        << " mode=" << n02::getActiveMode()
#endif
                        << " ipb=" << (inPlayback ? 1 : 0);
                for (int p = 0; p < num_received && p < 2; p++) {
                    char buf[16];
                    snprintf(buf, sizeof(buf), " p%d=%08x", p, s_CachedSyncBuffer[p]);
                    istream << buf;
                }
                rmgk_gekko::write_spectate_probe(istream.str());
                s_SpectateInputProbeCount++;
            }

#ifdef RMGK_HAVE_P2P_TRANSPORT
            if (inPlayback) {
                playback_seek_step();
            }
#endif
        }
    }

    // Write synchronized inputs to PIF RAM for all netplay players.
    // JCMD_STATUS/JCMD_RESET are handled unconditionally so games detect
    // controllers even before the first Kaillera sync (needed for playback
    // without a physical controller connected).
    // JCMD_CONTROLLER_READ data injection is gated on cache availability.
    int numPlayers = CoreGetKailleraNumPlayers();
    if (numPlayers > PIF_CONTROLLER_CHANNELS_COUNT) {
        numPlayers = PIF_CONTROLLER_CHANNELS_COUNT;
    }

    // A replay of a match with its own controllers (NetplayControllers.hpp):
    // the core already answered every command as the match did, paks
    // included. Only the buttons and stick come from here.
    if (hasSessionControllers) {
        for (int i = 0; i < numPlayers && i < sessionControllers.Ports; i++) {
            if (pif_channel_has_command(pif->channels[i]) &&
                pif->channels[i].tx_buf[0] == JCMD_CONTROLLER_READ &&
                pif_channel_has_lengths(pif->channels[i], 1, 4) && pif->channels[i].rx_buf != NULL) {
                // as below: neutral until the replay's first input
                const bool cached = s_CachedNumReceived > 0 && i < s_CachedNumReceived;
                const uint32_t value = cached ? s_CachedSyncBuffer[i] : 0;
                if (cached || inPlayback) {
                    uint8_t* rx = pif->channels[i].rx_buf;
                    rx[0] = (value >> 24) & 0xFF;
                    rx[1] = (value >> 16) & 0xFF;
                    rx[2] = (value >> 8) & 0xFF;
                    rx[3] = value & 0xFF;
                }
            }
        }
        return;
    }

    for (int i = 0; i < numPlayers && i < MAX_PLAYERS; i++) {
        if (pif_channel_has_command(pif->channels[i])) {
            // Always clear error bits to show controller as connected
            *pif->channels[i].rx &= ~0xC0;

            uint8_t cmd = pif->channels[i].tx_buf[0];

            if (cmd == JCMD_STATUS || cmd == JCMD_RESET) {
                // Controller detection - force standard controller type response
                if (pif_channel_has_lengths(pif->channels[i], 1, 3)) {
                    // JDT_JOY_ABS_COUNTERS | JDT_JOY_PORT, in the byte order a rollback
                    // match answers with, or the other one Kaillera games always had
                    uint16_t type = s_LobbyMatchPlayback ? 0x0005 : 0x0500;
                    pif->channels[i].rx_buf[0] = (uint8_t)(type >> 0);
                    pif->channels[i].rx_buf[1] = (uint8_t)(type >> 8);
                    pif->channels[i].rx_buf[2] = 0; // No pak status
                }
            }
            else if (cmd == JCMD_CONTROLLER_READ && pif_channel_has_lengths(pif->channels[i], 1, 4)) {
                // Write synced controller input from cache (only when populated)
                if (s_CachedNumReceived > 0 && i < s_CachedNumReceived && pif->channels[i].rx_buf != NULL) {
                    uint8_t* rx = pif->channels[i].rx_buf;
                    rx[0] = (s_CachedSyncBuffer[i] >> 24) & 0xFF;
                    rx[1] = (s_CachedSyncBuffer[i] >> 16) & 0xFF;
                    rx[2] = (s_CachedSyncBuffer[i] >> 8) & 0xFF;
                    rx[3] = s_CachedSyncBuffer[i] & 0xFF;
                }
                else if (inPlayback && pif->channels[i].rx_buf != NULL) {
                    // Playback with no synced krec input yet: force neutral so the
                    // viewer's local controller (already written here by the input
                    // plugin) can never drive the replay.
                    uint8_t* rx = pif->channels[i].rx_buf;
                    rx[0] = rx[1] = rx[2] = rx[3] = 0;
                }
            }
            else if (cmd == JCMD_PAK_READ && pif_channel_has_lengths(pif->channels[i], 3, 33)) {
                // No controller pak present
                pif->channels[i].rx_buf[32] = 255;
            }
            else if (cmd == JCMD_PAK_WRITE && pif_channel_has_lengths(pif->channels[i], 35, 1)) {
                // No controller pak present
                pif->channels[i].rx_buf[0] = 255;
            }
        }
    }
#endif // NETPLAY
}

CORE_EXPORT void CoreStageSpectateKeyframe(const unsigned char* data, int len, int frame)
{
    // UI thread: stage a savestate for the spectator's emulation to restore on its
    // emulation thread before the first recorded input is consumed (see the PIF sync
    // callback). Stage BEFORE the spectate emulation starts so the load wins the race.
    std::lock_guard<std::mutex> lock(s_SpectateKeyframeMutex);
    if (data != nullptr && len > 0)
        s_SpectateKeyframeBuf.assign(data, data + len);
    else
        s_SpectateKeyframeBuf.clear();
    s_SpectateKeyframeFrame  = frame;
    s_SpectateKeyframeStaged = (data != nullptr && len > 0);
    s_SpectateKeyframeLoaded = false;
}

CORE_EXPORT bool CoreStartPlaybackSeek(int record, bool pauseOnArrival)
{
#ifdef RMGK_HAVE_P2P_TRANSPORT
    std::lock_guard<std::mutex> lock(s_PlaybackSeekMutex);
    const int played = n02::playbackGetCurrentFrame();
    if (!n02::isPlaybackActive() || record <= played)
    {
        return false;
    }

    if (s_PlaybackSeekTarget.load() < 0)
    {
        s_PlaybackSeekLimiter     = CoreIsSpeedLimiterEnabled();
        s_PlaybackSeekStartRecord = played;
        s_PlaybackSeekStartTime   = std::chrono::steady_clock::now();
        s_PlaybackSeekSkipped     = 0;
        s_PlaybackSeekRendered    = 0;
        // pacing stays on, it also runs the pause loop
        CoreSetFrameOutput(CoreFrameOutput_Pacing | CoreFrameOutput_Input);
        CoreSetSpeedLimiterState(false);
    }

    // RMGK_SEEK_RENDER=1 keeps rendering during seeks, to compare
    static const bool keepRendering = []()
    {
        const char* value = std::getenv("RMGK_SEEK_RENDER");
        return value != nullptr && value[0] == '1';
    }();
    if (!keepRendering && record - played > kPlaybackSeekRenderLead && !s_PlaybackSeekSkipping.load())
    {
        s_PlaybackSeekSkipping = CorePluginsSetGfxSkipRendering(true);
    }

    s_PlaybackSeekPause  = pauseOnArrival;
    s_PlaybackSeekTarget = record;
    return true;
#else
    (void)record;
    (void)pauseOnArrival;
    return false;
#endif
}

CORE_EXPORT void CoreStopPlaybackSeek(void)
{
#ifdef RMGK_HAVE_P2P_TRANSPORT
    finish_playback_seek(false);
#endif
}

CORE_EXPORT bool CoreIsPlaybackSeeking(void)
{
#ifdef RMGK_HAVE_P2P_TRANSPORT
    return s_PlaybackSeekTarget.load() >= 0;
#else
    return false;
#endif
}

CORE_EXPORT void CoreClearSpectateKeyframe(void)
{
    std::lock_guard<std::mutex> lock(s_SpectateKeyframeMutex);
    s_SpectateKeyframeBuf.clear();
    s_SpectateKeyframeFrame  = -1;
    s_SpectateKeyframeStaged = false;
    s_SpectateKeyframeLoaded = false;
    // Disarm the divergence probe so a partial window can't fire into a later session.
    s_SpectateProbeSeq        = -1;
    s_SpectateProbeFrameBase  = -1;
    s_SpectateInputProbeCount = -1;
}

//
// Internal Functions
//

void CoreEmulationStateLoaded(bool loaded)
{
    if (loaded)
    {
        // Savestate files don't have the cartridge's save memory in them. (A late
        // joiner's state does, and rmgk_gekko reports it.)
        rmgk::replay::OnStateLoaded(false);
    }

    if (!s_ReplayJoinStateLoading)
    {
        return;
    }
    s_ReplayJoinStateLoading = false;

    // The replay's inputs follow that state. Without it they would play a
    // different game, so end it here and let CoreStartEmulation say why.
    if (!loaded)
    {
        s_ReplayJoinStateFailed = true;
        CoreStopEmulation();
    }
}

//
// Local Functions
//

#ifdef RMGK_HAVE_P2P_TRANSPORT
// A late joiner's replay file starts from the state they joined from. It's
// staged as a live replay's keyframe is, so the PIF sync loads it at the
// first controller read and the file's first input plays right after it, as
// the joiner's did. Any other file clears what a live replay left staged.
// Returns false when the file's state is damaged; staged says whether one is.
static bool stage_replay_join_state(bool& staged)
{
    staged = false;
    const std::string payload = n02::playbackJoinState();
    if (payload.empty())
    {
        CoreClearSpectateKeyframe();
        return true;
    }

    // From the file, so bounded before anything is allocated for it.
    uint32_t stateSize = 0;
    std::vector<unsigned char> state;
    if (n02::krecJoinStateSize(payload, stateSize))
    {
        state.resize(stateSize);
        if (!CoreZlibInflateExact(payload.data() + 4, payload.size() - 4, state.data(), state.size()))
        {
            state.clear();
        }
    }
    if (state.empty())
    {
        CoreClearSpectateKeyframe();
        CoreSetError("This replay's game state is damaged, so it can't be played.");
        return false;
    }

    std::lock_guard<std::mutex> lock(s_SpectateKeyframeMutex);
    s_SpectateKeyframeBuf    = std::move(state);
    s_SpectateKeyframeFrame  = 0;
    s_SpectateKeyframeStaged = true;
    s_SpectateKeyframeLoaded = false;
    staged = true;
    return true;
}
#endif

static bool get_emulation_state(m64p_emu_state& state)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_CORE_STATE_QUERY, M64CORE_EMU_STATE, &state);
    if (ret != M64ERR_SUCCESS)
    {
        error = "get_emulation_state m64p::Core.DoCommand(M64CMD_CORE_STATE_QUERY) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

static void apply_coresettings_overlay(void)
{
    CoreSettingsSetValue(SettingsID::Core_RandomizeInterrupt, CoreSettingsGetBoolValue(SettingsID::CoreOverlay_RandomizeInterrupt));
    CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, CoreSettingsGetIntValue(SettingsID::CoreOverlay_CPU_Emulator));
    CoreSettingsSetValue(SettingsID::Core_DisableExtraMem, CoreSettingsGetBoolValue(SettingsID::CoreOverlay_DisableExtraMem));
    CoreSettingsSetValue(SettingsID::Core_EnableDebugger, CoreSettingsGetBoolValue(SettingsID::CoreOverlay_EnableDebugger));
    CoreSettingsSetValue(SettingsID::Core_CountPerOp, CoreSettingsGetIntValue(SettingsID::CoreOverlay_CountPerOp));
    CoreSettingsSetValue(SettingsID::Core_CountPerOpDenomPot, CoreSettingsGetIntValue(SettingsID::CoreOverlay_CountPerOpDenomPot));
    CoreSettingsSetValue(SettingsID::Core_SiDmaDuration, CoreSettingsGetIntValue(SettingsID::CoreOverlay_SiDmaDuration));
    CoreSettingsSetValue(SettingsID::Core_SaveFileNameFormat, CoreSettingsGetIntValue(SettingsID::CoreOverLay_SaveFileNameFormat));
    CoreSettingsSetValue(SettingsID::Core_GbCameraVideoCaptureBackend1, CoreSettingsGetStringValue(SettingsID::CoreOverlay_GbCameraVideoCaptureBackend1));
    // Reset DisableSaveFileLoading to default (false) - Kaillera will override this later if needed
    CoreSettingsSetValue(SettingsID::Core_DisableSaveFileLoading, false);
}

static void apply_game_coresettings_overlay(void)
{
    std::string section;
    CoreRomSettings romSettings;
    bool overrideCoreSettings;

    // when we fail to retrieve the rom settings, return
    if (!CoreGetCurrentDefaultRomSettings(romSettings))
    {
        return;
    }

    section = romSettings.MD5;

    // when we don't need to override the core settings, return
    overrideCoreSettings = CoreSettingsGetBoolValue(SettingsID::Game_OverrideCoreSettings, section);
    if (!overrideCoreSettings)
    {
        return;
    }

    // apply settings overlay
    CoreSettingsSetValue(SettingsID::Core_RandomizeInterrupt, CoreSettingsGetBoolValue(SettingsID::Game_RandomizeInterrupt, section));
    CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, CoreSettingsGetIntValue(SettingsID::Game_CPU_Emulator, section));
    CoreSettingsSetValue(SettingsID::Core_CountPerOpDenomPot, CoreSettingsGetIntValue(SettingsID::Game_CountPerOpDenomPot, section));
}

#ifdef NETPLAY
// Force deterministic settings for Kaillera netplay to prevent desync
// These settings MUST be identical across all clients
// Called AFTER overlays so user/game settings don't override these
static void apply_kaillera_deterministic_settings(void)
{
    // Disable RandomizeInterrupt - critical for deterministic emulation
    // When enabled, interrupt timing varies randomly which causes desync
    CoreSettingsSetValue(SettingsID::Core_RandomizeInterrupt, false);

    // Use dynamic recompiler for best performance
    // Value 0 = Pure Interpreter, 1 = Cached Interpreter, 2 = Dynamic Recompiler
    CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, 2);

    // Set consistent CountPerOp values for deterministic timing
    CoreSettingsSetValue(SettingsID::Core_CountPerOp, 0);
    CoreSettingsSetValue(SettingsID::Core_CountPerOpDenomPot, 0);

    // Set consistent SI DMA duration
    CoreSettingsSetValue(SettingsID::Core_SiDmaDuration, -1);

    // Force extra memory enabled (8MB expansion pak) for consistent memory layout
    // Different memory configurations between players causes desync
    CoreSettingsSetValue(SettingsID::Core_DisableExtraMem, false);

    // Disable save file loading so all players start with fresh/empty saves
    // This prevents desync from players having different in-game settings saved
    CoreSettingsSetValue(SettingsID::Core_DisableSaveFileLoading, true);
}
#endif

static void apply_pif_rom_settings(void)
{
    CoreRomHeader romHeader;
    std::string error;
    m64p_error ret;
    int cpuEmulator;
    bool usePifROM;

    // when we fail to retrieve the rom settings, return
    if (!CoreGetCurrentRomHeader(romHeader))
    {
        return;
    }

    // when we're using the dynarec, return
    cpuEmulator = CoreSettingsGetIntValue(SettingsID::Core_CPU_Emulator);
    if (cpuEmulator >= 2)
    {
        return;
    }

    usePifROM = CoreSettingsGetBoolValue(SettingsID::Core_PIF_Use);
    if (!usePifROM)
    {
        return;
    }

    const SettingsID settingsIds[] =
    {
        SettingsID::Core_PIF_NTSC,
        SettingsID::Core_PIF_PAL,
    };

    std::string rom = CoreSettingsGetStringValue(settingsIds[static_cast<int>(romHeader.SystemType)]);
    if (!std::filesystem::is_regular_file(rom))
    {
        return;
    }

    std::vector<char> buffer;
    if (!CoreReadFile(rom, buffer))
    {
        return;
    }

    ret = m64p::Core.DoCommand(M64CMD_PIF_OPEN, buffer.size(), buffer.data());
    if (ret != M64ERR_SUCCESS)
    {
        error = "open_pif_rom m64p::Core.DoCommand(M64CMD_PIF_OPEN) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }
}

//
// Exported Functions
//

CORE_EXPORT void CoreSetEmulationStartError(std::string error)
{
    s_EmulationStartError = error;
}

CORE_EXPORT bool CoreStartEmulation(std::filesystem::path n64rom, std::filesystem::path n64ddrom,
    std::string address, int port, int player)
{
    std::string error;
    m64p_error  m64p_ret = M64ERR_SUCCESS;
    bool        netplay_ret = false;
    CoreRomType type;
    bool        netplay = !address.empty();

#ifdef NETPLAY
    const bool syncedNetplay = netplay &&
        (address == "KAILLERA" || address.rfind("GEKKO|", 0) == 0 || address.rfind("LOBBY|", 0) == 0);
#else
    const bool syncedNetplay = false;
#endif

    if (!CoreOpenRom(n64rom))
    {
        return false;
    }

    if (!CoreApplyRomPluginSettings())
    {
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    // Synced play (netplay, replays, live replays) needs every machine on the
    // same emulated timing whatever graphics plugin it draws with. Done after
    // the ROM's own plugin choices, so it follows the plugin actually loaded.
    if (!CorePluginsApplyNetplayMode(syncedNetplay))
    {
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    if (!CoreArePluginsReady())
    {
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    if (!CoreAttachPlugins())
    {
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    // This PC's smooth camera setting (drawing only, never synced): on or
    // off for this ROM, decided before the match's game options patch it.
    CoreApplyCameraSmoothSetting(true);
    // and its Smash 64 volumes (what it plays only)
    CoreApplySmashVolumeSettings(true);

    if (netplay)
    { // netplay cheats
#ifdef RMGK_HAVE_P2P_TRANSPORT
        // A replay file plays with the cheats its match had: none in a file
        // without them. (A live replay's viewer got them from the manifest.)
        if (address == "KAILLERA" && CoreIsKailleraPlaybackMode() && !n02::playbackIsStream())
        {
            std::vector<CoreCheat> replayCheats;
            const std::string recordedCheats = n02::playbackCheats();
            if ((!recordedCheats.empty() && !CoreDeserializeReplayCheats(recordedCheats, replayCheats)) ||
                !CoreSetNetplayCheats(replayCheats))
            {
                CoreDetachPlugins();
                CoreApplyPluginSettings();
                CoreCloseRom();
                return false;
            }
        }
#endif
        if (!CoreApplyNetplayCheats())
        {
            CoreDetachPlugins();
            CoreApplyPluginSettings();
            CoreCloseRom();
            return false;
        }
    }
    else
    { // local cheats
        if (!CoreApplyCheats())
        {
            CoreDetachPlugins();
            CoreApplyPluginSettings();
            CoreCloseRom();
            return false;
        }
    }

    if (!CoreGetRomType(type))
    {
        CoreClearCheats();
        CoreDetachPlugins();
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    // set disk file in media loader when ROM is a cartridge
    if (type == CoreRomType::Cartridge)
    {
        CoreMediaLoaderSetDiskFile(n64ddrom);
    }

    // apply core settings overlay
    apply_coresettings_overlay();

    // apply game core settings overrides
    apply_game_coresettings_overlay();

    // the debugger needs an interpreter: while it's in use, offline games run
    // in the cached one instead of the recompiler
    if (!netplay && CoreDebugIsRequested() &&
        CoreSettingsGetIntValue(SettingsID::Core_CPU_Emulator) == 2)
    {
        CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, 1);
    }

    // apply pif rom settings
    apply_pif_rom_settings();

    const bool localRollbackEnabled = !netplay &&
        CoreSettingsGetBoolValue(SettingsID::Rollback_EnableLocalTesting);

#ifdef NETPLAY
    // Apply deterministic settings AFTER all overlays for synchronized netplay or
    // explicit local rollback testing.
    const bool syncedSession = localRollbackEnabled ||
        (netplay && (address == "KAILLERA" || address.rfind("GEKKO|", 0) == 0 || address.rfind("LOBBY|", 0) == 0));
    if (syncedSession)
    {
        apply_kaillera_deterministic_settings();
    }
    // Game options come only with a lobby match's manifest, or with the replay
    // of one: never offline, on a Kaillera server or in a direct session.
    const bool gameOptionsSession = netplay &&
        (address.rfind("LOBBY|", 0) == 0 || (address == "KAILLERA" && CoreIsKailleraPlaybackMode()));
#else
    const bool syncedSession = false;
    const bool gameOptionsSession = false;
#endif

    // set when a late joiner's replay file staged the state it starts from
    bool joinStateStaged = false;
#ifdef RMGK_HAVE_P2P_TRANSPORT
    // A replay file starts from the save its match did, with its game
    // options. (A live replay's viewer got both from the match's manifest.)
    if (address == "KAILLERA" && CoreIsKailleraPlaybackMode() && !n02::playbackIsStream())
    {
        CoreNetplaySaveData replaySave;
        CoreNetplayGameOptions replayOptions;
        CoreNetplayRomSettings replayRomSettings;
        CoreRomSettings replayRom;
        const std::string recorded = n02::playbackSaveData();
        const std::string recordedOptions = n02::playbackGameOptions();
        const std::string recordedRomSettings = n02::playbackRomSettings();
        const std::string recordedFixes = n02::playbackGameFixes();
        uint32_t replayFixes = 0;
        // The replay names its game options by id: this client's pack makes
        // their patches, for this ROM.
        // A late joiner's starts from the state they joined from, too.
        if ((!recorded.empty() && !CoreDeserializeNetplaySaveData(recorded, replaySave)) ||
            (!recordedFixes.empty() && !CoreDeserializeNetplayGameFixes(recordedFixes, replayFixes, true)) ||
            (!recordedOptions.empty() && !CoreDeserializeNetplayGameOptions(recordedOptions, replayOptions, true)) ||
            (!replayOptions.IsEmpty() && (!CoreGetCurrentRomSettings(replayRom) ||
                                          !CoreResolveNetplayGameOptions(replayRom.MD5, replayOptions, true))) ||
            (!recordedRomSettings.empty() && !CoreDeserializeNetplayRomSettings(recordedRomSettings, replayRomSettings)) ||
            !stage_replay_join_state(joinStateStaged))
        {
            CoreClearCheats();
            CoreDetachPlugins();
            CoreApplyPluginSettings();
            CoreCloseRom();
            return false;
        }
        CoreSetNetplaySaveData(replaySave);
        CoreSetNetplayGameOptions(replayOptions);
        // and its game fixes: none in a file from before them, or from a
        // match that was played without them
        CoreSetNetplayGameFixes(replayFixes);
        // A file that doesn't say which ROM settings its match ran on is from
        // a Kaillera server game or an older build, where each PC ran on its
        // own, so it replays on this PC's own as it always has.
        if (!recordedRomSettings.empty())
        {
            CoreSetNetplayRomSettings(replayRomSettings);
        }
        else if (n02::playbackKnowsRomSettings())
        {
            CoreSetNetplayRomSettings(std::nullopt);
        }
        else
        {
            CoreClearNetplayRomSettings();
        }
    }
#endif

    // A lobby match runs on its host's per-game settings (counter factor, SI
    // DMA duration, memory size, save type), or the ROM database's when the
    // host changed none, in place of the ones this PC applied on opening
    // the ROM. Before the save data, which goes by the save type.
    if (!CoreApplyNetplayRomSettings(gameOptionsSession))
    {
        CoreClearCheats();
        CoreDetachPlugins();
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    // A synced session keeps the game's saves in memory, starting from the
    // host's pick (blank without one), so no player's own save files are read
    // or changed. Offline play turns that off and uses the save files.
    if (!CoreApplyNetplaySaveData(syncedSession))
    {
        CoreClearCheats();
        CoreDetachPlugins();
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    // The session's own controllers and paks, the same on every PC, or the
    // input plugin's (always set, so none from an earlier start lingers).
    // Before the session starts: its rollback states make room for the
    // memory paks.
    std::optional<CoreNetplayControllers> sessionControllers;
    if (!session_controllers_for(address, player, localRollbackEnabled, sessionControllers))
    {
        CoreApplySessionControllers(std::nullopt);
        CoreClearCheats();
        CoreDetachPlugins();
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }
    if (!CoreApplySessionControllers(sessionControllers))
    {
        CoreAddCallbackMessage(CoreDebugMessageType::Warning, CoreGetError());
        CoreApplySessionControllers(std::nullopt);
    }

    // The match's game options patch the ROM now, before the first
    // instruction runs. The ROM was identified (MD5, settings, save names)
    // when it opened, so that's all done on the unpatched game, and the next
    // CoreOpenRom reads the file again, so the patches end with this session.
    if (!CoreApplyNetplayGameOptions(gameOptionsSession))
    {
        CoreApplySessionControllers(std::nullopt);
        CoreClearCheats();
        CoreDetachPlugins();
        CoreApplyPluginSettings();
        CoreCloseRom();
        return false;
    }

    // Then the game fixes: offline the ones this PC has on, in a lobby match
    // or its replay the ones that match was played with, else none.
    CoreApplyGameFixes(!netplay, gameOptionsSession);

#ifdef NETPLAY

    // Kaillera connection happens BEFORE emulation via kailleraSelectServerDialog
    // Just verify it's initialized if netplay was requested
    if (netplay)
    {
        // Check if address is "KAILLERA" marker (set by UI when using Kaillera)
        if (address == "KAILLERA")
        {
            if (!CoreHasInitKaillera())
            {
                CoreSetError("CoreStartEmulation: Kaillera not initialized");
                m64p_ret = M64ERR_SYSTEM_FAIL;
                netplay_ret = false;
            }
            else
            {
                // Store player number for input plugin to use
                CoreSetKailleraPlayerNumber(player);
                netplay_ret = true;
            }
        }
        else if (address.rfind("GEKKO|", 0) == 0)
        {
            std::string remoteAddress;
            int remotePort = 0;
            int frameDelay = 0;
            int predictionWindow = 7;
            if (!parse_gekko_address(address, remoteAddress, remotePort, frameDelay, predictionWindow))
            {
                CoreSetError("CoreStartEmulation: invalid GekkoNet session parameters");
                m64p_ret = M64ERR_INPUT_INVALID;
                netplay_ret = false;
            }
            else if (!rmgk_gekko::set_deterministic(true))
            {
                m64p_ret = M64ERR_SYSTEM_FAIL;
                netplay_ret = false;
            }
            else
            {
                CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, 2);
                netplay_ret = rmgk_gekko::start_p2p_session("rmgk-gekko",
                    2, static_cast<int>(sizeof(uint32_t)), player, static_cast<unsigned short>(port),
                    remoteAddress.c_str(), static_cast<unsigned short>(remotePort), frameDelay, predictionWindow);
                if (!netplay_ret)
                {
                    if (CoreGetError().empty())
                    {
                        CoreSetError("CoreStartEmulation: GekkoNet session initialization failed");
                    }
                    m64p_ret = M64ERR_SYSTEM_FAIL;
                }
            }
        }
        else if (address.rfind("LOBBY|", 0) == 0)
        {
            int frameDelay = 0;
            int predictionWindow = 4;
            std::vector<LobbyRemotePeer> remotes;
            int seats = 0;
            int joinEpoch = -1;
            uint64_t matchId = 0;
            std::vector<LobbyLocalSeat> extraLocals;
            if (!parse_lobby_address(address, frameDelay, predictionWindow, remotes, seats, joinEpoch, extraLocals, matchId))
            {
                CoreSetError("CoreStartEmulation: invalid Lobby session parameters");
                m64p_ret = M64ERR_INPUT_INVALID;
                netplay_ret = false;
            }
            else if (!rmgk_gekko::set_deterministic(true))
            {
                m64p_ret = M64ERR_SYSTEM_FAIL;
                netplay_ret = false;
            }
            else
            {
                CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, 2);
                const int totalSeats = lobby_total_seats(player, seats, remotes, extraLocals);
                netplay_ret = rmgk_gekko::start_lobby_session("rmgk-gekko",
                    totalSeats, static_cast<int>(sizeof(uint32_t)),
                    player, static_cast<unsigned short>(port),
                    remotes.data(), static_cast<int>(remotes.size()),
                    frameDelay, predictionWindow, joinEpoch, extraLocals, matchId);
                if (!netplay_ret)
                {
                    if (CoreGetError().empty())
                    {
                        CoreSetError("CoreStartEmulation: GekkoNet session initialization failed");
                    }
                    m64p_ret = M64ERR_SYSTEM_FAIL;
                }
            }
        }
        else
        {
            // Legacy netplay (Mupen64Plus built-in)
            netplay_ret = CoreInitNetplay(address, port, player);
            if (!netplay_ret)
            {
                m64p_ret = M64ERR_SYSTEM_FAIL;
            }
        }
    }
#endif // NETPLAY

    bool rollbackExecute = false;
    if (localRollbackEnabled)
    {
        if (!rmgk_gekko::set_deterministic(true))
        {
            m64p_ret = M64ERR_SYSTEM_FAIL;
        }
        else
        {
            CoreSettingsSetValue(SettingsID::Core_CPU_Emulator, 2);
            netplay_ret = rmgk_gekko::start_local_session("rmgk-gekko-local",
                4, static_cast<int>(sizeof(uint32_t)), 0);
            rollbackExecute = netplay_ret;
            if (!netplay_ret)
            {
                if (CoreGetError().empty())
                {
                    CoreSetError("CoreStartEmulation: local GekkoNet session initialization failed");
                }
                m64p_ret = M64ERR_SYSTEM_FAIL;
            }
        }
    }
#ifdef NETPLAY
    else
    {
        rollbackExecute = address.rfind("GEKKO|", 0) == 0 || address.rfind("LOBBY|", 0) == 0;
    }
#endif

    // only start emulation when initializing netplay/local rollback
    // is successful or if there's legacy netplay requested
    if ((!netplay && (!localRollbackEnabled || rollbackExecute)) || (netplay && netplay_ret))
    {
        // Register frame callback for frame counter (used by Kaillera)
        s_CurrentFrame = 0;
        m64p::Core.DoCommand(M64CMD_SET_FRAME_CALLBACK, 0, (void*)FrameCallback);

#ifdef NETPLAY
        // Reset Kaillera sync state to prevent stale cache from previous sessions
        s_LastSyncFrame = -1;
        s_SyncedThisFrame = false;
        s_CachedNumReceived = 0;
        for (int i = 0; i < MAX_PLAYERS; i++) {
            s_CachedSyncBuffer[i] = 0;
        }
#endif

#if defined(SCRIPTING_ENABLED) || defined(NETPLAY)
        // Set at every start, so a game never keeps the one before's.
        bool lobbyMatchPlayback = false;
#ifdef RMGK_HAVE_P2P_TRANSPORT
        lobbyMatchPlayback = address == "KAILLERA" && CoreIsKailleraPlaybackMode() &&
            (n02::playbackIsStream() || n02::playbackKnowsRomSettings());
#endif
#ifdef NETPLAY
        s_LobbyMatchPlayback = lobbyMatchPlayback;
#endif

        // Register PIF sync callback for scripting input capture and/or Kaillera netplay.
        // Get function pointer dynamically since mupen64plus is loaded at runtime.
        typedef void (*set_pif_sync_callback_t)(pif_sync_callback_t);
        void* coreHandle = m64p::Core.GetHandle();
        if (coreHandle)
        {
#ifdef _WIN32
            set_pif_sync_callback_t set_callback =
                (set_pif_sync_callback_t)GetProcAddress((HMODULE)coreHandle, "set_pif_sync_callback");
#else
            set_pif_sync_callback_t set_callback =
                (set_pif_sync_callback_t)dlsym(coreHandle, "set_pif_sync_callback");
#endif
            if (set_callback)
            {
#ifdef NETPLAY
                if (address == "KAILLERA")
                    set_callback(KailleraPifSyncCallback);
                else
#endif
#ifdef SCRIPTING_ENABLED
                    set_callback(ScriptingPifCallback);
#else
                    set_callback(nullptr);
#endif
            }

            // A recording being played back drives its players' controllers
            // through that callback, so a raw input plugin (e.g. raphnet) isn't
            // polled for them: it would cap jumps at the adapter's polling rate.
            typedef void (*set_pif_sync_replay_players_t)(int);
#ifdef _WIN32
            set_pif_sync_replay_players_t set_replay_players =
                (set_pif_sync_replay_players_t)GetProcAddress((HMODULE)coreHandle, "set_pif_sync_replay_players");
#else
            set_pif_sync_replay_players_t set_replay_players =
                (set_pif_sync_replay_players_t)dlsym(coreHandle, "set_pif_sync_replay_players");
#endif
            if (set_replay_players)
            {
                set_replay_players(address == "KAILLERA" && CoreIsKailleraPlaybackMode() ?
                    CoreGetKailleraNumPlayers() : 0);
            }

            // A lobby match answered the ports without a player as empty.
            // Controllers this PC has there mustn't join its replay.
            typedef void (*set_pif_sync_first_absent_port_t)(int);
#ifdef _WIN32
            set_pif_sync_first_absent_port_t set_first_absent_port =
                (set_pif_sync_first_absent_port_t)GetProcAddress((HMODULE)coreHandle, "set_pif_sync_first_absent_port");
#else
            set_pif_sync_first_absent_port_t set_first_absent_port =
                (set_pif_sync_first_absent_port_t)dlsym(coreHandle, "set_pif_sync_first_absent_port");
#endif
            if (set_first_absent_port)
            {
                set_first_absent_port(lobbyMatchPlayback ? CoreGetKailleraNumPlayers() : 0);
            }

            typedef void (*set_rollback_match_timing_t)(int);
#ifdef _WIN32
            set_rollback_match_timing_t set_match_timing =
                (set_rollback_match_timing_t)GetProcAddress((HMODULE)coreHandle, "set_rollback_match_timing");
#else
            set_rollback_match_timing_t set_match_timing =
                (set_rollback_match_timing_t)dlsym(coreHandle, "set_rollback_match_timing");
#endif
            if (set_match_timing)
            {
                set_match_timing(lobbyMatchPlayback ? 1 : 0);
            }
        }

#ifdef SCRIPTING_ENABLED
        // Register per-instruction PC callback for scripting
        typedef m64p_error (*set_pc_callback_t)(void (*)(void *, uint32_t), void *);
        set_pc_callback_t SetPCCallback = nullptr;
        if (coreHandle)
        {
#ifdef _WIN32
            SetPCCallback = (set_pc_callback_t)GetProcAddress((HMODULE)coreHandle, "SetPCCallback");
#else
            SetPCCallback = (set_pc_callback_t)dlsym(coreHandle, "SetPCCallback");
#endif
            if (SetPCCallback)
            {
                SetPCCallback(ScriptingPCCallback, nullptr);
            }
        }
#endif
#endif

        CoreRollbackSetVerboseStats(CoreSettingsGetBoolValue(SettingsID::Rollback_VerboseStats));
        setRollbackLoggingEnvironment();

#ifdef NETPLAY
        s_PlaybackSpeedRestore = (address == "KAILLERA" && CoreIsKailleraPlaybackMode()) ? CoreGetSpeedFactor() : -1;
#endif

        // A failed execute must not report an error an earlier settings
        // lookup left behind.
        CoreSetError("");
        s_EmulationStartError.clear();
        s_ReplayJoinStateLoading = false;
        s_ReplayJoinStateFailed = false;
        // Spectating a live match and playing back a .krec both run through the
        // Kaillera playback mode; neither records, just like krec recording.
#ifdef NETPLAY
        const bool viewingRecording = address == "KAILLERA" && CoreIsKailleraPlaybackMode();
#else
        const bool viewingRecording = false;
#endif
        // Netplay rooms have their own toggle; everything else follows the
        // offline setting.
        const bool replayWanted = syncedNetplay
            ? s_ReplayRecordingForSession.load()
            : CoreSettingsGetBoolValue(SettingsID::Replay_RecordOfflineMatches);
        bool recordReplay = rmgk::replay::ShouldRecordSession(
            CoreSettingsGetBoolValue(SettingsID::Replay_MatchRecordingEnabled), replayWanted, viewingRecording);
        std::filesystem::path replayDirectory;
        if (recordReplay)
        {
            // Absolute, so the background writer never depends on the working directory.
            std::error_code replayDirError;
            replayDirectory = std::filesystem::absolute(CoreGetDefaultReplayDirectory(), replayDirError);
            if (!replayDirError)
            {
                std::filesystem::create_directories(replayDirectory, replayDirError);
            }
            if (replayDirError)
            {
                CoreAddCallbackMessage(CoreDebugMessageType::Warning,
                    "Replay: cannot use the replay folder, recording is off for this session: " +
                    replayDirError.message());
                recordReplay = false;
                replayDirectory.clear();
            }
        }
        // Only synced Kaillera and online rollback sessions carry player names.
        const bool replayNetplaySession = syncedNetplay;
        rmgk::replay::SessionRomPatches replayRomPatches;
        for (const CoreAppliedGameFix& fix : CoreGetAppliedGameFixes())
        {
            replayRomPatches.gameFixes.push_back({fix.Id, fix.Hash});
        }
        if (gameOptionsSession)
        {
            for (const CoreNetplayGameOption& option : CoreGetNetplayGameOptions().Options)
            {
                replayRomPatches.options.push_back({option.Id, option.Param, option.Hash});
            }
        }
        rmgk::replay::OnEmulationStart(recordReplay, std::move(replayDirectory), replayNetplaySession,
            std::move(replayRomPatches));

        // never in netplay: a halted or slowed game would break the session
        CoreDebugOnEmulationStarting(!netplay && !localRollbackEnabled);

        if (rollbackExecute)
        {
            m64p_ret = rmgk_gekko::execute() ? M64ERR_SUCCESS : M64ERR_SYSTEM_FAIL;
        }
        else
        {
            m64p_ret = m64p::Core.DoCommand(M64CMD_EXECUTE, 0, nullptr);
        }
#ifdef NETPLAY
        rmgk_gekko::fblock_offline_end();
#endif
        if (m64p_ret != M64ERR_SUCCESS)
        {
            error = rollbackExecute ?
                "CoreStartEmulation rollback execute Failed: " :
                "CoreStartEmulation m64p::Core.DoCommand(M64CMD_EXECUTE) Failed: ";
            if (!s_EmulationStartError.empty())
            {
                error += s_EmulationStartError;
            }
            else if (!CoreGetError().empty())
            {
                error += CoreGetError();
            }
            else
            {
                error += m64p::Core.ErrorMessage(m64p_ret);
            }

            // A plugin fatal error at startup is almost always the video plugin
            // failing to initialize — most often an OpenGL version / driver
            // problem (the raw message is opaque). Point the user at the cause.
            if (error.find("plugin function returned a fatal error") != std::string::npos)
            {
                error += "  This usually means the graphics plugin couldn't start — "
                         "often an outdated or unsupported graphics driver (GLideN64 needs "
                         "OpenGL 3.3+). Update your GPU driver, or pick a different video "
                         "plugin in Settings.";
            }
        }
        else if (s_ReplayJoinStateFailed)
        {
            // the core was stopped, which it doesn't count as a failure
            m64p_ret = M64ERR_SYSTEM_FAIL;
            error = "Couldn't load the game state this replay starts from. "
                    "Your ROM or RMG-K version is probably different from the players'.";
        }
    }

    // a seek cut short by the end of emulation still restores normal output
    CoreStopPlaybackSeek();
    s_PlaybackSpeedRestore = -1;

    // a late joiner's replay restages its state each time it starts
    if (joinStateStaged)
    {
        CoreClearSpectateKeyframe();
    }

    if (!netplay && rollbackExecute)
    {
        rmgk_gekko::close_session();
    }

#ifdef NETPLAY
    if (netplay && (address.rfind("GEKKO|", 0) == 0 || address.rfind("LOBBY|", 0) == 0))
    {
        // also what a failed start left open
        rmgk_gekko::close_session();
    }
    else if (netplay && netplay_ret)
    {
        // Check if we used Kaillera or legacy netplay
        if (address == "KAILLERA")
        {
            // Don't shutdown Kaillera here - keep connection alive for restart
            // Kaillera will be shutdown when user leaves the server dialog
        }
        else
        {
            CoreShutdownNetplay();
        }
    }
#endif // NETPLAY

    CoreDebugOnEmulationStopped();
    rmgk::replay::OnEmulationStop();
    // the run took its controllers (or never started): none for the next
    CoreApplySessionControllers(std::nullopt);

    CoreClearCheats();
    CoreDetachPlugins();
    CoreCloseRom();

    // restore plugin settings
    CoreApplyPluginSettings();

    // reset media loader state
    CoreResetMediaLoader();

    if (!netplay || netplay_ret)
    {
        // we need to set the emulation error last,
        // to prevent the other functions from
        // overriding the emulation error
        CoreSetError(error);
    }

    return m64p_ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreStopEmulation(void)
{
    std::string error;
    m64p_error ret;

#ifdef NETPLAY
    rmgk_gekko::request_stop();
#endif

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    // a game halted by the debugger has to run to be able to stop
    CoreDebugOnEmulationStopping();

    // the speed can only be set while the core runs
    const int playbackSpeed = s_PlaybackSpeedRestore.exchange(-1);
    if (playbackSpeed > 0 && (CoreIsEmulationRunning() || CoreIsEmulationPaused()) &&
        CoreGetSpeedFactor() != playbackSpeed)
    {
        CoreSetSpeedFactor(playbackSpeed);
    }

    ret = m64p::Core.DoCommand(M64CMD_STOP, 0, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreStopEmulation m64p::Core.DoCommand(M64CMD_STOP) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
        return false;
    }

#ifdef NETPLAY
    // Clear Kaillera player number when stopping
    CoreSetKailleraPlayerNumber(0);
#endif

    if (CoreGetScriptingHooks().onEmulationStop)
        CoreGetScriptingHooks().onEmulationStop();

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CorePauseEmulation(void)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    if (CoreIsSynchronizedNetplayActive())
    {
        return false;
    }

    if (!CoreIsEmulationRunning())
    {
        error = "CorePauseEmulation Failed: ";
        error += "cannot pause emulation when emulation isn't running!";
        CoreSetError(error);
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_PAUSE, 0, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CorePauseEmulation m64p::Core.DoCommand(M64CMD_PAUSE) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    if (ret == M64ERR_SUCCESS && CoreGetScriptingHooks().onEmulationPause)
        CoreGetScriptingHooks().onEmulationPause();

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreResumeEmulation(void)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    if (CoreIsSynchronizedNetplayActive())
    {
        return false;
    }

    if (!CoreIsEmulationPaused())
    {
        error = "CoreIsEmulationPaused Failed: ";
        error += "cannot resume emulation when emulation isn't paused!";
        CoreSetError(error);
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_RESUME, 0, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreResumeEmulation m64p::Core.DoCommand(M64CMD_RESUME) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    if (ret == M64ERR_SUCCESS && CoreGetScriptingHooks().onEmulationResume)
        CoreGetScriptingHooks().onEmulationResume();

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreAdvanceFrame(void)
{
    return CoreAdvanceFrames(1);
}

CORE_EXPORT bool CoreAdvanceFrames(int frames)
{
    return CoreRunFrames(frames, CoreFrameOutput_All);
}

CORE_EXPORT bool CoreRunFrames(int frames, int flags)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    if (CoreIsSynchronizedNetplayActive())
    {
        return false;
    }

    if (!CoreIsEmulationRunning() && !CoreIsEmulationPaused())
    {
        return false;
    }

    if (frames < 1)
    {
        frames = 1;
    }

    ret = m64p::Core.DoCommand(M64CMD_RUN_FRAMES, frames, &flags);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreRunFrames DoCommand(M64CMD_RUN_FRAMES) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreSetFrameOutput(int flags)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_FRAME_OUTPUT_SET, flags, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSetFrameOutput DoCommand(M64CMD_FRAME_OUTPUT_SET) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreResetEmulation(bool hard)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    // every path ends here, controller hotkeys included: a reset on one
    // player's machine desyncs the match
    if (CoreIsSynchronizedNetplayActive())
    {
        CoreSetError("CoreResetEmulation Failed: cannot reset emulation during netplay!");
        return false;
    }

    if (CoreIsEmulationPaused())
    {
        error = "CoreResetEmulation Failed: ";
        error += "cannot reset emulation when paused!";
        CoreSetError(error);
        return false;
    }

    if (!CoreIsEmulationRunning())
    {
        error = "CoreResetEmulation Failed: ";
        error += "cannot reset emulation when emulation isn't running!";
        CoreSetError(error);
        return false;
    }

    CoreSmashVolumesReset();

    ret = m64p::Core.DoCommand(M64CMD_RESET, hard, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreResetEmulation m64p::Core.DoCommand(M64CMD_RESET) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreIsEmulationRunning(void)
{
    m64p_emu_state state = M64EMU_STOPPED;
    return get_emulation_state(state) && state == M64EMU_RUNNING;
}

CORE_EXPORT bool CoreIsEmulationPaused(void)
{
    m64p_emu_state state = M64EMU_STOPPED;
    return get_emulation_state(state) && state == M64EMU_PAUSED;
}

CORE_EXPORT bool CoreIsSynchronizedNetplayActive(void)
{
    if (CoreHasInitNetplay())
    {
        return true;
    }

    if (CoreHasInitKaillera() && !CoreIsKailleraPlaybackMode())
    {
        return true;
    }

#ifdef NETPLAY
    if (rmgk_gekko::is_netplay_session_active())
    {
        return true;
    }
#endif

    return false;
}

CORE_EXPORT int CoreGetCurrentFrameCount(void)
{
    // Return frame counter updated via frame callback
    return s_CurrentFrame;
}

CORE_EXPORT bool CoreGetControllerState(int port, bool& connected, bool& valid, uint8_t (&rx)[4])
{
    if (port < 0 || port >= PIF_CONTROLLER_CHANNELS_COUNT)
        return false;
    const PifControllerSnapshot& snap = s_ControllerSnapshot[port];
    connected = snap.connected;
    valid     = snap.valid;
    if (snap.valid) {
        rx[0] = snap.data[0];
        rx[1] = snap.data[1];
        rx[2] = snap.data[2];
        rx[3] = snap.data[3];
    }
    return true;
}

CORE_EXPORT bool CoreAreOnPCHooksSupported(void)
{
    // on_pc hooks only work with interpreter modes (0=pure, 1=cached)
    // JIT/dynarec (2+) doesn't support per-instruction callbacks
    int cpuEmulator = CoreSettingsGetIntValue(SettingsID::Core_CPU_Emulator);
    return cpuEmulator < 2;
}

CORE_EXPORT void CoreSetReplayRecordingForSession(bool enabled)
{
    s_ReplayRecordingForSession.store(enabled);
}
