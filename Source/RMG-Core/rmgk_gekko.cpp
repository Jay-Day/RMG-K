/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
// winsock2.h must precede any windows.h (pulled in by later headers), or the
// legacy winsock.h it would otherwise drag in conflicts with these APIs.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <cerrno>
#include <unistd.h>
#endif

#define CORE_INTERNAL
#include "rmgk_gekko.hpp"
#include "m64p/Api.hpp"
#include "rmgk_gekko_limits.hpp"

#include "Callback.hpp"
#include "Directories.hpp"
#include "Error.hpp"
#include "GameOptions.hpp"
#include "Library.hpp"
#include "NetplayControllers.hpp"
#include "NetplaySave.hpp"
#include "Plugins.hpp"
#include "Replay/ReplaySession.hpp"
#include "Settings.hpp"
#include "rmgk_logwriter.hpp"
#include "rmgk_matchreport.hpp"
#include "rmgk_statelog.hpp"
#ifdef NETPLAY
#include "LobbyIce.hpp"
#include "LobbyButtonHints.hpp"
#endif

#include "LobbyInputActivity.hpp"
#include "PreciseWait.hpp"

#ifdef RMGK_HAVE_GEKKONET
#include <gekkonet.h>
#ifdef RMGK_HAVE_P2P_TRANSPORT
#include "core/p2p_core.h"
#endif
#endif

// Recording hooks live in n02. The rollback flow needs to append per-frame
// synced inputs to the open .krec because it bypasses n02's normal frame loop.
#ifdef RMGK_HAVE_P2P_TRANSPORT
#include "n02_client.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{
// GekkoNet's state buffers, one per state it keeps (prediction window + 2, and
// one for run-ahead). A state at most: RDRAM (8 MiB), the rest of the machine
// (~16 KiB), SRAM (32 KiB), EEPROM (2 KiB) and FlashRAM (128 KiB), about
// 8.2 MiB; a delta state (see CoreRollbackStartDeltaSaves) is that without
// RDRAM. Both grow by the extra RAM the match's game options use, if any. A
// state that doesn't fit fails its save, which ends the session.
constexpr unsigned int kGekkoFullStateCapacity = 9u * 1024u * 1024u;
constexpr unsigned int kGekkoDeltaStateCapacity = 256u * 1024u;
// kGekkoMaxPredictionWindow is declared in rmgk_gekko_limits.hpp so rollback
// replay checkpointing can statically verify its ring covers the full window.
constexpr int kGekkoMaxLoggedFrames = 600;
constexpr int kGekkoWaitSleepUs = 100;
// Lobby matches leave player drops to the lobby (MATCH_PEER_LEFT). GekkoNet's
// own silence timeout is only a fallback for a peer the lobby can't see go
// away (e.g. its network dies while the lobby connection lingers). It is long
// enough that a client stall (shader reload, alt-tab) never reaches it, since
// each peer applies it on its own and a stall near the limit splits the match.
constexpr unsigned int kGekkoLobbyPeerTimeoutMs = 30000;
// Lightweight stall diagnostics: don't treat a wait as a stall until it exceeds a
// normal sub-frame hitch (~a frame), then snapshot per-peer stats at a coarse
// wall-clock cadence. This keeps a multi-second freeze down to a handful of log
// lines instead of the verbose per-frame firehose.
constexpr long long kGekkoStallReportThresholdMs = 20;
constexpr long long kGekkoStallSnapshotIntervalMs = 250;

// ---------------------------------------------------------------------------
// Frame-pacing / time-sync tuning. Two selectable models share the per-frame
// lerp + CoreRollbackSetTimesyncScale tail in apply_gekko_frame_pacing(); the
// active one is chosen per session by g_GekkoPacingMode (the Rollback_PacingMode
// setting, or the RMGK_GEKKO_PACING_MODE env override). See GekkoPacingMode.
// ---------------------------------------------------------------------------

// Symmetric ("aggressive") model — the default. Recomputes every frame and
// pulls a drifting client back hard from either side: a single signed
// strength*delay-balanced-error correction clamped to a wide scale window.
// Reacts fast, at the cost of nudging the ahead player's framerate a touch more
// visibly.
constexpr float  kGekkoSymTimesyncDeadzone       = 0.20f;
constexpr double kGekkoSymTimesyncStrength       = 0.015;
constexpr double kGekkoSymTimesyncMinScale       = 0.97;
constexpr double kGekkoSymTimesyncMaxScale       = 1.03;
constexpr double kGekkoSymTimesyncLerp           = 0.35;
// Recompute timesync every frame so clients that drift ahead are pulled back
// immediately instead of waiting on a coarse lockstep interval.
constexpr int    kGekkoSymTimesyncIntervalFrames = 1;

// Asymmetric (Slippi-style) model (see project-slippi Ishiiruka,
// EXI_DeviceSlippi.cpp shouldAdvanceOnlineFrame). The behind player speeds up
// at twice the authority the ahead player slows down, and the deadzone is
// biased so each client happily sits slightly ahead. This keeps the ahead
// player close to full speed while still shrinking its speculative window, so
// it sees fewer rollback "teleports" of the remote character.
//
// Slippi works in microseconds of clock offset; gekko_frames_ahead() gives us a
// signed delay-balanced error (+ve = local ahead of its delay-derived target),
// so the windows/deadzones below are the frame-unit equivalents of Slippi's
// 8000us / -250us deadzone and 3-frame ramp.
constexpr float  kGekkoAsymTimesyncAheadDeadzone  = 0.48f;  // tolerate being ahead by ~half a frame
constexpr float  kGekkoAsymTimesyncBehindDeadzone = 0.015f; // but correct almost immediately when behind
constexpr double kGekkoAsymTimesyncSpeedUpWindow  = 3.0;    // frames behind to reach full speed-up
constexpr double kGekkoAsymTimesyncSlowDownWindow = 3.0;    // frames ahead to reach full slow-down
constexpr double kGekkoAsymTimesyncMaxSpeedUp     = 0.01;   // behind: up to +1.0% (scale -> 1.01)
constexpr double kGekkoAsymTimesyncMaxSlowDown    = 0.005;  // ahead:  up to -0.5% (scale -> 0.995)
constexpr double kGekkoAsymTimesyncLerp           = 0.15;
// Sample gekko_frames_ahead() this often when recomputing the target emulation
// speed in the asymmetric model. Mirrors Slippi's SLIPPI_ONLINE_LOCKSTEP_INTERVAL
// (30 frames @ 60Hz = once per ~500ms) — single-frame jitter spikes no longer
// kick the speed scale around; the lerp keeps speed_scale converging toward the
// cached target on every frame in between.
constexpr int    kGekkoAsymTimesyncIntervalFrames = 30;
// Catch-up frames (Slippi's shouldAdvanceOnlineFrame): the speed-up above needs
// seconds to close a gap left by a stutter, so a player further behind than the
// threshold also runs up to kGekkoCatchUpMaxFrames frames without waiting for
// their present deadline, one every kGekkoCatchUpSpacingFrames.
constexpr double kGekkoCatchUpThresholdFrames = 1.6;
constexpr int    kGekkoCatchUpMaxFrames = 3;
constexpr int    kGekkoCatchUpSpacingFrames = 5;
// None this early in a session: its peers are still settling in.
constexpr int    kGekkoCatchUpStartFrames = 120;
constexpr size_t kGekkoClientReplayFrames = 600;
// Lowering the delay discards one frame of local input per step, so a step
// waits for a frame whose input repeats the previous one. Held buttons make
// that near-immediate; if the input changes on every frame for this long (a
// stick in constant motion), step anyway. The discarded input then only loses
// a change that lasted a single frame.
constexpr int    kGekkoDelayStepMaxWaitFrames = 30;

#ifdef RMGK_HAVE_GEKKONET
enum class ClientInputReplayMode
{
    Off,
    Recording,
    Playing
};

// Rollback time-sync model. Smooth (asymmetric) is the only supported model;
// symmetric survives solely behind the RMGK_GEKKO_PACING_MODE dev override.
// Cached per session in reset_gekko_log() so apply_gekko_frame_pacing() —
// which runs every frame — never hits the environment on the hot path.
enum class GekkoPacingMode
{
    Symmetric  = 0, // aggressive per-frame correction (dev override only)
    Asymmetric = 1, // Slippi-style biased correction (the default)
};

struct PendingGekkoSave
{
    int frame = 0;
    bool stateOptional = false;
    unsigned int* checksum = nullptr;
    unsigned int* stateLen = nullptr;
    unsigned char* state = nullptr;
};

GekkoSession* g_GekkoSession = nullptr;
// Number of N64 controller ports this session drives — the highest occupied
// seat, NOT the player count. Seats may be sparse (players in P1 and P3 with P2
// empty), so this is >= g_GekkoActors.
int g_GekkoPlayers = 0;
// Number of GekkoNet actors, which is the actual player count. GekkoNet hands
// back handles in gekko_add_actor call order, so with sparse seats the handles
// are dense (0..g_GekkoActors-1) while g_GekkoPlayerHandles stays seat-indexed
// with -1 in the holes. Only the two places that talk to GekkoNet's own arrays
// — the per-frame input blob and the handle bounds check — use this; everything
// else is per-port and wants g_GekkoPlayers.
int g_GekkoActors = 0;
int g_GekkoInputSize = 0;
int g_GekkoLocalPlayer = 0;
int g_GekkoLocalHandle = -1;
int g_GekkoRemoteHandle = -1;
// A lobby match. The host may be alone in it until someone is added, so this
// can't be told from the remote handle.
bool g_GekkoLobbySession = false;
std::vector<int> g_GekkoPlayerHandles;
std::vector<int> g_GekkoLocalHandles;
// A lobby match with several players on this PC: for each seat, the controller
// of this PC that plays it, or -1 for a seat that isn't ours. Empty otherwise,
// when g_GekkoLocalPlayer alone plays on the first controller.
std::vector<int> g_GekkoSeatControllers;
// Whether only the seats with a player have a controller plugged in
// (CoreNetplayControllers::PluggedPorts). The others' input is then
// CoreNetplayPortUnplugged, in the latched input and the replay, else 0.
bool g_GekkoUnplugsPorts = false;
std::vector<unsigned char> g_GekkoLatchedInput;
bool g_GekkoHasLatchedInput = false;
// Frame number / flags associated with the most recent latch_gekko_input
// call. Used by synchronize_input to push the right key into the recording
// buffer once a PIF controller-read actually consumes the latched input.
int g_GekkoLatchedFrame = -1;
bool g_GekkoLatchedRunningAhead = false;
// Per-frame input buffer for rollback-aware krec recording. Pushed by
// synchronize_input (i.e. only when the game actually polled the controller
// that frame) and held until each frame ages past the rollback window, so
// rolling-back re-sims can overwrite the initial speculative entry with the
// corrected input before it gets committed to the .krec file.
std::map<int, std::vector<unsigned char>> g_GekkoFrameInputBuffer;
int g_GekkoMaxObservedFrame = -1;
int g_GekkoLastRecordedFrame = -1; // last frame of this session written to the replay
// The frames an earlier session of this match ended with that didn't read the
// controllers, for a port swap's record in the replay.
int g_GekkoFramesSinceInput = 0;
constexpr int kGekkoRecordingRollbackHorizon = 32;
std::atomic_bool g_GekkoExecuting{false};
std::atomic_bool g_GekkoStopRequested{false};
std::vector<PendingGekkoSave> g_GekkoPendingSaves;
// The last frames as they ran: their input and the storage their state went to (redraw_frames).
struct RanGekkoFrame
{
    int frame = -1;
    std::vector<unsigned char> input;
    PendingGekkoSave save;
};
std::array<RanGekkoFrame, 32> g_GekkoRanFrames;
int g_GekkoLastLoadFrame = -1;
int g_GekkoShownFrame = -1;
// This session's saves: delta states or full ones, and GekkoNet's buffer size
// for them (configure_gekko_state_storage).
bool g_GekkoDeltaSaves = false;
unsigned int g_GekkoStateCapacity = kGekkoFullStateCapacity;

// Slots (1-indexed) queued by request_disconnect_player() on another thread,
// drained on the emulation thread before each frame's update_session. Guarded
// by its own mutex so the lobby/UI thread can push without touching the
// GekkoNet session (which is single-threaded on the emulation thread).
std::mutex g_GekkoDisconnectMutex;
std::vector<int> g_GekkoPendingDisconnectSlots;
// Lobby identities queued by request_disconnect_peer(), under the same mutex.
std::vector<std::uint64_t> g_GekkoPendingDisconnectPeers;
// For each seat of a lobby session, the lobby identity of the remote PC that
// plays it (0: ours, empty, or a session without identities). Emulation
// thread only.
std::vector<std::uint64_t> g_GekkoSeatPeers;
// PCs dropped since the last cut was armed. A drop the lobby reports while the
// players hold at a cut may come after this PC released it with that player
// still in the new session, so the new session drops them again. Emulation
// thread only.
std::vector<std::uint64_t> g_GekkoCutDepartedPeers;

// Late join (see rmgk_gekko::arm_admit_cut). The UI thread arms, releases or
// cancels a cut under g_GekkoAdmitMutex; the emulation thread acts on it at
// the start of a frame.
enum class AdmitCutPhase
{
    None,
    Requested, // armed by the UI, not yet seen by the emulation thread
    Armed,     // advance limit set, playing toward the cut
    Reached,
    Passed,
};
std::mutex g_GekkoAdmitMutex;
AdmitCutPhase g_GekkoAdmitPhase = AdmitCutPhase::None;
int g_GekkoAdmitFrame = -1;
bool g_GekkoAdmitCaptureState = false;
bool g_GekkoAdmitRelease = false;
bool g_GekkoAdmitCancel = false;
std::vector<LobbyRemotePeer> g_GekkoAdmitRemotes;
int g_GekkoAdmitEpoch = 0;
// A port swap's seats for this PC in the new session (see release_admit_cut).
bool g_GekkoAdmitHasLayout = false;
LobbySeatLayout g_GekkoAdmitLayout;
std::vector<unsigned char> g_GekkoAdmitState;
std::atomic_int g_GekkoCurrentFrame{-1};
std::atomic_int g_GekkoSessionEpoch{-1};

// A late joiner's emulation runs one frame from power-on, so the recompiler
// is running, then holds at the next frame boundary until the host's state
// arrives (provide_join_state) and loads it there like any rollback.
enum class JoinHoldPhase
{
    None,
    BootFrame,
    Holding,
};
JoinHoldPhase g_GekkoJoinHoldPhase = JoinHoldPhase::None; // emulation thread
std::atomic_bool g_GekkoJoinHolding{false};
std::vector<LobbyRemotePeer> g_GekkoJoinRemotes;
int g_GekkoJoinEpoch = 0;
int g_GekkoJoinDelay = 0;
int g_GekkoJoinPredictionWindow = 0;
bool g_GekkoJoinStateReady = false;           // guarded by g_GekkoAdmitMutex
std::vector<unsigned char> g_GekkoJoinState;  // guarded by g_GekkoAdmitMutex

// Live delay / prediction values set by set_live_local_delay() and
// set_live_prediction_window() on another thread (-1 = none). The emulation
// thread acts on a value once, when it first sees it in a session; the *Seen
// copies remember which value that was. Everything below the atomics is only
// touched on the emulation thread.
std::atomic_int g_GekkoLiveLocalDelay{-1};
std::atomic_int g_GekkoLivePredictionWindow{-1};
int g_GekkoLiveLocalDelaySeen = -1;
int g_GekkoLivePredictionWindowSeen = -1;
int g_GekkoLocalDelay = 0;       // delay GekkoNet applies to local input now
int g_GekkoTargetLocalDelay = 0; // delay step_local_delay() is moving toward
int g_GekkoPredictionWindow = 0;
// The previous frame's sampled inputs, so lowering the delay can wait for a
// frame whose input it can discard without losing anything.
std::vector<uint32_t> g_GekkoPreviousSampledInputs;
int g_GekkoDelayStepWaitFrames = 0;
std::mutex g_GekkoLogMutex;
std::filesystem::path g_GekkoLogDirectory;
std::string g_GekkoLogPrefix;
std::filesystem::path g_GekkoLogFile; // the one being written
int g_GekkoLogFrames = 0;
uint32_t g_GekkoLastSubmittedInput = 0xffffffffu;
std::vector<unsigned char> g_GekkoLastLatchedInput;
int g_GekkoWaitingLoops = 0;
int g_GekkoLocalInputLogRepeats = 0;
int g_GekkoPacingLogFrames = 0;
double g_GekkoSpeedScale = 1.0;
// Timesync state. TargetScale is recomputed on sample frames (cadence depends on
// the active pacing mode); SpeedScale lerps toward it so pacing is smooth.
int g_GekkoTimesyncSampleCounter = 0;
double g_GekkoTimesyncTargetScale = 1.0;
int g_GekkoCatchUpFramesLeft = 0; // of the current burst
int g_GekkoCatchUpNextCheck = 0;  // no new burst before this g_GekkoTimesyncSampleCounter
int g_GekkoCatchUpOwed = 0;       // catch-up frames whose time isn't made up yet
// Active frame-pacing model, cached at session start (see GekkoPacingMode).
GekkoPacingMode g_GekkoPacingMode = GekkoPacingMode::Asymmetric;
bool g_GekkoLogEnabled = false;
// Lightweight stall diagnostics, independent of verbose logging. Only emits while a
// rollback session is genuinely stalled (waiting on a peer's input), so the log
// stays tiny during smooth play.
bool g_GekkoStallLogEnabled = false;
bool g_GekkoLogForReportOnly = false; // no log is on by itself
bool g_GekkoLogInReport = false;      // the match has started, and its report takes the log
bool g_GekkoStallReported = false;
std::chrono::steady_clock::time_point g_GekkoStallBeginTime;
std::chrono::steady_clock::time_point g_GekkoStallLastSnapshotTime;
std::mutex g_GekkoClientReplayMutex;
ClientInputReplayMode g_GekkoClientReplayMode = ClientInputReplayMode::Off;
std::vector<uint32_t> g_GekkoClientReplayInputs;
size_t g_GekkoClientReplayIndex = 0;
#ifdef RMGK_HAVE_P2P_TRANSPORT
std::vector<GekkoNetResult*> g_GekkoP2PAdapterResults;
std::string g_GekkoP2PRemoteAddress;
#endif
long long g_GekkoLastLoadStateUs = 0;
long long g_GekkoLastSaveStateUs = 0;
long long g_GekkoLastRunFrameUs = 0;
long long g_GekkoLastPendingSaveUs = 0;

// ---------------------------------------------------------------------------
// Buffered rollback pacing trace.
//
// Enabled by Settings -> Rollback -> Logging -> Pacing Trace. Rows remain in
// memory during gameplay and are written only when rollback execution ends,
// avoiding per-frame disk I/O. The buffer keeps the newest
// kRmgkPacingTraceCapacity rows (about 1000 s): a longer session loses its
// start, not the end where a reported problem usually is. The sequence column
// counts rows from the session's start, so a file that doesn't start at 0 has
// lost that many.
// ---------------------------------------------------------------------------
constexpr std::size_t kRmgkPacingTraceCapacity = 60000;
constexpr std::size_t kRmgkPacingTraceInvalidRow =
    static_cast<std::size_t>(-1);

struct RmgkPacingTraceRow
{
    std::uint64_t sequence = 0;
    long long timestampUs = 0;

    int coreFrameBegin = -1;
    int coreFrameSwap = -1;
    int coreFrameEnd = -1;

    float framesAhead = 0.0f;
    double targetScale = 1.0;
    double internalScale = 1.0;
    double clampedScale = 1.0;
    int pacingMode = 0;
    int sampleFrame = 0;

    int events = 0;
    int saves = 0;
    int loads = 0;
    int rollbackAdvances = 0;
    int runaheadAdvances = 0;
    int waitLoops = 0;

    long long debugBeginUs = 0;
    long long beginTotalUs = 0;
    long long networkPollUs = 0;
    long long pacingCalcUs = 0;
    long long submitInputUs = 0;
    long long updateSessionUs = 0;
    long long latchInputUs = 0;
    long long saveTotalUs = 0;
    long long loadTotalUs = 0;
    long long resimTotalUs = 0;
    long long resimMaxUs = 0;
    long long waitTotalUs = 0;
    long long waitMaxUs = 0;

    int presentPacerActive = 0;
    int presentPacerFirstFrame = 0;
    int presentPacerDeadlineMiss = 0;
    double presentPacerScale = 1.0;
    double presentPacerPeriodUs = 0.0;
    long long presentIntervalBeforeWaitUs = 0;
    long long presentWaitRequestedUs = 0;
    long long presentWaitActualUs = 0;
    long long remoteDecisionWaitUs = 0;
    long long afterPresentWaitUs = 0;
    int visibleInputFrame = -1;
    int sampledDelayFrames = -1;
    long long sampleCompleteUs = -1;
    long long sampleToSwapUs = -1;
    long long presentLateUs = 0;
    long long presentIntervalAfterWaitUs = 0;

    long long swapUs = 0;
    long long makeCurrentUs = 0;
    int swapPath = 0; // 1 = native WGL, 2 = Qt OpenGL
    long long presentHookToSwapBeginUs = 0;
    long long presentHookToSwapEndUs = 0;

    long long visibleTotalUs = 0;
    long long visibleInterruptUs = 0;
    long long visibleInterruptMaxUs = 0;
    unsigned int visibleInterruptMaxType = 0;
    long long visibleViUs = 0;
    long long visibleSiUs = 0;
    long long visiblePiUs = 0;
    long long visibleAiUs = 0;
    long long visibleSpUs = 0;
    long long visibleDpUs = 0;
    long long visibleRspDmaUs = 0;
    long long visibleRspTaskUs = 0;
    long long visibleRspTaskCount = 0;
    long long visibleAiSetFrequencyUs = 0;
    long long visibleAiPushSamplesUs = 0;
    long long visibleAiFifoPopUs = 0;
    long long visibleDynarecRecompileCount = 0;
    long long visibleDynarecRecompileUs = 0;
    long long visibleDynarecInvalidateUs = 0;
    long long visibleDynarecFullInvalidateCount = 0;
    long long visibleDynarecRangeInvalidateCount = 0;
    long long visibleDynarecBlockInvalidateCount = 0;
    long long visibleDynarecVerifyDirtyCount = 0;
    long long visibleDynarecVerifyDirtyUs = 0;
    long long visibleDynarecGetAddrCount = 0;
    long long visibleDynarecGetAddrHtCount = 0;
    long long visibleDynarecGetAddr32Count = 0;
    long long visibleDynarecGetAddrUs = 0;
    long long visibleDynarecDynamicLinkerCount = 0;
    long long visibleDynarecDynamicLinkerDsCount = 0;
    long long visibleDynarecDynamicLinkerUs = 0;
    long long visibleCachedCodeFullInvalidateCount = 0;
    long long visibleCachedCodeRangeInvalidateCount = 0;
    long long visiblePifSyncCount = 0;
    long long visiblePifSyncUs = 0;
    long long visiblePifInputCallbackUs = 0;
    long long visiblePifControllerReads = 0;

    long long endTotalUs = 0;
    long long pendingSaveUs = 0;
    long long debugEndUs = 0;
};

std::vector<RmgkPacingTraceRow> g_RmgkPacingTraceRows; // a ring once full
std::uint64_t g_RmgkPacingTraceTotalRows = 0;          // rows begun this session
bool g_RmgkPacingTraceEnabled = false;
std::size_t g_RmgkPacingTraceActiveRow =
    kRmgkPacingTraceInvalidRow;

float g_RmgkTraceFramesAhead = 0.0f;
double g_RmgkTraceTargetScale = 1.0;
double g_RmgkTraceInternalScale = 1.0;
double g_RmgkTraceClampedScale = 1.0;
int g_RmgkTracePacingMode = 0;
int g_RmgkTraceSampleFrame = 0;

// ---------------------------------------------------------------------------
// Rollback presentation pacer.
//
// The ordinary core limiter is bypassed for visible rollback frames. The
// emulation thread then waits here, immediately before SwapBuffers(), until the
// next phase-locked presentation deadline. Hidden rollback work therefore
// consumes idle time instead of being added after an earlier core sleep.
//
// The core publishes the exact nominal VI rate before the first swap.
// RMGK_ROLLBACK_PRESENT_HZ may be used as an explicit diagnostic override.
// ---------------------------------------------------------------------------
bool g_RollbackPresentPacerEnabled = true;
double g_RollbackPresentBaseHz = 60.0;
bool g_RollbackPresentBaseHzOverridden = false;
bool g_RollbackPresentBaseHzRead = false;
bool g_RollbackPresentPacerInitialized = false;
std::chrono::steady_clock::time_point g_RollbackPresentLastSwapTime;
std::chrono::steady_clock::time_point g_RollbackPresentTargetTime;
std::chrono::steady_clock::time_point g_RollbackPresentHookReturnTime;
bool g_RollbackPresentHookReturnValid = false;

// Wall-clock experiments on the test branch. Gekko's integer input delay
// and the frame numbers sent to peers are independent of these offsets.
struct LobbyFrameTiming
{
    std::chrono::milliseconds presentLead{};
    std::chrono::milliseconds remoteDecisionShift{};
    std::chrono::steady_clock::time_point decisionStart{};
    // Keep recent expensive frames in the reserve even after an easy frame.
    std::array<std::chrono::steady_clock::duration, 16> recentWork{};
    std::size_t nextWork = 0;
    // The same work by how many frames it re-simulated (the last slot: 7 or
    // more), for the pad wait's plan (pad_wait_latest).
    std::array<std::array<std::chrono::steady_clock::duration, 16>, 8> workByDepth{};
    std::array<std::uint8_t, 8> workByDepthCount{}, workByDepthNext{};
    int frameDepth = -1; // this frame's re-simulated frames, until its work is recorded
    // The lead in use: presentLead, or 0 while the driver holds the swap
    // (SwapBlock). It moves 1 ms a frame, so no picture interval jumps. -1 = not set yet.
    std::chrono::microseconds leadNow{-1};
};
LobbyFrameTiming g_LobbyTiming;
thread_local std::chrono::steady_clock::time_point g_AfterPresentDeadline{};

// The graphics driver holding each swap until the display is ready, from
// driver-forced vsync or a frame rate cap: the swap then takes several ms and
// the wait after it, which the lead leaves before the next frame, comes to
// nothing. Showing the picture early then buys nothing and only takes the
// time the pad wait could use, so the lead is 0 while it lasts. Judged per
// 2 s of presents: two in a row with a median swap of 3 ms or more and a median
// wait after it of 1 ms or less start it; with the lead at 0 there's no wait
// after the swap to judge, so it ends after cleanNeeded windows in a row whose
// 90th percentile swap is under 1 ms (10 s, doubling with each return, up to
// 160 s, so a driver that blocks only now and then can't make it flap).
struct SwapBlock
{
    static constexpr int Window = 120;
    std::array<std::int32_t, Window> swapUs{}, afterUs{};
    int filled = 0;
    long long lastSwapUs = -1; // this present's swap, until pace_after_present
    bool blocked = false;
    int badWindows = 0, cleanWindows = 0, cleanNeeded = 5;
    int entries = 0;
    long long blockedFrames = 0;
    std::chrono::steady_clock::time_point since{};
};
SwapBlock g_SwapBlock; // emulation thread

std::chrono::milliseconds test_offset(const char* name, int fallbackMs)
{
    const char* value = std::getenv(name);
    if (value != nullptr)
    {
        char* end = nullptr;
        const long ms = std::strtol(value, &end, 10);
        if (end != value && *end == '\0' && ms >= 0 && ms <= 8)
            return std::chrono::milliseconds{ms};
    }
    return std::chrono::milliseconds{fallbackMs};
}

void configure_lobby_timing()
{
    g_LobbyTiming.presentLead = test_offset("RMGK_PRESENT_LEAD_MS", 8);
    g_LobbyTiming.remoteDecisionShift = test_offset("RMGK_REMOTE_DECISION_SHIFT_MS", 2);
}

std::chrono::steady_clock::duration rollback_period()
{
    const double scale = std::clamp(g_GekkoSpeedScale, 0.99, 1.01);
    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double>{1.0 / (g_RollbackPresentBaseHz * scale)});
}

std::chrono::steady_clock::duration present_lead(std::chrono::steady_clock::duration period)
{
    const std::chrono::steady_clock::duration lead = g_LobbyTiming.leadNow.count() >= 0
        ? std::chrono::steady_clock::duration{g_LobbyTiming.leadNow}
        : std::chrono::steady_clock::duration{g_LobbyTiming.presentLead};
    return std::min<std::chrono::steady_clock::duration>(lead, period / 2);
}

// Once per present: the lead in use moves 1 ms toward presentLead, or toward 0
// while the driver holds the swap.
void step_present_lead()
{
    using namespace std::chrono;
    const microseconds target = g_SwapBlock.blocked ? microseconds{0} : duration_cast<microseconds>(g_LobbyTiming.presentLead);
    microseconds& lead = g_LobbyTiming.leadNow;
    if (lead.count() < 0)
        lead = target;
    else if (lead < target)
        lead = std::min(target, lead + microseconds{1000});
    else if (lead > target)
        lead = std::max(target, lead - microseconds{1000});
}

void reset_rollback_present_pacer()
{
    g_LobbyTiming = {};
    g_SwapBlock = {};
    g_AfterPresentDeadline = {};
    // The rollback presentation pacer is a permanent part of the rollback
    // frame path. It remains gated below by the active session/execution checks.
    g_RollbackPresentPacerEnabled = true;

    g_RollbackPresentBaseHz = 60.0;
    g_RollbackPresentBaseHzOverridden = false;
    g_RollbackPresentBaseHzRead = false;

    const char* hzEnv =
        std::getenv("RMGK_ROLLBACK_PRESENT_HZ");

    if (hzEnv != nullptr && hzEnv[0] != '\0')
    {
        char* end = nullptr;
        const double value = std::strtod(hzEnv, &end);

        if (end != hzEnv &&
            value >= 30.0 &&
            value <= 240.0)
        {
            g_RollbackPresentBaseHz = value;
            g_RollbackPresentBaseHzOverridden = true;
        }
    }

    g_RollbackPresentPacerInitialized = false;
    g_RollbackPresentLastSwapTime =
        std::chrono::steady_clock::time_point{};
    g_RollbackPresentTargetTime =
        std::chrono::steady_clock::time_point{};
}

// ---------------------------------------------------------------------------
// Lag meter (rmgk_gekko::lag_stats). Always on: it costs a few clock reads per
// frame. The time between two real frames splits into waiting for remote
// input, the presentation pacer's sleep, and the rest, which is this PC's own
// work. Totals collect per wall-clock second; when a second closes, the
// emulation thread publishes the recent window, the match totals and its view
// of every peer for the UI thread.
// ---------------------------------------------------------------------------
// A frame shown this many frame periods after the previous one is a stutter.
constexpr double kLagHitchPeriods = 2.5;
// A running peer sends every frame; waiting on one that has sent nothing for
// longer than this means its packets are missing, not just behind.
constexpr long long kLagSilenceGraceUs = 100000;
// From this long on, a wait is published often enough to show it to the player.
constexpr long long kLagLongStallUs = RollbackLagStats::NoticeStallMs * 1000LL;
constexpr auto kLagLongStallPublishInterval = std::chrono::milliseconds(250);
// Not reading the network this long (a freeze here) leaves packets waiting
// unread, so silence measured across it isn't the peer's.
constexpr auto kLagDeafAfter = std::chrono::milliseconds(50);
// A frame interval this long, not counting the wait for remote input, gets a
// local_freeze line in the stall log: at most kLocalFreezeMaxLines a match and
// one per kLocalFreezeLineGap; the rest are counted for the match's summary.
constexpr long long kLocalFreezeLogUs = 100000;
constexpr int kLocalFreezeMaxLines = 30;
constexpr auto kLocalFreezeLineGap = std::chrono::seconds(1);

void write_gekko_stall_log(const std::string& message);
void pad_wait_frame_gap();

struct LagMeter
{
    std::array<RollbackLagTotals, RollbackLagStats::RecentSeconds> seconds{};
    int filledSeconds = 0;
    int nextSecond = 0;
    RollbackLagTotals current; // the second being filled
    RollbackLagTotals match;   // every closed second
    std::chrono::steady_clock::time_point secondEnd;
    std::chrono::steady_clock::time_point lastFrame;
    bool haveLastFrame = false;
    // The session has run a frame. The wait while it first syncs with its
    // peers is the match starting, not lag.
    bool sessionRunning = false;
    long long pacerSleepUs = 0; // since the last real frame
    bool pacerRan = false;
    long long frameWaitUs = 0;  // waited for input since the last real frame
    // Also since the last real frame, for local_freeze lines: the visible
    // frame's emulation up to its present, its swaps, and the time the updates
    // that rolled back spent loading, re-simulating and saving.
    long long visibleUs = 0, swapUs = 0, rollbackUs = 0;
    // local_freeze lines this match, those the rate limit left out, the longest.
    int freezeLines = 0, freezesSkipped = 0;
    long long freezeMaxUs = 0;
    std::chrono::steady_clock::time_point lastFreezeLine{};
    bool stalled = false;
    long long stallUs = 0;
    int stallSlot = 0;
    int stallDropMs = -1;
    std::chrono::steady_clock::time_point lastStallPublish;
    std::chrono::steady_clock::time_point lastListen;
    std::chrono::steady_clock::time_point listeningSince;
    std::uint64_t slotUserIds[4] = {};
};
LagMeter g_LagMeter; // emulation thread

// Frame times, for match reports (or RMGK_FRAMETIME_LOG=1). Once a second a
// "frametime" line: pictures shown and the time between them, where the time
// went, and each remote player's ping. A picture shown kFrameTimeHitchUs after
// the last one gets a "frametime_hitch" line. Only timers and counters.
constexpr long long kFrameTimeHitchUs = 50000;
constexpr long long kFrameTimeSlowUs = 20000;
constexpr int kFrameTimeMaxHitchLines = 600; // a match

// Running totals (never reset within a session); lines take differences.
struct FrameTimeTotals
{
    long long sleepUs = 0;      // pacer and pad/input-window sleeps
    long long remoteWaitUs = 0; // empty polls waiting for remote input
    long long resimUs = 0;      // updates that rolled back (load, re-sim, save)
    long long swapUs = 0;       // SwapBuffers
    long long resimFrames = 0;
    long long loads = 0;
    long long realFrames = 0;
    long long presents = 0;
    long long threadCpuUs = 0; // the presenting thread, at the snapshot
};

struct FrameTimeLog
{
    bool enabled = false;
    int frame = -1; // the last real frame's GekkoNet frame number
    FrameTimeTotals total;
    // At the last present, for the hitch split.
    bool havePresent = false;
    std::chrono::steady_clock::time_point lastPresent{};
    FrameTimeTotals atPresent;
    // The second being filled.
    bool haveSecond = false;
    std::chrono::steady_clock::time_point secondStart{};
    FrameTimeTotals atSecond;
    long long secondThreadCpuUs = 0, secondProcessCpuUs = 0;
    std::array<std::int32_t, 256> intervals{};
    int intervalCount = 0; // all of them, even past the array
    long long intervalSumUs = 0, intervalMinUs = 0, intervalMaxUs = 0;
    int over20 = 0, over50 = 0;
    int hitchLines = 0;
};
FrameTimeLog g_FrameTime; // emulation thread
bool g_PicturesTimed = true;

long long frametime_thread_cpu_us()
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user))
        return 0;
    const auto toUs = [](const FILETIME& t) {
        return static_cast<long long>((static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10;
    };
    return toUs(kernel) + toUs(user);
#else
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<long long>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
#endif
}

long long frametime_process_cpu_us()
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return 0;
    const auto toUs = [](const FILETIME& t) {
        return static_cast<long long>((static_cast<unsigned long long>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 10;
    };
    return toUs(kernel) + toUs(user);
#else
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return static_cast<long long>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
#endif
}

long long wait_for_frame_phase(std::chrono::steady_clock::time_point target)
{
    using namespace std::chrono;
    const auto start = steady_clock::now();
    const auto wait = ceil<microseconds>(target - start);
    if (wait.count() <= 0)
        return 0;
    rmgk::timing::PreciseWaitFor(wait, std::min(wait, microseconds{100}));
    const auto elapsed = duration_cast<microseconds>(steady_clock::now() - start).count();
    g_LagMeter.pacerSleepUs += elapsed;
    g_FrameTime.total.sleepUs += elapsed;
    return elapsed;
}

struct RemoteInputWindow
{
    std::chrono::steady_clock::time_point deadline{};
    long long waitedUs = 0;
};

// The latest moment a visible frame's own work can start and still keep its
// reserve before the present deadline: the worst recent work plus 1 ms, at
// least 4 ms. False until the pacer has timed enough frames.
bool frame_work_latest(std::chrono::steady_clock::time_point& latest)
{
    using namespace std::chrono;
    if (!g_RollbackPresentPacerInitialized || !g_LagMeter.pacerRan || !g_LobbyTiming.recentWork.back().count())
        return false;
    const auto period = rollback_period();
    const auto worst = *std::max_element(g_LobbyTiming.recentWork.begin(), g_LobbyTiming.recentWork.end());
    const auto reserve = std::max<steady_clock::duration>(milliseconds{4}, worst + milliseconds{1});
    latest = g_RollbackPresentTargetTime + period - present_lead(period) - reserve;
    return true;
}

// Give Gekko a chance to ingest packets between short high-resolution waits.
// One absolute deadline covers all peers and polls for this visible frame.
bool wait_for_remote_input(void* context)
{
    using namespace std::chrono;
    auto& window = *static_cast<RemoteInputWindow*>(context);
    const auto now = steady_clock::now();
    if (now >= window.deadline || g_GekkoStopRequested.load(std::memory_order_relaxed))
        return false;
    window.waitedUs += wait_for_frame_phase(std::min(window.deadline, now + milliseconds{1}));
    return true;
}

// Match the physical read to the visible frame that consumes it, including
// local delay. Sixteen slots cover the maximum ten frames of local delay.
struct TimedLocalSample
{
    int frame = -1;
    int delay = -1;
    long long completeUs = -1;
};
std::array<TimedLocalSample, 16> g_TraceLocalSamples{};
std::mutex g_LagStatsMutex;
RollbackLagStats g_LagStats; // guarded by g_LagStatsMutex

void lag_meter_set_peers(const LobbyRemotePeer* remotes, int numRemotes)
{
    std::fill(std::begin(g_LagMeter.slotUserIds), std::end(g_LagMeter.slotUserIds), 0);
    for (int i = 0; i < numRemotes; i++)
    {
        if (remotes[i].slot >= 1 && remotes[i].slot <= 4)
        {
            g_LagMeter.slotUserIds[remotes[i].slot - 1] = remotes[i].userId;
        }
    }
}

// A new match: forget the last one.
void lag_meter_reset(const LobbyRemotePeer* remotes, int numRemotes)
{
    g_LagMeter = LagMeter{};
    lag_meter_set_peers(remotes, numRemotes);
    std::lock_guard<std::mutex> lock(g_LagStatsMutex);
    g_LagStats = RollbackLagStats{};
}

#ifdef NETPLAY
// The game held on purpose (a late join's cut): the gap before its next frame
// is neither a stutter nor a wait.
void lag_meter_gap()
{
    g_LagMeter.haveLastFrame = false;
    g_LagMeter.stalled = false;
    g_LagMeter.frameWaitUs = 0;
    g_LagMeter.pacerSleepUs = 0;
    g_LagMeter.pacerRan = false;
    g_LagMeter.visibleUs = g_LagMeter.swapUs = g_LagMeter.rollbackUs = 0;
    g_FrameTime.havePresent = false;
    // Not a stutter, but a frame gap all the same: time sync catches up after it.
    pad_wait_frame_gap();
}

// The match goes on in a new session (a late join), which syncs first.
void lag_meter_new_session(const std::vector<LobbyRemotePeer>& remotes)
{
    lag_meter_set_peers(remotes.data(), static_cast<int>(remotes.size()));
    lag_meter_gap();
    g_LagMeter.sessionRunning = false;
}
#endif // NETPLAY

// Calls fn(slot, stats) for every connected remote player.
template <typename Fn>
void lag_for_each_remote(Fn fn)
{
    const int seats = std::min<int>(g_GekkoPlayers, static_cast<int>(g_GekkoPlayerHandles.size()));
    for (int player = 1; player <= seats; player++)
    {
        const int handle = g_GekkoPlayerHandles[static_cast<size_t>(player - 1)];
        if (handle < 0 || g_GekkoLocalHandles[static_cast<size_t>(player - 1)] >= 0)
        {
            continue;
        }
        GekkoPeerStats peer = {};
        if (gekko_peer_stats(g_GekkoSession, handle, &peer) && peer.connected)
        {
            fn(player, peer);
        }
    }
}

// Called whenever the session has just read the network, to know how long
// it has been reading without a break.
void lag_meter_listen(std::chrono::steady_clock::time_point now)
{
    LagMeter& meter = g_LagMeter;
    if (meter.lastListen == std::chrono::steady_clock::time_point{} || now - meter.lastListen > kLagDeafAfter)
    {
        meter.listeningSince = now;
    }
    meter.lastListen = now;
}

void lag_meter_publish()
{
    LagMeter& meter = g_LagMeter;
    RollbackLagStats stats;
    stats.valid = true;
    stats.active = true;
    stats.localSlot = g_GekkoLocalPlayer;
    stats.localSlots.push_back(g_GekkoLocalPlayer);
    for (int player = 1; player <= static_cast<int>(g_GekkoLocalHandles.size()); player++)
    {
        if (player != g_GekkoLocalPlayer && g_GekkoLocalHandles[static_cast<size_t>(player - 1)] >= 0)
        {
            stats.localSlots.push_back(player);
        }
    }
    stats.delay = g_GekkoLocalDelay;
    stats.prediction = g_GekkoPredictionWindow;
    stats.frameHz = g_RollbackPresentBaseHz;
    if (meter.stalled)
    {
        stats.stalledMs = static_cast<int>(meter.stallUs / 1000);
        stats.stalledOnSlot = meter.stallSlot;
        stats.stalledDropMs = meter.stallDropMs;
    }
    for (int i = 0; i < meter.filledSeconds; i++)
    {
        stats.recent.add(meter.seconds[static_cast<size_t>(i)]);
    }
    stats.match = meter.match;
    stats.swapBlocked = g_SwapBlock.blocked;
    stats.swapBlockedSeconds = static_cast<int>(g_SwapBlock.blockedFrames / 60);

    const int seats = std::min<int>(g_GekkoPlayers, static_cast<int>(g_GekkoPlayerHandles.size()));
    for (int player = 1; player <= seats; player++)
    {
        const int handle = g_GekkoPlayerHandles[static_cast<size_t>(player - 1)];
        if (handle < 0 || g_GekkoLocalHandles[static_cast<size_t>(player - 1)] >= 0)
        {
            continue;
        }
        RollbackLagPeer peer;
        peer.slot = player;
        peer.userId = meter.slotUserIds[player - 1];
        GekkoNetworkStats network = {};
        gekko_network_stats(g_GekkoSession, handle, &network);
        GekkoPeerStats session = {};
        if (gekko_peer_stats(g_GekkoSession, handle, &session))
        {
            peer.connected = session.connected;
            peer.framesAhead = session.frames_ahead;
        }
        peer.pingMs = network.last_ping;
        peer.avgPingMs = network.avg_ping;
        peer.jitterMs = network.jitter;
        stats.peers.push_back(peer);
    }

    std::lock_guard<std::mutex> lock(g_LagStatsMutex);
    g_LagStats = std::move(stats);
}

// Close the current second once it's over.
void lag_meter_tick(std::chrono::steady_clock::time_point now)
{
    LagMeter& meter = g_LagMeter;
    if (meter.secondEnd == std::chrono::steady_clock::time_point{})
    {
        meter.secondEnd = now + std::chrono::seconds(1);
        return;
    }
    if (now < meter.secondEnd)
    {
        return;
    }

    meter.current.seconds = 1;
    meter.match.add(meter.current);
    meter.seconds[static_cast<size_t>(meter.nextSecond)] = meter.current;
    meter.nextSecond = (meter.nextSecond + 1) % RollbackLagStats::RecentSeconds;
    meter.filledSeconds = std::min(meter.filledSeconds + 1, RollbackLagStats::RecentSeconds);
    meter.current = RollbackLagTotals{};
    meter.secondEnd += std::chrono::seconds(1);
    if (meter.secondEnd <= now)
    {
        // Nothing ran for a while (a late join's hold); start over from now.
        meter.secondEnd = now + std::chrono::seconds(1);
    }
    lag_meter_publish();
}

// One spin of the wait for remote input, `us` long.
void lag_meter_waited(long long us)
{
    LagMeter& meter = g_LagMeter;
    g_FrameTime.total.remoteWaitUs += us;
    if (!meter.sessionRunning)
    {
        return;
    }
    if (!meter.stalled)
    {
        meter.stalled = true;
        meter.stallUs = 0;
    }
    const auto now = std::chrono::steady_clock::now();
    lag_meter_listen(now);

    // The remotes whose input is furthest behind hold the frame up; several
    // can be equally far behind, and share the wait.
    int oldest = INT_MAX;
    long long silenceUs[4] = {-1, -1, -1, -1};
    bool blocking[4] = {};
    lag_for_each_remote([&](int player, const GekkoPeerStats& peer) {
        if (peer.last_received_frame < oldest)
        {
            oldest = peer.last_received_frame;
            std::fill(std::begin(blocking), std::end(blocking), false);
        }
        if (peer.last_received_frame == oldest)
        {
            blocking[player - 1] = true;
            silenceUs[player - 1] = static_cast<long long>(peer.silent_ms) * 1000;
        }
    });
    // Seats on one PC send together, so a PC's seats each take its whole share;
    // only different PCs split the wait.
    int count = 0;
    for (int i = 0; i < 4; i++)
    {
        if (!blocking[i])
            continue;
        bool samePcCounted = false;
        for (int j = 0; j < i && meter.slotUserIds[i] != 0; j++)
            samePcCounted = samePcCounted || (blocking[j] && meter.slotUserIds[j] == meter.slotUserIds[i]);
        if (!samePcCounted)
            count++;
    }
    // Packets that came in while this client wasn't reading (it froze) only
    // count from when it read again.
    const long long listeningUs =
        std::chrono::duration_cast<std::chrono::microseconds>(now - meter.listeningSince).count();
    meter.stallSlot = 0;
    meter.stallDropMs = -1;
    for (int i = 0; i < 4 && count > 0; i++)
    {
        if (!blocking[i])
            continue;
        if (meter.stallSlot == 0)
            meter.stallSlot = i + 1;
        meter.current.waitOnSlotUs[i] += us / count;
        // A peer that's merely behind still sends acks and resends; one whose
        // packets are lost, or that froze, sends nothing at all.
        const long long silentUs = std::min(silenceUs[i], listeningUs);
        if (silentUs > kLagSilenceGraceUs)
        {
            if (meter.stallDropMs < 0)
            {
                meter.stallSlot = i + 1;
                meter.stallDropMs = static_cast<int>(std::max(0LL, kGekkoLobbyPeerTimeoutMs - silenceUs[i] / 1000));
            }
            meter.current.silentOnSlotUs[i] += us / count;
            meter.current.longestSilenceOnSlotUs[i] = std::max(meter.current.longestSilenceOnSlotUs[i], silentUs);
        }
    }
    meter.stallUs += us;
    meter.frameWaitUs += us;
    meter.current.waitUs += us;
    lag_meter_tick(now);
    if (meter.stallUs >= kLagLongStallUs && now - meter.lastStallPublish >= kLagLongStallPublishInterval)
    {
        meter.lastStallPublish = now;
        lag_meter_publish();
    }
}

// A frame interval of kLocalFreezeLogUs or more that wasn't spent waiting for
// remote input: one local_freeze line with the interval split the way the lag
// meter measures it anyway (rate-limited, see kLocalFreezeMaxLines).
void lag_meter_freeze(std::chrono::steady_clock::time_point now, long long intervalUs, int loads, int resimFrames)
{
    LagMeter& meter = g_LagMeter;
    const long long localUs = intervalUs - meter.frameWaitUs;
    if (localUs < kLocalFreezeLogUs)
        return;
    meter.freezeMaxUs = std::max(meter.freezeMaxUs, localUs);
    if (meter.freezeLines >= kLocalFreezeMaxLines ||
        (meter.freezeLines > 0 && now - meter.lastFreezeLine < kLocalFreezeLineGap))
    {
        ++meter.freezesSkipped;
        return;
    }
    ++meter.freezeLines;
    meter.lastFreezeLine = now;
    const long long otherUs = std::max(0LL, intervalUs - meter.frameWaitUs - meter.pacerSleepUs - meter.visibleUs -
        meter.swapUs - meter.rollbackUs);
    std::ostringstream stream;
    stream << "local_freeze interval_us=" << intervalUs << " remote_wait_us=" << meter.frameWaitUs
           << " visible_frame_us=" << meter.visibleUs << " rollback_us=" << meter.rollbackUs
           << " rollback_loads=" << loads << " rollback_frames=" << resimFrames << " swap_us=" << meter.swapUs
           << " pacer_sleep_us=" << meter.pacerSleepUs << " other_us=" << otherUs
           << " skipped_so_far=" << meter.freezesSkipped;
    write_gekko_stall_log(stream.str());
}

void write_frametime_log(const std::string& message);

// " p2_ping_ms=last/average/jitter" for each remote player.
void append_ping(std::ostringstream& stream)
{
    lag_for_each_remote([&stream](int player, const GekkoPeerStats&) {
        GekkoNetworkStats network = {};
        gekko_network_stats(g_GekkoSession, g_GekkoPlayerHandles[static_cast<size_t>(player - 1)], &network);
        stream << " p" << player << "_ping_ms=" << network.last_ping << '/' << network.avg_ping << '/' << network.jitter;
    });
}

// Close the frame-time second once a second has passed (on a real frame; a
// second that the process slept through closes late and says so in wall_ms).
void frametime_tick(std::chrono::steady_clock::time_point now)
{
    FrameTimeLog& log = g_FrameTime;
    if (!log.enabled)
        return;
    if (!log.haveSecond)
    {
        log.haveSecond = true;
        log.secondStart = now;
        log.atSecond = log.total;
        log.secondThreadCpuUs = frametime_thread_cpu_us();
        log.secondProcessCpuUs = frametime_process_cpu_us();
        log.intervalCount = 0;
        log.intervalSumUs = log.intervalMinUs = log.intervalMaxUs = 0;
        log.over20 = log.over50 = 0;
        return;
    }
    const long long wallUs = std::chrono::duration_cast<std::chrono::microseconds>(now - log.secondStart).count();
    if (wallUs < 1000000)
        return;

    const long long threadCpu = frametime_thread_cpu_us();
    const long long processCpu = frametime_process_cpu_us();
    const FrameTimeTotals& a = log.atSecond;
    const FrameTimeTotals& b = log.total;
    const int stored = std::min(log.intervalCount, static_cast<int>(log.intervals.size()));
    long long p95Us = 0;
    if (stored > 0)
    {
        const int index = std::min(stored - 1, (stored * 95 + 99) / 100 - 1);
        std::nth_element(log.intervals.begin(), log.intervals.begin() + index, log.intervals.begin() + stored);
        p95Us = log.intervals[static_cast<std::size_t>(index)];
    }
    const auto ms = [](long long us) { return static_cast<double>(us) / 1000.0; };
    std::ostringstream stream;
    stream << std::fixed << std::setprecision(1) << "frametime frame=" << log.frame << " wall_ms=" << ms(wallUs);
    if (g_PicturesTimed)
        stream << " presents=" << (b.presents - a.presents);
    else
        stream << " presents=not_measured";
    stream << " real_frames=" << (b.realFrames - a.realFrames);
    if (g_PicturesTimed)
        stream << " int_ms=" << ms(log.intervalMinUs) << '/'
               << ms(log.intervalCount > 0 ? log.intervalSumUs / log.intervalCount : 0) << '/' << ms(p95Us) << '/'
               << ms(log.intervalMaxUs) << " over20=" << log.over20 << " over50=" << log.over50;
    stream << " thread_cpu_ms=" << ms(threadCpu - log.secondThreadCpuUs)
           << " process_cpu_ms=" << ms(processCpu - log.secondProcessCpuUs)
           << " sleep_ms=" << ms(b.sleepUs - a.sleepUs) << " remote_wait_ms=" << ms(b.remoteWaitUs - a.remoteWaitUs);
    if (g_PicturesTimed)
        stream << " swap_ms=" << ms(b.swapUs - a.swapUs);
    stream << " resim_ms=" << ms(b.resimUs - a.resimUs)
           << " resim_frames=" << (b.resimFrames - a.resimFrames) << " loads=" << (b.loads - a.loads);
    append_ping(stream);
    write_frametime_log(stream.str());

    log.secondStart = now;
    log.atSecond = log.total;
    log.secondThreadCpuUs = threadCpu;
    log.secondProcessCpuUs = processCpu;
    log.intervalCount = 0;
    log.intervalSumUs = log.intervalMinUs = log.intervalMaxUs = 0;
    log.over20 = log.over50 = 0;
}

// A frame was shown (after its SwapBuffers).
void frametime_present(long long swapUs)
{
    FrameTimeLog& log = g_FrameTime;
    if (!log.enabled || !g_LagMeter.sessionRunning)
        return;
    const auto now = std::chrono::steady_clock::now();
    log.total.swapUs += swapUs;
    log.total.presents++;
    log.total.threadCpuUs = frametime_thread_cpu_us();
    if (log.havePresent)
    {
        const long long intervalUs = std::chrono::duration_cast<std::chrono::microseconds>(now - log.lastPresent).count();
        if (log.intervalCount < static_cast<int>(log.intervals.size()))
            log.intervals[static_cast<std::size_t>(log.intervalCount)] =
                static_cast<std::int32_t>(std::min<long long>(intervalUs, INT32_MAX));
        log.intervalMinUs = log.intervalCount == 0 ? intervalUs : std::min(log.intervalMinUs, intervalUs);
        log.intervalMaxUs = std::max(log.intervalMaxUs, intervalUs);
        log.intervalSumUs += intervalUs;
        log.intervalCount++;
        if (intervalUs > kFrameTimeSlowUs)
            log.over20++;
        if (intervalUs > kFrameTimeHitchUs)
        {
            log.over50++;
            if (log.hitchLines < kFrameTimeMaxHitchLines)
            {
                log.hitchLines++;
                const FrameTimeTotals& a = log.atPresent;
                const FrameTimeTotals& b = log.total;
                const long long waitUs = (b.sleepUs - a.sleepUs) + (b.remoteWaitUs - a.remoteWaitUs);
                const long long resimUs = b.resimUs - a.resimUs;
                const long long presentUs = b.swapUs - a.swapUs;
                const auto ms = [](long long us) { return static_cast<double>(us) / 1000.0; };
                std::ostringstream stream;
                stream << std::fixed << std::setprecision(1)
                       << "frametime_hitch frame=" << log.frame
                       << " int_ms=" << ms(intervalUs) << " thread_cpu_ms=" << ms(b.threadCpuUs - a.threadCpuUs)
                       << " emulate_ms=" << ms(std::max(0LL, intervalUs - waitUs - resimUs - presentUs))
                       << " resim_ms=" << ms(resimUs) << " resim_frames=" << (b.resimFrames - a.resimFrames)
                       << " present_ms=" << ms(presentUs) << " wait_ms=" << ms(waitUs)
                       << " remote_wait_ms=" << ms(b.remoteWaitUs - a.remoteWaitUs)
                       << " real_frames=" << (b.realFrames - a.realFrames);
                write_frametime_log(stream.str());
            }
        }
    }
    log.havePresent = true;
    log.lastPresent = now;
    log.atPresent = log.total;
}

// A real frame is ready to run. `loads` rollbacks re-simulated `resimFrames`
// frames on the way to it.
void lag_meter_frame(int loads, int resimFrames)
{
    LagMeter& meter = g_LagMeter;
    g_FrameTime.total.realFrames++;
    g_FrameTime.total.loads += loads;
    g_FrameTime.total.resimFrames += resimFrames;
    const auto now = std::chrono::steady_clock::now();
    meter.sessionRunning = true;
    if (meter.haveLastFrame)
    {
        const double periodUs = 1000000.0 / g_RollbackPresentBaseHz;
        const long long intervalUs =
            std::chrono::duration_cast<std::chrono::microseconds>(now - meter.lastFrame).count();
        const long long busyUs = std::max(0LL, intervalUs - meter.frameWaitUs - meter.pacerSleepUs);
        meter.current.frames++;
        // Without the pacer the core's own limiter slept, and that sleep
        // would read as work.
        if (meter.pacerRan)
        {
            meter.current.timedFrames++;
            meter.current.busyUs += busyUs;
            meter.current.busyMaxUs = std::max(meter.current.busyMaxUs, busyUs);
            if (static_cast<double>(busyUs) > periodUs)
            {
                meter.current.slowFrames++;
            }
        }
        if (static_cast<double>(intervalUs) >= periodUs * kLagHitchPeriods)
        {
            meter.current.hitches++;
            pad_wait_frame_gap();
            if (meter.frameWaitUs * 2 < intervalUs)
            {
                meter.current.localHitches++;
                meter.current.freezeUs += std::max(0LL, busyUs - static_cast<long long>(periodUs));
            }
        }
        lag_meter_freeze(now, intervalUs, loads, resimFrames);
    }
    if (meter.stalled)
    {
        meter.current.longestWaitUs = std::max(meter.current.longestWaitUs, meter.stallUs);
        meter.stalled = false;
        if (meter.stallUs >= kLagLongStallUs)
            lag_meter_publish();
    }
    if (loads > 0)
    {
        meter.current.rollbacks += loads;
        meter.current.rollbackFrames += resimFrames;
        meter.current.maxRollbackFrames = std::max(meter.current.maxRollbackFrames, resimFrames / loads);
    }
    meter.lastFrame = now;
    meter.haveLastFrame = true;
    meter.frameWaitUs = 0;
    meter.pacerSleepUs = 0;
    meter.pacerRan = false;
    meter.visibleUs = meter.swapUs = meter.rollbackUs = 0;
    lag_meter_tick(now);
    frametime_tick(now);
}

// The match's local_freeze lines, once, if there were any.
void log_local_freeze_summary()
{
    LagMeter& meter = g_LagMeter;
    if (meter.freezeLines == 0)
        return;
    std::ostringstream stream;
    stream << "local_freeze_summary logged=" << meter.freezeLines << " skipped=" << meter.freezesSkipped
           << " longest_us=" << meter.freezeMaxUs;
    write_gekko_stall_log(stream.str());
    meter.freezeLines = meter.freezesSkipped = 0;
    meter.freezeMaxUs = 0;
}

void record_rollback_present_pacing(
    int active,
    int firstFrame,
    int deadlineMiss,
    double scale,
    double periodUs,
    long long intervalBeforeWaitUs,
    long long waitRequestedUs,
    long long waitActualUs,
    long long lateUs,
    long long intervalAfterWaitUs)
{
    if (!g_RmgkPacingTraceEnabled ||
        g_RmgkPacingTraceActiveRow ==
            kRmgkPacingTraceInvalidRow ||
        g_RmgkPacingTraceActiveRow >=
            g_RmgkPacingTraceRows.size())
    {
        return;
    }

    auto& row =
        g_RmgkPacingTraceRows[
            g_RmgkPacingTraceActiveRow];

    row.presentPacerActive = active;
    row.presentPacerFirstFrame = firstFrame;
    row.presentPacerDeadlineMiss = deadlineMiss;
    row.presentPacerScale = scale;
    row.presentPacerPeriodUs = periodUs;
    row.presentIntervalBeforeWaitUs =
        intervalBeforeWaitUs;
    row.presentWaitRequestedUs = waitRequestedUs;
    row.presentWaitActualUs = waitActualUs;
    row.presentLateUs = lateUs;
    row.presentIntervalAfterWaitUs =
        intervalAfterWaitUs;
}

long long rmgk_pacing_trace_now_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void rmgk_pacing_trace_flush()
{
    g_RmgkPacingTraceActiveRow = kRmgkPacingTraceInvalidRow;

    if (!g_RmgkPacingTraceEnabled ||
        g_RmgkPacingTraceRows.empty())
    {
        g_RmgkPacingTraceRows.clear();
        return;
    }

    const std::string filename =
        g_GekkoLogPrefix + "_pacing_frontend.csv";

    const std::filesystem::path path =
        g_GekkoLogDirectory.empty()
            ? std::filesystem::path(filename)
            : g_GekkoLogDirectory / filename;

    std::ofstream file(path, std::ios::out | std::ios::trunc);
    if (file)
    {
        file
            << "sequence,timestamp_us,"
            << "core_frame_begin,core_frame_swap,core_frame_end,"
            << "frames_ahead,target_scale,internal_scale,clamped_scale,"
            << "pacing_mode,sample_frame,"
            << "events,saves,loads,rollback_advances,runahead_advances,"
            << "wait_loops,debug_begin_us,begin_total_us,"
            << "network_poll_us,pacing_calc_us,submit_input_us,"
            << "update_session_us,latch_input_us,save_total_us,"
            << "load_total_us,resim_total_us,resim_max_us,"
            << "wait_total_us,wait_max_us,"
            << "present_pacer_active,present_pacer_first_frame,"
            << "present_pacer_deadline_miss,"
            << "present_pacer_scale,present_pacer_period_us,"
            << "present_interval_before_wait_us,"
            << "present_wait_requested_us,present_wait_actual_us,"
            << "present_late_us,present_interval_after_wait_us,"
            << "swap_us,make_current_us,swap_path,"
            << "present_hook_to_swap_begin_us,present_hook_to_swap_end_us,"
            << "visible_total_us,visible_interrupt_us,"
            << "visible_interrupt_max_us,visible_interrupt_max_type,"
            << "visible_vi_us,visible_si_us,visible_pi_us,visible_ai_us,"
            << "visible_sp_us,visible_dp_us,visible_rsp_dma_us,"
            << "visible_rsp_task_us,visible_rsp_task_count,"
            << "visible_ai_set_frequency_us,visible_ai_push_samples_us,"
            << "visible_ai_fifo_pop_us,visible_dynarec_recompile_count,"
            << "visible_dynarec_recompile_us,visible_dynarec_invalidate_us,"
            << "visible_dynarec_full_invalidate_count,"
            << "visible_dynarec_range_invalidate_count,"
            << "visible_dynarec_block_invalidate_count,"
            << "visible_dynarec_verify_dirty_count,visible_dynarec_verify_dirty_us,"
            << "visible_dynarec_get_addr_count,visible_dynarec_get_addr_ht_count,"
            << "visible_dynarec_get_addr_32_count,visible_dynarec_get_addr_us,"
            << "visible_dynarec_dynamic_linker_count,"
            << "visible_dynarec_dynamic_linker_ds_count,"
            << "visible_dynarec_dynamic_linker_us,"
            << "visible_cached_code_full_invalidate_count,"
            << "visible_cached_code_range_invalidate_count,"
            << "visible_pif_sync_count,visible_pif_sync_us,"
            << "visible_pif_input_callback_us,visible_pif_controller_reads,"
            << "end_total_us,pending_save_us,debug_end_us,"
            << "remote_decision_wait_us,after_present_wait_us,configured_decision_shift_ms,configured_present_lead_ms,"
            << "visible_input_frame,sampled_delay_frames,local_sample_to_swap_us\n";

        file << std::fixed << std::setprecision(9);

        // Oldest first: once the ring has wrapped, that is the slot the next
        // row would have taken.
        const std::size_t count = g_RmgkPacingTraceRows.size();
        const std::size_t oldest = g_RmgkPacingTraceTotalRows > count
            ? static_cast<std::size_t>(g_RmgkPacingTraceTotalRows % count) : 0;
        for (std::size_t n = 0; n < count; ++n)
        {
            const auto& row = g_RmgkPacingTraceRows[(oldest + n) % count];
            file
                << row.sequence << ','
                << row.timestampUs << ','
                << row.coreFrameBegin << ','
                << row.coreFrameSwap << ','
                << row.coreFrameEnd << ','
                << row.framesAhead << ','
                << row.targetScale << ','
                << row.internalScale << ','
                << row.clampedScale << ','
                << row.pacingMode << ','
                << row.sampleFrame << ','
                << row.events << ','
                << row.saves << ','
                << row.loads << ','
                << row.rollbackAdvances << ','
                << row.runaheadAdvances << ','
                << row.waitLoops << ','
                << row.debugBeginUs << ','
                << row.beginTotalUs << ','
                << row.networkPollUs << ','
                << row.pacingCalcUs << ','
                << row.submitInputUs << ','
                << row.updateSessionUs << ','
                << row.latchInputUs << ','
                << row.saveTotalUs << ','
                << row.loadTotalUs << ','
                << row.resimTotalUs << ','
                << row.resimMaxUs << ','
                << row.waitTotalUs << ','
                << row.waitMaxUs << ','
                << row.presentPacerActive << ','
                << row.presentPacerFirstFrame << ','
                << row.presentPacerDeadlineMiss << ','
                << row.presentPacerScale << ','
                << row.presentPacerPeriodUs << ','
                << row.presentIntervalBeforeWaitUs << ','
                << row.presentWaitRequestedUs << ','
                << row.presentWaitActualUs << ','
                << row.presentLateUs << ','
                << row.presentIntervalAfterWaitUs << ','
                << row.swapUs << ','
                << row.makeCurrentUs << ','
                << row.swapPath << ','
                << row.presentHookToSwapBeginUs << ','
                << row.presentHookToSwapEndUs << ','
                << row.visibleTotalUs << ','
                << row.visibleInterruptUs << ','
                << row.visibleInterruptMaxUs << ','
                << row.visibleInterruptMaxType << ','
                << row.visibleViUs << ','
                << row.visibleSiUs << ','
                << row.visiblePiUs << ','
                << row.visibleAiUs << ','
                << row.visibleSpUs << ','
                << row.visibleDpUs << ','
                << row.visibleRspDmaUs << ','
                << row.visibleRspTaskUs << ','
                << row.visibleRspTaskCount << ','
                << row.visibleAiSetFrequencyUs << ','
                << row.visibleAiPushSamplesUs << ','
                << row.visibleAiFifoPopUs << ','
                << row.visibleDynarecRecompileCount << ','
                << row.visibleDynarecRecompileUs << ','
                << row.visibleDynarecInvalidateUs << ','
                << row.visibleDynarecFullInvalidateCount << ','
                << row.visibleDynarecRangeInvalidateCount << ','
                << row.visibleDynarecBlockInvalidateCount << ','
                << row.visibleDynarecVerifyDirtyCount << ','
                << row.visibleDynarecVerifyDirtyUs << ','
                << row.visibleDynarecGetAddrCount << ','
                << row.visibleDynarecGetAddrHtCount << ','
                << row.visibleDynarecGetAddr32Count << ','
                << row.visibleDynarecGetAddrUs << ','
                << row.visibleDynarecDynamicLinkerCount << ','
                << row.visibleDynarecDynamicLinkerDsCount << ','
                << row.visibleDynarecDynamicLinkerUs << ','
                << row.visibleCachedCodeFullInvalidateCount << ','
                << row.visibleCachedCodeRangeInvalidateCount << ','
                << row.visiblePifSyncCount << ','
                << row.visiblePifSyncUs << ','
                << row.visiblePifInputCallbackUs << ','
                << row.visiblePifControllerReads << ','
                << row.endTotalUs << ','
                << row.pendingSaveUs << ','
                << row.debugEndUs << ','
                << row.remoteDecisionWaitUs << ','
                << row.afterPresentWaitUs << ','
                << g_LobbyTiming.remoteDecisionShift.count() << ','
                << g_LobbyTiming.presentLead.count() << ','
                << row.visibleInputFrame << ','
                << row.sampledDelayFrames << ','
                << row.sampleToSwapUs
                << '\n';
        }
    }

    g_RmgkPacingTraceRows.clear();
    g_RmgkPacingTraceTotalRows = 0;
}

void rmgk_pacing_trace_reset()
{
    g_TraceLocalSamples.fill({});
    g_RmgkPacingTraceRows.clear();
    g_RmgkPacingTraceTotalRows = 0;
    g_RmgkPacingTraceActiveRow =
        kRmgkPacingTraceInvalidRow;
    g_RollbackPresentHookReturnValid = false;

    g_RmgkPacingTraceEnabled =
        CoreSettingsGetBoolValue(
            SettingsID::Rollback_PacingTrace);

    if (g_RmgkPacingTraceEnabled)
    {
        g_RmgkPacingTraceRows.reserve(
            kRmgkPacingTraceCapacity);
    }

    g_RmgkTraceFramesAhead = 0.0f;
    g_RmgkTraceTargetScale = 1.0;
    g_RmgkTraceInternalScale = 1.0;
    g_RmgkTraceClampedScale = 1.0;
    g_RmgkTracePacingMode = 0;
    g_RmgkTraceSampleFrame = 0;
}

void rmgk_pacing_trace_begin_frame(
    int events,
    int saves,
    int loads,
    int rollbackAdvances,
    int runaheadAdvances,
    int waitLoops,
    long long debugBeginUs,
    long long beginTotalUs,
    long long networkPollUs,
    long long pacingCalcUs,
    long long submitInputUs,
    long long updateSessionUs,
    long long latchInputUs,
    long long saveTotalUs,
    long long loadTotalUs,
    long long resimTotalUs,
    long long resimMaxUs,
    long long waitTotalUs,
    long long waitMaxUs,
    int visibleInputFrame,
    long long remoteDecisionWaitUs)
{
    g_RmgkPacingTraceActiveRow =
        kRmgkPacingTraceInvalidRow;
    g_RollbackPresentHookReturnValid = false;

    if (!g_RmgkPacingTraceEnabled)
    {
        return;
    }

    RmgkPacingTraceRow row;

    row.sequence = g_RmgkPacingTraceTotalRows;

    row.timestampUs = rmgk_pacing_trace_now_us();
    row.coreFrameBegin = CoreGetCurrentFrameCount();

    row.framesAhead = g_RmgkTraceFramesAhead;
    row.targetScale = g_RmgkTraceTargetScale;
    row.internalScale = g_RmgkTraceInternalScale;
    row.clampedScale = g_RmgkTraceClampedScale;
    row.pacingMode = g_RmgkTracePacingMode;
    row.sampleFrame = g_RmgkTraceSampleFrame;

    row.events = events;
    row.saves = saves;
    row.loads = loads;
    row.rollbackAdvances = rollbackAdvances;
    row.runaheadAdvances = runaheadAdvances;
    row.waitLoops = waitLoops;

    row.debugBeginUs = debugBeginUs;
    row.beginTotalUs = beginTotalUs;
    row.networkPollUs = networkPollUs;
    row.pacingCalcUs = pacingCalcUs;
    row.submitInputUs = submitInputUs;
    row.updateSessionUs = updateSessionUs;
    row.latchInputUs = latchInputUs;
    row.saveTotalUs = saveTotalUs;
    row.loadTotalUs = loadTotalUs;
    row.resimTotalUs = resimTotalUs;
    row.resimMaxUs = resimMaxUs;
    row.waitTotalUs = waitTotalUs;
    row.waitMaxUs = waitMaxUs;
    row.visibleInputFrame = visibleInputFrame;
    const auto& sample = g_TraceLocalSamples[static_cast<std::size_t>(visibleInputFrame) % g_TraceLocalSamples.size()];
    if (sample.frame == visibleInputFrame)
    {
        row.sampledDelayFrames = sample.delay;
        row.sampleCompleteUs = sample.completeUs;
    }
    row.remoteDecisionWaitUs = remoteDecisionWaitUs;

    // Fill the reserved buffer, then overwrite the oldest row.
    if (g_RmgkPacingTraceRows.size() < kRmgkPacingTraceCapacity)
    {
        g_RmgkPacingTraceRows.push_back(row);
        g_RmgkPacingTraceActiveRow = g_RmgkPacingTraceRows.size() - 1;
    }
    else
    {
        g_RmgkPacingTraceActiveRow =
            static_cast<std::size_t>(g_RmgkPacingTraceTotalRows % kRmgkPacingTraceCapacity);
        g_RmgkPacingTraceRows[g_RmgkPacingTraceActiveRow] = row;
    }
    ++g_RmgkPacingTraceTotalRows;
}

void rmgk_pacing_trace_end_frame(
    long long endTotalUs,
    long long pendingSaveUs,
    long long debugEndUs)
{
    if (!g_RmgkPacingTraceEnabled ||
        g_RmgkPacingTraceActiveRow ==
            kRmgkPacingTraceInvalidRow ||
        g_RmgkPacingTraceActiveRow >=
            g_RmgkPacingTraceRows.size())
    {
        return;
    }

    auto& row =
        g_RmgkPacingTraceRows[
            g_RmgkPacingTraceActiveRow];

    row.coreFrameEnd = CoreGetCurrentFrameCount();
    row.endTotalUs = endTotalUs;
    row.pendingSaveUs = pendingSaveUs;
    row.debugEndUs = debugEndUs;

    g_RmgkPacingTraceActiveRow =
        kRmgkPacingTraceInvalidRow;
}

// --- Spectate keyframe capture-and-hold (broadcaster side) ---
// The UI requests a keyframe; we snapshot the live frame's state, then HOLD it until
// the recording confirms that frame (flushes it to the krec, past the rollback
// horizon) with no rollback having touched frame <= it since the snapshot. Only then
// is it a state a spectator can restore and replay the confirmed krec from without
// desyncing. Although GekkoNet labels the save event as frame F, RMG deliberately
// defers that save until rollback_execute_end_frame, after frame F and its input have
// executed. The restored state's next controller input is therefore F+1. The krec
// record written for F has index recordingFrameCount()-1, so the tail must begin at
// that index + 1. Keeping this explicit prevents the original one-frame input shift.
constexpr int kKeyframeNextInputOffset = 1;
// Room for a full state: about 16.2 MiB with every kind of cartridge save, and
// the match's extra RAM on top.
constexpr size_t kKeyframeCapacity = 17u * 1024u * 1024u;
std::atomic<bool> g_GekkoKeyframeRequested{false};
bool g_GekkoKeyframePending = false;
int  g_GekkoKeyframePendingLiveFrame = -1; // the live frame F we snapshotted (confirm when flushed)
std::vector<unsigned char> g_GekkoKeyframePendingBuf;
std::mutex g_GekkoKeyframeReadyMutex;
bool g_GekkoKeyframeReady = false;
int  g_GekkoKeyframeReadyFrame = -1; // krec record consumed immediately after restore
std::vector<unsigned char> g_GekkoKeyframeReadyBuf;

// --- Save states asked for during a match (rmgk_gekko::request_user_save) ---
// Taken like a keyframe: a full state of a frame at that frame's save, written
// into a buffer made by the asking thread, so this thread only copies. It is
// held until every player's input through that frame has arrived
// (gekko_confirmed_frame, checked at the end of each frame, after the update's
// rollbacks have run), and taken again if a rollback to that frame or earlier
// comes first, so the file is never a guess. Unlike a keyframe it doesn't need
// the recording. Compressing and writing happen on another thread.
enum class UserSavePhase
{
    Idle,
    Armed, // has a buffer; takes the next frame saved
    Held,  // holds that frame's state until it's confirmed
};
std::mutex g_UserSaveMutex; // guards the request below, shared with other threads
std::atomic<bool> g_UserSaveRequested{false};
std::vector<unsigned char> g_UserSaveIncoming;
rmgk_gekko::UserSaveTaken g_UserSaveIncomingTaken = nullptr;
// emulation thread only
UserSavePhase g_UserSavePhase = UserSavePhase::Idle;
std::vector<unsigned char> g_UserSaveBuf;
rmgk_gekko::UserSaveTaken g_UserSaveTaken = nullptr;
int g_UserSaveFrame = -1;
int g_UserSaveLen = 0;

// Spectate keyframe divergence probe (diagnostic): once a keyframe is captured, log a
// content hash of the broadcaster's confirmed state for the keyframe frame and the next
// kSpectateProbeWindow frames, so they can be diffed against the spectator's replayed-
// state hashes (see Emulation.cpp) to find the first divergent frame. -1 = inactive.
constexpr int kSpectateProbeWindow = 30;
constexpr bool kSpectateProbeEnabled = false;
int g_GekkoSpectateProbeStartFrame = -1;
rmgk_gekko::InputProvider g_GekkoDebugInputProvider = nullptr;
rmgk_gekko::FrameCallback g_GekkoDebugBeginFrame = nullptr;
rmgk_gekko::FrameCallback g_GekkoDebugEndFrame = nullptr;
void* g_GekkoDebugUserData = nullptr;
int g_GekkoDebugFrameOutput = -1;
int g_GekkoSessionLocalDelay = 0;
int g_GekkoSessionPredictionWindow = 0;
#endif

int rmgk_gekko_core_input_callback(void* values, int size, int players)
{
    return rmgk_gekko::synchronize_input(values, size, players) ? 1 : 0;
}

#ifdef RMGK_HAVE_GEKKONET
std::string hex_input(uint32_t value)
{
    std::ostringstream stream;
    stream << "0x" << std::hex << std::setw(8) << std::setfill('0') << value;
    return stream.str();
}

void set_environment_value(const char* name, const std::string& value)
{
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

std::string make_rollback_log_prefix()
{
    static unsigned int sessionCounter = 0;

    const auto now = std::chrono::system_clock::now();
    const std::time_t nowTime = std::chrono::system_clock::to_time_t(now);
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) %
        std::chrono::seconds(1);
    std::tm localTime = {};

#ifdef _WIN32
    localtime_s(&localTime, &nowTime);
#else
    localtime_r(&nowTime, &localTime);
#endif

    std::ostringstream stream;
    stream << "rollback_"
           << std::put_time(&localTime, "%Y%m%d_%H%M%S")
           << "_"
           << std::setw(3) << std::setfill('0') << nowMs.count()
           << "_"
           << ++sessionCounter;
    return stream.str();
}

std::filesystem::path create_rollback_log_directory()
{
    std::error_code errorCode;
    std::filesystem::path directory = CoreGetLibraryDirectory() / "Logs";

    if (std::filesystem::is_directory(directory, errorCode) ||
        std::filesystem::create_directories(directory, errorCode))
    {
        return directory.make_preferred();
    }

    errorCode.clear();
    directory = "Logs";
    if (std::filesystem::is_directory(directory, errorCode) ||
        std::filesystem::create_directories(directory, errorCode))
    {
        return directory.make_preferred();
    }

    return std::filesystem::path();
}

void reset_rollback_log_session()
{
    g_GekkoLogDirectory = create_rollback_log_directory();
    g_GekkoLogPrefix = make_rollback_log_prefix();

    set_environment_value("RMGK_ROLLBACK_LOG_DIR", g_GekkoLogDirectory.string());
    set_environment_value("RMGK_ROLLBACK_LOG_PREFIX", g_GekkoLogPrefix);
}

std::filesystem::path get_gekko_log_path()
{
    if (g_GekkoLogPrefix.empty())
    {
        reset_rollback_log_session();
    }

    std::string filename = g_GekkoLogPrefix;
    filename += g_GekkoLocalPlayer == 2 ? "_gekko_client.log" : "_gekko_host.log";

    if (!g_GekkoLogDirectory.empty())
    {
        return g_GekkoLogDirectory / filename;
    }

    return std::filesystem::path(filename);
}

void reset_gekko_log()
{
    rmgk_pacing_trace_flush();
    reset_rollback_log_session();
    rmgk_pacing_trace_reset();
    reset_rollback_present_pacer();

    const char* logEnv = std::getenv("RMGK_GEKKO_LOG");
    g_GekkoLogEnabled = CoreSettingsGetBoolValue(SettingsID::Rollback_VerboseStats) ||
        (logEnv != nullptr && std::strcmp(logEnv, "0") != 0);
    const char* stallEnv = std::getenv("RMGK_GEKKO_STALL_LOG");
    g_GekkoStallLogEnabled = CoreSettingsGetBoolValue(SettingsID::Rollback_StallDiagnostics) ||
        (stallEnv != nullptr && std::strcmp(stallEnv, "0") != 0);
    const char* frameTimeEnv = std::getenv("RMGK_FRAMETIME_LOG");
    const bool frameTimeLog = frameTimeEnv != nullptr && std::strcmp(frameTimeEnv, "1") == 0;
    // A match report has the stall lines and frame times too, but doesn't leave a log behind.
    g_GekkoLogForReportOnly = !g_GekkoLogEnabled && !g_GekkoStallLogEnabled && !frameTimeLog;
    g_GekkoLogInReport = false;
    g_GekkoStallLogEnabled = g_GekkoStallLogEnabled || rmgk_matchreport::wanted();
    g_FrameTime = FrameTimeLog{};
    g_FrameTime.enabled = rmgk_matchreport::wanted() || frameTimeLog;
    g_GekkoStallReported = false;

    // Frame-pacing model, cached per session regardless of logging (this runs
    // before the early-out below). Smooth (asymmetric) is the only supported
    // model now — the UI selector is gone and the persisted Rollback_PacingMode
    // setting is ignored, so stale configs and room-sync writes are inert.
    // RMGK_GEKKO_PACING_MODE=0 survives as a dev-only A/B override for the old
    // symmetric model.
    const char* pacingEnv = std::getenv("RMGK_GEKKO_PACING_MODE");
    g_GekkoPacingMode = (pacingEnv != nullptr &&
            std::atoi(pacingEnv) == static_cast<int>(GekkoPacingMode::Symmetric))
        ? GekkoPacingMode::Symmetric
        : GekkoPacingMode::Asymmetric;

    if (!g_GekkoLogEnabled && !g_GekkoStallLogEnabled)
    {
        g_GekkoLogFrames = 0;
        g_GekkoLastSubmittedInput = 0xffffffffu;
        g_GekkoLastLatchedInput.clear();
        g_GekkoWaitingLoops = 0;
        g_GekkoLocalInputLogRepeats = 0;
        g_GekkoPacingLogFrames = 0;
        g_GekkoSpeedScale = 1.0;
        g_GekkoTimesyncSampleCounter = 0;
        g_GekkoTimesyncTargetScale = 1.0;
        g_GekkoLastLoadStateUs = 0;
        g_GekkoLastSaveStateUs = 0;
        g_GekkoLastRunFrameUs = 0;
        g_GekkoLastPendingSaveUs = 0;
        return;
    }

    std::lock_guard<std::mutex> lock(g_GekkoLogMutex);
    const std::filesystem::path path = get_gekko_log_path();
    g_GekkoLogFile = path;
    rmgk_logwriter::create(path);
    rmgk_logwriter::append(path, "RMG-K GekkoNet log (verbose=" + std::to_string(g_GekkoLogEnabled ? 1 : 0) +
        " stall_only=" + std::to_string((g_GekkoStallLogEnabled && !g_GekkoLogEnabled) ? 1 : 0) + ")\n");
    g_GekkoLogFrames = 0;
    g_GekkoLastSubmittedInput = 0xffffffffu;
    g_GekkoLastLatchedInput.clear();
    g_GekkoWaitingLoops = 0;
    g_GekkoLocalInputLogRepeats = 0;
    g_GekkoPacingLogFrames = 0;
    g_GekkoSpeedScale = 1.0;
    g_GekkoTimesyncSampleCounter = 0;
    g_GekkoTimesyncTargetScale = 1.0;
    g_GekkoLastLoadStateUs = 0;
    g_GekkoLastSaveStateUs = 0;
    g_GekkoLastRunFrameUs = 0;
    g_GekkoLastPendingSaveUs = 0;
}

void close_gekko_log()
{
    if (g_GekkoLogForReportOnly)
    {
        // The report takes the log with it, so nothing may follow.
        g_GekkoStallLogEnabled = false;
        g_FrameTime.enabled = false;
    }
    std::lock_guard<std::mutex> lock(g_GekkoLogMutex);
    if (!g_GekkoLogFile.empty())
    {
        // Without a match there's no report, and nothing else would take the log.
        if (g_GekkoLogForReportOnly && !g_GekkoLogInReport)
        {
            rmgk_logwriter::discard(g_GekkoLogFile);
        }
        else
        {
            rmgk_logwriter::close(g_GekkoLogFile);
        }
        g_GekkoLogFile.clear();
    }
}

void append_gekko_log_line(const std::string& message)
{
    std::lock_guard<std::mutex> lock(g_GekkoLogMutex);
    const std::filesystem::path path = get_gekko_log_path();
    // The name follows the local port, which a port swap changes.
    if (path != g_GekkoLogFile)
    {
        if (!g_GekkoLogFile.empty())
        {
            rmgk_logwriter::close(g_GekkoLogFile);
        }
        g_GekkoLogFile = path;
    }
    rmgk_logwriter::append(path,
        "core_frame=" + std::to_string(CoreGetCurrentFrameCount()) + " " + message + "\n");
}

void write_gekko_log(const std::string& message)
{
    if (!g_GekkoLogEnabled)
    {
        return;
    }

    append_gekko_log_line(message);
}

void write_frametime_log(const std::string& message)
{
    if (g_FrameTime.enabled)
    {
        append_gekko_log_line(message);
    }
}

// Stall-diagnostics writer: fires when EITHER verbose logging or the lightweight
// stall-only toggle is on, so stall records show up in both modes (and in the
// stall-only mode they are the only thing written).
void write_gekko_stall_log(const std::string& message)
{
    if (!g_GekkoLogEnabled && !g_GekkoStallLogEnabled)
    {
        return;
    }

    append_gekko_log_line(message);
}

#ifdef RMGK_HAVE_P2P_TRANSPORT
void p2p_adapter_send(GekkoNetAddress* addr, const char* data, int length)
{
    (void)addr;
    if (!p2p_rollback_transport_send(data, length) && g_GekkoLogEnabled)
    {
        write_gekko_log("p2p_adapter_send result=fail");
    }
}

GekkoNetResult** p2p_adapter_receive(int* length)
{
    g_GekkoP2PAdapterResults.clear();
    if (length == nullptr)
    {
        return g_GekkoP2PAdapterResults.data();
    }

    for (;;)
    {
        char data[2048];
        char addr[128];
        const int dataLen = p2p_rollback_transport_receive(data, static_cast<int>(sizeof(data)), addr, static_cast<int>(sizeof(addr)));
        if (dataLen <= 0)
        {
            break;
        }

        const char* resultAddr = g_GekkoP2PRemoteAddress.empty() ? addr : g_GekkoP2PRemoteAddress.c_str();
        const size_t addrLen = std::strlen(resultAddr);
        if (addrLen == 0)
        {
            break;
        }

        GekkoNetResult* result = reinterpret_cast<GekkoNetResult*>(std::malloc(sizeof(*result)));
        if (result == nullptr)
        {
            break;
        }

        result->addr.data = std::malloc(addrLen);
        result->data = std::malloc(static_cast<size_t>(dataLen));
        if (result->addr.data == nullptr || result->data == nullptr)
        {
            std::free(result->addr.data);
            std::free(result->data);
            std::free(result);
            break;
        }

        result->addr.size = static_cast<unsigned int>(addrLen);
        std::memcpy(result->addr.data, resultAddr, addrLen);
        result->data_len = static_cast<unsigned int>(dataLen);
        std::memcpy(result->data, data, static_cast<size_t>(dataLen));
        g_GekkoP2PAdapterResults.push_back(result);
    }

    *length = static_cast<int>(g_GekkoP2PAdapterResults.size());
    return g_GekkoP2PAdapterResults.data();
}

void p2p_adapter_free(void* data)
{
    std::free(data);
}

GekkoNetAdapter g_GekkoP2PAdapter{
    p2p_adapter_send,
    p2p_adapter_receive,
    p2p_adapter_free
};
#endif

// ── n02-style shared transport ───────────────────────────────────────
// The lobby's anchor socket, adopted for the duration of a lobby session so
// the port and its NAT mappings never change hands (n02 keeps one k_socket
// alive for lobby and game alike; this is that model). The descriptor is
// borrowed from Qt on the UI thread and used for sendto/recvfrom here on the
// emulation thread — concurrent use of one UDP socket from two threads is
// well-defined, and the lobby side stops *reading* while a session runs so
// datagrams are never stolen from GekkoNet (the same reader-discipline n02
// uses between p2p_step and p2p_modify_play_values).
#ifdef _WIN32
using ExtSocket = SOCKET;
constexpr ExtSocket kExtSocketNone = INVALID_SOCKET;
#else
using ExtSocket = int;
constexpr ExtSocket kExtSocketNone = -1;
#endif
static std::atomic<ExtSocket> g_GekkoExternalSocket{kExtSocketNone};
// True while the CURRENT session runs on the adopted socket (latched at
// start_lobby_session so a mid-session clear can't strand the adapter).
static bool g_GekkoUsingExternalSocket = false;
static bool g_GekkoUsingIceAdapter = false;
static std::vector<GekkoNetResult*> g_GekkoExtResults;

static void ext_adapter_send(GekkoNetAddress* addr, const char* data, int length)
{
    const ExtSocket fd = g_GekkoExternalSocket.load();
    if (fd == kExtSocketNone || addr == nullptr || addr->data == nullptr)
    {
        return;
    }
    // Address arrives as an "ip:port" string, same contract as the default
    // asio adapter (see STOE in gekkonet.cpp).
    const std::string endpoint(reinterpret_cast<const char*>(addr->data), addr->size);
    const std::string::size_type colon = endpoint.rfind(':');
    if (colon == std::string::npos)
    {
        return;
    }
    sockaddr_in out{};
    out.sin_family = AF_INET;
    out.sin_port = htons(static_cast<unsigned short>(std::atoi(endpoint.c_str() + colon + 1)));
    if (inet_pton(AF_INET, endpoint.substr(0, colon).c_str(), &out.sin_addr) != 1)
    {
        return;
    }
    sendto(fd, data, length, 0, reinterpret_cast<const sockaddr*>(&out), sizeof(out));
}

static GekkoNetResult** ext_adapter_receive(int* length)
{
    g_GekkoExtResults.clear();
    if (length == nullptr)
    {
        return g_GekkoExtResults.data();
    }
    const ExtSocket fd = g_GekkoExternalSocket.load();
    if (fd == kExtSocketNone)
    {
        *length = 0;
        return g_GekkoExtResults.data();
    }

    for (;;)
    {
        char buffer[2048];
        sockaddr_in from{};
#ifdef _WIN32
        int fromLen = static_cast<int>(sizeof(from));
#else
        socklen_t fromLen = sizeof(from);
#endif
        const int received = static_cast<int>(recvfrom(fd, buffer, static_cast<int>(sizeof(buffer)), 0,
                                                       reinterpret_cast<sockaddr*>(&from), &fromLen));
        if (received <= 0)
        {
            break; // WOULDBLOCK / no more datagrams (socket is non-blocking)
        }

        // Lobby traffic (anchor keepalive acks, ping probes) shares this
        // socket and is RMGK-magic prefixed; it isn't GekkoNet's to parse.
        if (received >= 4 && std::memcmp(buffer, "RMGK", 4) == 0)
        {
            continue;
        }

        char addrText[INET_ADDRSTRLEN] = {};
        if (inet_ntop(AF_INET, &from.sin_addr, addrText, sizeof(addrText)) == nullptr)
        {
            continue;
        }
        const std::string endpoint = std::string(addrText) + ":" + std::to_string(ntohs(from.sin_port));

        GekkoNetResult* result = reinterpret_cast<GekkoNetResult*>(std::malloc(sizeof(*result)));
        if (result == nullptr)
        {
            break;
        }
        result->addr.data = std::malloc(endpoint.size());
        result->data = std::malloc(static_cast<size_t>(received));
        if (result->addr.data == nullptr || result->data == nullptr)
        {
            std::free(result->addr.data);
            std::free(result->data);
            std::free(result);
            break;
        }
        result->addr.size = static_cast<unsigned int>(endpoint.size());
        std::memcpy(result->addr.data, endpoint.data(), endpoint.size());
        result->data_len = static_cast<unsigned int>(received);
        std::memcpy(result->data, buffer, static_cast<size_t>(received));
        g_GekkoExtResults.push_back(result);
    }

    *length = static_cast<int>(g_GekkoExtResults.size());
    return g_GekkoExtResults.data();
}

static void ext_adapter_free(void* data_ptr)
{
    std::free(data_ptr);
}

static GekkoNetAdapter g_GekkoExternalAdapter{
    ext_adapter_send,
    ext_adapter_receive,
    ext_adapter_free
};

#ifdef NETPLAY
static std::vector<GekkoNetResult*> g_GekkoIceResults;
static std::uint64_t g_LobbyMatchId = 0;
// The channel this session's packets use, and the previous session's: its
// stragglers are dropped instead of piling up unread.
static LobbyIceChannel g_GekkoIceChannel = LobbyIceChannel::Gekko;
static LobbyIceChannel g_GekkoIceStaleChannel = LobbyIceChannel::Gekko;

static std::uint64_t ice_user_id(const GekkoNetAddress* addr)
{
    if (addr == nullptr || addr->data == nullptr)
        return 0;
    const std::string value(reinterpret_cast<const char*>(addr->data), addr->size);
    constexpr const char* prefix = "ice:";
    if (value.rfind(prefix, 0) != 0)
        return 0;
    try
    {
        return std::stoull(value.substr(std::char_traits<char>::length(prefix)));
    }
    catch (...)
    {
        return 0;
    }
}

static void ice_adapter_send(GekkoNetAddress* addr, const char* data, int length)
{
    const std::uint64_t userId = ice_user_id(addr);
    if (userId == 0 || length < 0 ||
        !LobbyIce::send(userId, g_GekkoIceChannel, data, static_cast<std::size_t>(length)))
    {
        if (g_GekkoLogEnabled)
            write_gekko_log("ice_adapter_send result=fail");
    }
}

static GekkoNetResult** ice_adapter_receive(int* length)
{
    g_GekkoIceResults.clear();
    if (length == nullptr)
        return g_GekkoIceResults.data();

    LobbyButtonHints::receive(gekko_current_frame(g_GekkoSession));
    if (g_GekkoIceStaleChannel != g_GekkoIceChannel)
        LobbyIce::take_packets(g_GekkoIceStaleChannel);
    for (LobbyIcePacket& packet : LobbyIce::take_packets(g_GekkoIceChannel))
    {
        const std::string endpoint = "ice:" + std::to_string(packet.peerUserId);
        GekkoNetResult* result = static_cast<GekkoNetResult*>(std::malloc(sizeof(*result)));
        if (result == nullptr)
            break;
        result->addr.data = std::malloc(endpoint.size());
        result->data = std::malloc(packet.data.size());
        if (result->addr.data == nullptr || (result->data == nullptr && !packet.data.empty()))
        {
            std::free(result->addr.data);
            std::free(result->data);
            std::free(result);
            break;
        }
        result->addr.size = static_cast<unsigned int>(endpoint.size());
        std::memcpy(result->addr.data, endpoint.data(), endpoint.size());
        result->data_len = static_cast<unsigned int>(packet.data.size());
        if (!packet.data.empty())
            std::memcpy(result->data, packet.data.data(), packet.data.size());
        g_GekkoIceResults.push_back(result);
    }
    *length = static_cast<int>(g_GekkoIceResults.size());
    return g_GekkoIceResults.data();
}

static void ice_adapter_free(void* data)
{
    std::free(data);
}

static GekkoNetAdapter g_GekkoIceAdapter{
    ice_adapter_send,
    ice_adapter_receive,
    ice_adapter_free
};
#endif

const char* gekko_session_event_name(GekkoSessionEventType type)
{
    switch (type)
    {
    case GekkoPlayerSyncing: return "player_syncing";
    case GekkoPlayerConnected: return "player_connected";
    case GekkoPlayerDisconnected: return "player_disconnected";
    case GekkoSessionStarted: return "session_started";
    case GekkoSpectatorPaused: return "spectator_paused";
    case GekkoSpectatorUnpaused: return "spectator_unpaused";
    case GekkoDesyncDetected: return "desync_detected";
    default: return "unknown";
    }
}

const char* gekko_game_event_name(GekkoGameEventType type)
{
    switch (type)
    {
    case GekkoAdvanceEvent: return "advance";
    case GekkoSaveEvent: return "save";
    case GekkoLoadEvent: return "load";
    default: return "unknown";
    }
}

// desync_detected lines a session writes in the stall log; the rest are only
// counted (a desync repeats on every checked frame after it).
constexpr int kDesyncLogLines = 10;
int g_GekkoDesyncEvents = 0;

// The port of a remote player's GekkoNet handle, 0 if there is none.
int port_of_handle(int handle)
{
    for (size_t i = 0; i < g_GekkoPlayerHandles.size(); i++)
    {
        if (g_GekkoPlayerHandles[i] == handle)
        {
            return static_cast<int>(i) + 1;
        }
    }
    return 0;
}

void log_session_events()
{
    if (!g_GekkoLogEnabled && !g_GekkoStallLogEnabled && !rmgk_statelog::active())
    {
        return;
    }

    int count = 0;
    GekkoSessionEvent** events = gekko_session_events(g_GekkoSession, &count);
    for (int i = 0; i < count; i++)
    {
        GekkoSessionEvent* event = events[i];
        if (event == nullptr)
        {
            continue;
        }
        const bool desync = event->type == GekkoDesyncDetected;
        if (desync)
        {
            const int player = port_of_handle(event->data.desynced.remote_handle);
            if (rmgk_statelog::on_difference(player, event->data.desynced.frame,
                    event->data.desynced.local_checksum, event->data.desynced.remote_checksum))
            {
                CoreSendStateCallback(CoreStateCallbackType::NetplayDesync, player);
            }
            // 0: that side didn't check this frame.
            if (event->data.desynced.local_checksum == 0 || event->data.desynced.remote_checksum == 0)
            {
                continue;
            }
            // Not a desync by itself, and the match report counts them.
            if (rmgk_statelog::active() &&
                rmgk_statelog::only_memory(event->data.desynced.local_checksum, event->data.desynced.remote_checksum))
            {
                continue;
            }
            ++g_GekkoDesyncEvents;
        }
        else if (event->type == GekkoPlayerDisconnected)
        {
            rmgk_statelog::on_left(port_of_handle(event->data.disconnected.handle));
        }
        // Only desyncs go to the stall log too, the first kDesyncLogLines of them.
        if (!g_GekkoLogEnabled && (!desync || g_GekkoDesyncEvents > kDesyncLogLines))
        {
            continue;
        }

        std::ostringstream stream;
        stream << "event name=" << gekko_session_event_name(event->type);
        switch (event->type)
        {
        case GekkoPlayerSyncing:
            stream << " handle=" << event->data.syncing.handle
                   << " count=" << static_cast<int>(event->data.syncing.current)
                   << " total=" << static_cast<int>(event->data.syncing.max);
            break;
        case GekkoPlayerConnected:
            stream << " handle=" << event->data.connected.handle;
            break;
        case GekkoPlayerDisconnected:
            stream << " handle=" << event->data.disconnected.handle;
            break;
        case GekkoDesyncDetected:
            stream << " frame=" << event->data.desynced.frame
                   << " remote_handle=" << event->data.desynced.remote_handle
                   << " local_checksum=" << event->data.desynced.local_checksum
                   << " remote_checksum=" << event->data.desynced.remote_checksum
                   << " count=" << g_GekkoDesyncEvents;
            if (g_GekkoDesyncEvents == kDesyncLogLines && !g_GekkoLogEnabled)
                stream << " further=counted_only";
            break;
        default:
            break;
        }
        if (desync)
            write_gekko_stall_log(stream.str());
        else
            write_gekko_log(stream.str());
    }
}

// How many desyncs the session saw past the ones it wrote out.
void log_desync_summary()
{
    if (g_GekkoDesyncEvents > kDesyncLogLines && !g_GekkoLogEnabled)
    {
        std::ostringstream stream;
        stream << "desync_detected_summary events=" << g_GekkoDesyncEvents << " logged=" << kDesyncLogLines;
        write_gekko_stall_log(stream.str());
    }
    g_GekkoDesyncEvents = 0;
}

// What report_waits has told the match report so far.
std::array<long long, 4> g_ReportedWaitUs{}, g_ReportedSilentUs{};

// Players on one PC have the same lobby identity or address.
int count_remote_pcs(const LobbyRemotePeer* remotes, int numRemotes)
{
    int count = 0;
    for (int i = 0; i < numRemotes; i++)
    {
        const auto samePc = [&](const LobbyRemotePeer& other) {
            return other.userId == remotes[i].userId && other.ip == remotes[i].ip && other.port == remotes[i].port;
        };
        count += std::none_of(remotes, remotes + i, samePc) ? 1 : 0;
    }
    return count;
}

// A match that gets a report (see rmgk_matchreport.hpp) starts here, on every
// way a netplay session can start.
void report_match_started(bool direct, bool lateJoiner, int players, int localPlayers, int otherPcs, int localDelay,
    int predictionWindow)
{
    if (!rmgk_matchreport::wanted())
    {
        return;
    }
    get_gekko_log_path(); // makes the folder and the prefix if there are none
    g_ReportedWaitUs = {};
    g_ReportedSilentUs = {};
    rmgk_matchreport::Match match;
    match.logDirectory = g_GekkoLogDirectory.empty() ? std::filesystem::path(".") : g_GekkoLogDirectory;
    match.logPrefix = g_GekkoLogPrefix;
    match.keepLog = !g_GekkoLogForReportOnly;
    match.direct = direct;
    match.lateJoiner = lateJoiner;
    match.frameRate = g_RollbackPresentBaseHz;
    match.localPlayer = g_GekkoLocalPlayer;
    match.localPlayers = localPlayers;
    match.players = players;
    match.otherPcs = otherPcs;
    match.localDelay = localDelay;
    match.predictionWindow = predictionWindow;
    rmgk_statelog::begin(rmgk_matchreport::states_file(match));
    match.states = rmgk_statelog::active();
    rmgk_matchreport::begin(match);
    g_GekkoLogInReport = rmgk_matchreport::running();
    if (!g_GekkoLogInReport)
    {
        rmgk_statelog::end();
    }
}

// How long this PC waited for each port's player, in the session that ends.
void report_waits()
{
    RollbackLagTotals totals = g_LagMeter.match;
    totals.add(g_LagMeter.current);
    for (size_t i = 0; i < g_ReportedWaitUs.size(); i++)
    {
        const long long waitUs = totals.waitOnSlotUs[i] - g_ReportedWaitUs[i];
        const long long silentUs = totals.silentOnSlotUs[i] - g_ReportedSilentUs[i];
        if (waitUs > 0)
        {
            rmgk_matchreport::event("waited_for", std::to_string(std::max(0, g_GekkoSessionEpoch.load())) + " " +
                std::to_string(i + 1) + " " + std::to_string(waitUs) + " " + std::to_string(silentUs));
        }
        g_ReportedWaitUs[i] = totals.waitOnSlotUs[i];
        g_ReportedSilentUs[i] = totals.silentOnSlotUs[i];
    }
}

void report_match_ended()
{
    if (!rmgk_matchreport::running())
    {
        return;
    }
    rmgk_statelog::end();
    RollbackLagTotals totals = g_LagMeter.match;
    totals.add(g_LagMeter.current);
    std::ostringstream stream;
    stream << totals.seconds << ' ' << totals.frames << ' ' << totals.timedFrames << ' ' << totals.slowFrames << ' '
           << totals.hitches << ' ' << totals.localHitches << ' ' << totals.busyUs << ' ' << totals.busyMaxUs << ' '
           << totals.waitUs << ' ' << totals.longestWaitUs << ' ' << totals.rollbacks << ' ' << totals.rollbackFrames << ' '
           << totals.maxRollbackFrames << ' ' << (g_LagMeter.freezeLines + g_LagMeter.freezesSkipped) << ' '
           << g_LagMeter.freezeMaxUs;
    rmgk_matchreport::event("totals", stream.str());
    report_waits();
    rmgk_matchreport::event("swap", g_SwapBlock.blocked
        ? "off in RMG-K, but the graphics driver waits for the screen or limits the frame rate"
        : "off");
    rmgk_matchreport::end();
}

// Before gekko_start: a session saves delta states unless the graphics plugin
// writes RDRAM where the core can't see it, or this machine can't track RDRAM
// writes. GekkoNet's buffers are sized for that format. The
// spectate probe hashes the states themselves, so it needs full ones.
void configure_gekko_state_storage(GekkoConfig& config)
{
    CoreRollbackStopDeltaSaves();
    std::string fullReason;
    if (kSpectateProbeEnabled)
    {
        fullReason = "the spectate probe needs full states";
    }
    else if (!CorePluginsGfxRdramWritesTracked())
    {
        CorePlugin gfx;
        fullReason = "graphics plugin " +
            (CorePluginsGetCurrent(CorePluginType::Gfx, gfx) ? gfx.File : std::string("(none)")) +
            " can write RDRAM where write tracking doesn't see it";
    }
    else if (!CoreRollbackStartDeltaSaves(kGekkoMaxPredictionWindow + 1))
    {
        fullReason = "RDRAM writes can't be tracked on this machine";
    }
    g_GekkoDeltaSaves = fullReason.empty();
    g_GekkoStateCapacity = (g_GekkoDeltaSaves ? kGekkoDeltaStateCapacity : kGekkoFullStateCapacity) +
        CoreGetNetplayExtraRam() + CoreGetSessionMempakStateBytes();
    config.state_size = g_GekkoStateCapacity;
    std::ostringstream stream;
    stream << "state_storage delta=" << (g_GekkoDeltaSaves ? 1 : 0) << " capacity=" << g_GekkoStateCapacity;
    if (!g_GekkoDeltaSaves)
    {
        stream << " reason=\"" << fullReason << "\"";
        CoreAddCallbackMessage(CoreDebugMessageType::Info, "Rollback saves full states: " + fullReason);
    }
    write_gekko_stall_log(stream.str());
}

// A save state asked for during the match goes to the asker's thread, or
// (frame -1) its buffer goes back because the match ended first.
void user_save_finish(int frame)
{
    const rmgk_gekko::UserSaveTaken taken = g_UserSaveTaken;
    const int len = frame >= 0 ? g_UserSaveLen : 0;
    g_UserSavePhase = UserSavePhase::Idle;
    g_UserSaveTaken = nullptr;
    g_UserSaveFrame = -1;
    g_UserSaveLen = 0;
    if (taken != nullptr)
    {
        taken(g_UserSaveBuf, len, frame);
    }
    g_UserSaveBuf.clear();
}

// At a frame's save: an asked-for save state takes this frame. It costs a
// copy of the state into memory made beforehand (a couple of milliseconds),
// like a keyframe; the full save only reads the machine, so it can't disturb
// the rollback.
void user_save_capture(int frame)
{
    if (g_UserSavePhase == UserSavePhase::Idle)
    {
        if (!g_UserSaveRequested.load(std::memory_order_acquire))
        {
            return;
        }
        std::lock_guard<std::mutex> lock(g_UserSaveMutex);
        g_UserSaveBuf.swap(g_UserSaveIncoming);
        g_UserSaveTaken = g_UserSaveIncomingTaken;
        g_UserSaveIncomingTaken = nullptr;
        g_UserSaveRequested.store(false, std::memory_order_relaxed);
        g_UserSavePhase = UserSavePhase::Armed;
    }
    if (g_UserSavePhase != UserSavePhase::Armed || frame < 0)
    {
        return;
    }

    CoreRollbackState fullState{};
    const bool captured = !g_UserSaveBuf.empty() &&
        CoreRollbackSaveFullStateInto(fullState, g_UserSaveBuf.data(),
            static_cast<int>(std::min<size_t>(g_UserSaveBuf.size(), INT_MAX)), frame) &&
        fullState.buffer == g_UserSaveBuf.data() && fullState.len > 0 &&
        static_cast<size_t>(fullState.len) <= g_UserSaveBuf.size();
    if (!captured)
    {
        write_gekko_stall_log("user_save result=fail reason=capture");
        user_save_finish(-1);
        return;
    }
    g_UserSaveFrame = frame;
    g_UserSaveLen = fullState.len;
    g_UserSavePhase = UserSavePhase::Held;
    if (g_GekkoLogEnabled)
    {
        std::ostringstream stream;
        stream << "user_save snapshot frame=" << frame << " len=" << fullState.len;
        write_gekko_log(stream.str());
    }
}

// A rollback to the held frame or earlier redoes it: take it again.
void user_save_on_load(int loadFrame)
{
    if (g_UserSavePhase == UserSavePhase::Held && loadFrame <= g_UserSaveFrame)
    {
        g_UserSavePhase = UserSavePhase::Armed;
        write_gekko_log("user_save discarded reason=rollback");
    }
}

// After a frame's update has run its rollbacks: once every player's input
// through the held frame has arrived, nothing can change it.
void user_save_check_confirmed()
{
    if (g_UserSavePhase == UserSavePhase::Held && g_GekkoSession != nullptr &&
        gekko_confirmed_frame(g_GekkoSession) >= g_UserSaveFrame)
    {
        if (g_GekkoLogEnabled)
        {
            std::ostringstream stream;
            stream << "user_save confirmed frame=" << g_UserSaveFrame
                   << " confirmed_frame=" << gekko_confirmed_frame(g_GekkoSession);
            write_gekko_log(stream.str());
        }
        user_save_finish(g_UserSaveFrame);
    }
}

// Function types of the frame buffer read detector (core) and the graphics
// plugin's copy functions, used by lockstep below.
namespace lockapi
{
using ArmFn = int (*)(const uint32_t*, int);
using DisarmFn = void (*)(void);
using TakeStatsFn = int (*)(long long*, int, uint32_t*, int);
using MainBuffersFn = int (*)(unsigned int*, int);
using ReapFn = void (*)();
using AddCopyFn = int (*)(unsigned int, unsigned int, unsigned int, unsigned int, unsigned int, unsigned int, int);
using SnapshotSourcesFn = int (*)();
using ViewFn = int (*)(const unsigned char**, const unsigned char**);
using SetViewFn = void (*)(const unsigned char*, const unsigned char*, int);

constexpr int kMaxBuffers = 16;
} // namespace lockapi

// ---- Lockstep frame buffer copies (RMGK_FBLOCK=1 with RMGK_FBSPLIT=1) ----
// The core watches the main colour buffers during shown frames, learns the game loads behind
// the reads at their first read and journals the copies they make (fblock.c, log in
// RMGK_FBLOCK_LOG). The journal's rectangles become copies the plugin draws from a snapshot of
// the picture, never RDRAM bytes.
namespace fblock
{
using FrameBeginFn = void (*)(int);
using FrameEndFn = int (*)(void);
using TakeRectsFn = int (*)(int*, uint32_t*, int);
TakeRectsFn g_TakeRects = nullptr;
using WrotePagesFn = int (*)(uint32_t*, int);
using CpuWroteFn = void (*)(const unsigned int*, int);
WrotePagesFn g_WrotePages = nullptr;
CpuWroteFn g_CpuWrote = nullptr;
lockapi::AddCopyFn g_AddCopy = nullptr;
// a part of a lock image (RmgkGfxLockAddImagePart): source buffer, image base, x, y, width, rows, flags
using AddImagePartFn = int (*)(unsigned int, unsigned int, unsigned int, unsigned int, unsigned int, unsigned int, int);
AddImagePartFn g_AddImagePart = nullptr;
using UncoverFn = void (*)(unsigned int, unsigned int);
UncoverFn g_Uncover = nullptr;
using StampFn = void (*)(unsigned int);
StampFn g_Stamp = nullptr;
// lock images handed to the plugin: (source buffer start, image base)
std::set<std::pair<uint32_t, uint32_t>> g_Images;
lockapi::SnapshotSourcesFn g_SnapshotSources = nullptr;
int g_Frame = -1;                      // the shown frame
std::FILE* g_Log = nullptr;
// what was handed to the plugin per destination: frame, source, length, rows, strides
std::map<uint32_t, std::array<uint32_t, 6>> g_Drawn;
// provenance: a record refused below goes to the plugin's provenance map (RmgkProvAdd, may be absent);
// what was sent per destination, so a rollback re-run's same record is not sent (snapshotted) again
using ProvAddFn = unsigned int (*)(unsigned int, unsigned int, unsigned int, unsigned int, unsigned int, int, int);
ProvAddFn g_ProvAdd = nullptr;
using ProvStatsFn = void (*)(unsigned int*, int);
ProvStatsFn g_ProvStats = nullptr;
std::map<uint32_t, std::array<uint32_t, 6>> g_ProvSent;
// list-start delivery: the core calls dl_start() before a shown frame's display list when the journal
// gained records (RmgkLockSetDListHook, may be absent); what it drew or sent to the map, per destination
// (the 7 words), so the frame end keeps those and withdraws the ones its frame-end check dropped
using DListHookFn = void (*)(void);
using SetDListHookFn = void (*)(DListHookFn);
SetDListHookFn g_SetDListHook = nullptr;
using RunDrawsFn = void (*)(int);
RunDrawsFn g_RunDraws = nullptr;    // the core delivers at list starts in a hidden frame too
std::map<uint32_t, std::array<uint32_t, 7>> g_Mid;
void dl_start();
// store-site learning (draw records): the core's store gate from the plugin's per-game ini
// answer (RmgkSplitStoreGate), set before the session starts; the core's draw hook has the plugin take
// the records (RmgkGfxLockTakeDraws) before a shown list and before UpdateScreen. All may be absent.
SetDListHookFn g_SetDrawHook = nullptr;
DListHookFn g_TakeDraws = nullptr;
void set_store_gate(bool lockstep)
{
    const auto gateFn = reinterpret_cast<void (*)(int)>(
        CoreGetLibrarySymbol((CoreLibraryHandle)m64p::Core.GetHandle(), "RmgkLockStoreGate"));
    const auto iniFn = reinterpret_cast<int (*)(void)>(CorePluginsGetGfxSymbol("RmgkSplitStoreGate"));
    g_SetDrawHook = reinterpret_cast<SetDListHookFn>(
        CoreGetLibrarySymbol((CoreLibraryHandle)m64p::Core.GetHandle(), "RmgkLockSetDrawHook"));
    g_TakeDraws = reinterpret_cast<DListHookFn>(CorePluginsGetGfxSymbol("RmgkGfxLockTakeDraws"));
    const bool on = lockstep && gateFn != nullptr && iniFn != nullptr && g_SetDrawHook != nullptr && g_TakeDraws != nullptr &&
                    iniFn() != 0;
    if (gateFn != nullptr)
    {
        gateFn(on ? 1 : 0);
    }
    if (g_SetDrawHook != nullptr)
    {
        g_SetDrawHook(on ? g_TakeDraws : nullptr);
    }
}
// refused rectangles, tried again on the next shown frames (the picture may hold
// the source then: a buffer not yet listed, a size change); 7 words and tries left
constexpr int kRetryFrames = 8;
std::vector<std::pair<std::array<uint32_t, 7>, int>> g_Retry;

long long g_CopiesAdded = 0, g_CopiesKept = 0, g_CopiesRefused = 0;

void log_line(const std::string& line)
{
    if (g_Log != nullptr)
    {
        std::fprintf(g_Log, "%s\n", line.c_str());
        std::fflush(g_Log);
    }
}
int g_State = -1;    // -1 unknown, 0 off, 1 on
FrameBeginFn g_FrameBegin = nullptr;
FrameEndFn g_FrameEnd = nullptr;
FrameBeginFn g_RunFrame = nullptr;
using SessionFn = void (*)(int, int);
SessionFn g_Session = nullptr;
using HorizonFn = void (*)(int);
HorizonFn g_Horizon = nullptr;
int g_HorizonNow = 0;
// offline play and replay playback: no GekkoNet session, no saves, no cold start;
// the core's frame callback ends each shown frame and arms the next
bool g_Offline = false;
lockapi::ArmFn g_Arm = nullptr;
lockapi::DisarmFn g_Disarm = nullptr;
lockapi::TakeStatsFn g_TakeStats = nullptr;
lockapi::MainBuffersFn g_MainBuffers = nullptr;
lockapi::ReapFn g_Reap = nullptr;
lockapi::SetViewFn g_SetView = nullptr;
const unsigned char* g_Armed = nullptr;
const unsigned char* g_Shadow = nullptr;
int g_Pages = 0;
bool g_ViewOn = false;

void reset();

bool enabled()
{
    if (g_State >= 0 && g_Offline && g_GekkoSession != nullptr
        )
    {
        reset();    // a session starts after offline frames: start again as a session
    }
    if (g_State >= 0)
    {
        return g_State != 0;
    }
    if (g_GekkoSession == nullptr && !g_Offline)
    {
        return false;
    }
    g_State = 0;
    const char* lockEnv = std::getenv("RMGK_FBLOCK");
    const char* splitEnv = std::getenv("RMGK_FBSPLIT");
    if (lockEnv == nullptr || lockEnv[0] != '1' || splitEnv == nullptr || splitEnv[0] != '1')
    {
        return false;
    }
    const auto core = [](const char* name)
    {
        return CoreGetLibrarySymbol((CoreLibraryHandle)m64p::Core.GetHandle(), name);
    };
    g_FrameBegin = reinterpret_cast<FrameBeginFn>(core("RmgkLockFrameBegin"));
    g_FrameEnd = reinterpret_cast<FrameEndFn>(core("RmgkLockFrameEnd"));
    g_RunFrame = reinterpret_cast<FrameBeginFn>(core("RmgkLockRunFrame"));
    g_Session = reinterpret_cast<SessionFn>(core("RmgkLockSession"));
    g_Horizon = reinterpret_cast<HorizonFn>(core("RmgkLockHorizon"));
    if (g_FrameBegin == nullptr || g_FrameEnd == nullptr || g_RunFrame == nullptr || g_Session == nullptr ||
        g_Horizon == nullptr)
    {
        return false;
    }
    // the journal keeps what the deepest rollback can undo: the session's prediction
    // window plus the frame being shown (raised when the window grows, see set_horizon);
    // offline nothing is undone
    const int horizon = g_Offline ? 2 : std::max(g_GekkoPredictionWindow, 1) + 2;
    g_HorizonNow = horizon;
    g_Arm = reinterpret_cast<lockapi::ArmFn>(core("RmgkLockArm"));
    g_Disarm = reinterpret_cast<lockapi::DisarmFn>(core("RmgkLockDisarm"));
    g_TakeStats = reinterpret_cast<lockapi::TakeStatsFn>(core("RmgkLockTakeStats"));
    const auto view = reinterpret_cast<lockapi::ViewFn>(core("RmgkLockView"));
    g_MainBuffers = reinterpret_cast<lockapi::MainBuffersFn>(CorePluginsGetGfxSymbol("RmgkGfxLockMainBuffers"));
    g_Reap = reinterpret_cast<lockapi::ReapFn>(CorePluginsGetGfxSymbol("RmgkGfxLockReapCopies"));
    g_SetView = reinterpret_cast<lockapi::SetViewFn>(CorePluginsGetGfxSymbol("RmgkGfxLockSetView"));
    if (g_Arm == nullptr || g_Disarm == nullptr || g_TakeStats == nullptr || view == nullptr ||
        g_MainBuffers == nullptr || g_SetView == nullptr)
    {
        return false;
    }
    g_TakeRects = reinterpret_cast<TakeRectsFn>(core("RmgkLockTakeRects"));
    g_AddCopy = reinterpret_cast<lockapi::AddCopyFn>(CorePluginsGetGfxSymbol("RmgkGfxLockAddCopy"));
    g_SnapshotSources = reinterpret_cast<lockapi::SnapshotSourcesFn>(CorePluginsGetGfxSymbol("RmgkGfxLockSnapshotSources"));
    g_AddImagePart = reinterpret_cast<AddImagePartFn>(CorePluginsGetGfxSymbol("RmgkGfxLockAddImagePart"));   // may be absent
    g_Uncover = reinterpret_cast<UncoverFn>(CorePluginsGetGfxSymbol("RmgkGfxLockUncover"));   // may be absent
    g_ProvAdd = reinterpret_cast<ProvAddFn>(CorePluginsGetGfxSymbol("RmgkProvAdd"));       // may be absent
    g_ProvStats = reinterpret_cast<ProvStatsFn>(CorePluginsGetGfxSymbol("RmgkProvStats")); // may be absent
    g_Stamp = reinterpret_cast<StampFn>(CorePluginsGetGfxSymbol("RmgkGfxLockStampBack"));   // may be absent
    g_WrotePages = reinterpret_cast<WrotePagesFn>(core("RmgkLockWrotePages"));
    g_CpuWrote = reinterpret_cast<CpuWroteFn>(CorePluginsGetGfxSymbol("RmgkGfxLockCpuWrote"));
    if (g_TakeRects == nullptr || g_AddCopy == nullptr || g_SnapshotSources == nullptr || g_WrotePages == nullptr ||
        g_CpuWrote == nullptr)
    {
        return false;
    }
    g_Pages = view(&g_Armed, &g_Shadow);
    if (g_Pages <= 0)
    {
        return false;
    }
    if (const char* path = std::getenv("RMGK_FBLOCK_LOG"); path != nullptr && path[0] != '\0')
    {
        g_Log = std::fopen((std::string(path) + ".front.log").c_str(), "w");
    }
    // copies drawn in an earlier session or offline run of this ROM are not this one's
    if (const auto keep = reinterpret_cast<int (*)(const unsigned int*, int)>(CorePluginsGetGfxSymbol("RmgkGfxLockKeepCopies")))
    {
        keep(nullptr, 0);
    }
    set_store_gate(true);   // CPU-drawn pixels (draw records) for games whose ini asks for frame buffer reads
    g_Session(1, horizon);
    g_State = 1;
    // list-start delivery: copies reach the plugin before the list that may draw over their source
    g_SetDListHook = reinterpret_cast<SetDListHookFn>(core("RmgkLockSetDListHook"));   // may be absent
    g_RunDraws = reinterpret_cast<RunDrawsFn>(core("RmgkLockRunDraws"));   // may be absent
    g_Mid.clear();
    if (g_SetDListHook != nullptr)
    {
        g_SetDListHook(dl_start);
    }
    return true;
}

// The journal's rectangles that changed: a copy each, drawn from the picture as
// shown now (a frame re-run hidden has no picture of its own). A rectangle the
// plugin already has is left alone; one that is no plain picture copy (source
// outside the main buffers, rows not packed) is not drawn: RDRAM's bytes show.

// Lock images: a copy into another buffer of the picture's layout (destination = source +
// one fixed offset, rows short of the row ends or spread over frames, e.g. Paper Mario's pause
// background) goes to the plugin as parts of one image at that offset, which serves the game's loads
// that are mostly covered (FBLock_AddImagePart). Packed copies (the rows end to end) stay copies.
struct LockBuffer
{
    int index = -1;
    uint32_t start = 0, width = 0, bpp = 0;
    int height = 0;
};

LockBuffer lock_buffer(const unsigned int* buffers, int count, uint32_t src, int rows, int32_t ss)
{
    LockBuffer o;
    // buffers can lie end to end (a copy reading one row past the end of one starts in the next): where
    // the first row lies in more than one, the buffer that also holds the last row is the source
    const uint32_t last = static_cast<uint32_t>(static_cast<int64_t>(src) + static_cast<int64_t>(ss) * (rows > 1 ? rows - 1 : 0));
    for (int k = 0; k < count; k++)
    {
        if (src >= buffers[k * 5] && src < buffers[k * 5 + 1])
        {
            const bool holdsLast = last >= buffers[k * 5] && last < buffers[k * 5 + 1];
            if (o.index < 0 || holdsLast)
            {
                o.index = k;
            }
            if (holdsLast)
            {
                break;
            }
        }
    }
    // the first row's buffer does not hold the last row: the one that does, when the row before it is
    // the first row's (a copy reading one row too many at the start)
    if (o.index >= 0 && rows > 1 && !(last >= buffers[o.index * 5] && last < buffers[o.index * 5 + 1]))
    {
        const uint32_t next = static_cast<uint32_t>(static_cast<int64_t>(src) + ss);
        for (int k = 0; k < count; k++)
        {
            if (k != o.index && next >= buffers[k * 5] && next < buffers[k * 5 + 1] && last >= buffers[k * 5] &&
                last < buffers[k * 5 + 1])
            {
                o.index = k;
                break;
            }
        }
    }
    // the first row may lie past the buffer's end (a copy reading one row too many)
    if (o.index < 0 && rows > 1)
    {
        const uint32_t next = static_cast<uint32_t>(static_cast<int64_t>(src) + ss);
        for (int k = 0; k < count && o.index < 0; k++)
        {
            if (next >= buffers[k * 5] && next < buffers[k * 5 + 1])
            {
                o.index = k;
            }
        }
    }
    if (o.index >= 0)
    {
        const int b = o.index;
        o.bpp = buffers[b * 5 + 4] == 2 ? 2 : buffers[b * 5 + 4] == 3 ? 4 : 0;
        o.start = buffers[b * 5];
        o.width = buffers[b * 5 + 2];
        o.height = static_cast<int>(buffers[b * 5 + 3]);
    }
    return o;
}

// a rectangle that is a part of a lock image: its image's base, else 0 (not one)
uint32_t image_base(const LockBuffer& lb, uint32_t dst, uint32_t src, uint32_t len, int rows, int32_t ds, int32_t ss,
                    const std::set<std::pair<uint32_t, uint32_t>>& bases, const unsigned int* buffers, int count)
{
    // a buffer of width 0 (or no rows) makes no image
    if (g_AddImagePart == nullptr || lb.index < 0 || lb.bpp == 0 || lb.width == 0 || lb.height <= 0 ||
        src < lb.start || len % lb.bpp != 0 || (src - lb.start) % lb.bpp != 0)
    {
        return 0;
    }
    const int64_t stride = static_cast<int64_t>(lb.width) * lb.bpp;
    const int64_t base = static_cast<int64_t>(dst) - (static_cast<int64_t>(src) - lb.start);
    if (base <= 0 || base > 0x7fffffff || base == lb.start)
    {
        return 0;
    }
    // never an image over a live colour buffer (its texture loads would be served from the image)
    const int64_t bytes = stride * lb.height;
    for (int k = 0; k < count; k++)
    {
        if (base < static_cast<int64_t>(buffers[k * 5 + 1]) && base + bytes > static_cast<int64_t>(buffers[k * 5]))
        {
            return 0;
        }
    }
    const bool strided = rows > 1 && ds == ss && (ss == stride || ss == -stride) && static_cast<uint32_t>(ds) != len;
    const bool joins = rows == 1 && bases.count({ lb.start, static_cast<uint32_t>(base) }) != 0;
    return strided || joins ? static_cast<uint32_t>(base) : 0;
}

// the rectangle's texels as parts of the image at base (clipped to the buffer); returns the parts added
int add_image_rect(const LockBuffer& lb, uint32_t base, uint32_t src, uint32_t len, int rows, int32_t ss, int flags)
{
    const uint32_t stride = lb.width * lb.bpp;
    const uint32_t w = len / lb.bpp;
    const uint32_t off0 = src - lb.start;
    const uint32_t x = (off0 % stride) / lb.bpp;
    int added = 0;
    if (x + w <= lb.width && rows > 0)
    {
        // one block of rows (going up the buffer when the source stride is negative)
        int64_t y0 = off0 / stride, y1 = y0 + static_cast<int64_t>(rows - 1) * (ss < 0 ? -1 : 1);
        if (y1 < y0)
        {
            std::swap(y0, y1);
        }
        y0 = std::max<int64_t>(y0, 0);
        y1 = std::min<int64_t>(y1, lb.height - 1);
        if (y1 >= y0)
        {
            added += g_AddImagePart(lb.start, base, x, static_cast<unsigned>(y0), w, static_cast<unsigned>(y1 - y0 + 1), flags) != 0;
        }
        return added;
    }
    // runs that cross row ends: one part per buffer row they touch
    for (int r = 0; r < rows; r++)
    {
        uint32_t off = static_cast<uint32_t>(static_cast<int64_t>(off0) + static_cast<int64_t>(r) * ss);
        const uint32_t end = off + len;
        while (off < end)
        {
            const uint32_t y = off / stride, px = (off % stride) / lb.bpp;
            const uint32_t pw = std::min<uint32_t>(lb.width - px, (end - off) / lb.bpp);
            if (pw == 0 || static_cast<int>(y) >= lb.height)
            {
                break;
            }
            added += g_AddImagePart(lb.start, base, px, y, pw, 1, flags) != 0;
            off += pw * lb.bpp;
        }
    }
    return added;
}

// the plugin's copies and images over a record's destination rows stop showing there
void uncover(const uint32_t* r, int rows, int32_t ds)
{
    if (g_Uncover == nullptr)
    {
        return;
    }
    // packed rows are one range, one call
    if (rows > 1 && ds == static_cast<int32_t>(r[3]))
    {
        g_Uncover(r[1], r[3] * static_cast<uint32_t>(rows));
        return;
    }
    for (int k = 0; k < rows; k++)
    {
        g_Uncover(static_cast<unsigned int>(static_cast<int64_t>(r[1]) + static_cast<int64_t>(k) * ds), r[3]);
    }
}

// list-start delivery: rectangles of the shown frame handed over at a list start that the frame end no longer
// has (dropped by their frame-end check) stop showing; the list-start record is then cleared
int withdraw_mid(int frame, const std::vector<uint32_t>& rects, int fresh)
{
    if (g_Mid.empty())
    {
        return 0;
    }
    std::set<uint32_t> now;
    for (int i = 0; i < fresh; i++)
    {
        if (static_cast<int>(rects[static_cast<size_t>(i) * 7]) == frame)
        {
            now.insert(rects[static_cast<size_t>(i) * 7 + 1]);
        }
    }
    int withdrawn = 0;
    for (const auto& m : g_Mid)
    {
        if (static_cast<int>(m.second[0]) != frame || now.count(m.first) != 0)
        {
            continue;
        }
        uncover(m.second.data(), static_cast<int>(m.second[4] & 0x3fffffffu), static_cast<int32_t>(m.second[5]));
        g_Drawn.erase(m.first);
        g_ProvSent.erase(m.first);
        withdrawn++;
    }
    return withdrawn;
}

// a re-run that draws (run_hidden): its copies are drawn from the pictures it draws
int g_HiddenFrame = -1;
// re-run frames whose lists the plugin skipped because what they made before stands (run_hidden): so do its copies
std::set<int> g_StandingFrames;

void draw(int frame, bool mid = false)
{
    const bool hidden = g_HiddenFrame >= 0;
    using clock = std::chrono::steady_clock;
    static std::vector<uint32_t> rects;
    static std::vector<uint32_t> pass_out(7 * 1024);   // filled by the core; never cleared (most frames have none)
    int from = INT_MAX;
    rects.clear();
    // every rectangle that changed, over several calls when there are many: a full call stops inside a frame
    // and the next gives that frame again from its start, so each call holds twice the last (up to kMaxTake
    // rectangles of 7 words) and the stopped frame's rectangles of the previous call are dropped
    constexpr int kMaxTake = 1024 << 6;
    for (int pass = 0, cap = 1024; pass < 16; pass++, cap = std::min(cap * 2, kMaxTake))
    {
        if (pass_out.size() < static_cast<size_t>(cap) * 7)
        {
            pass_out.resize(static_cast<size_t>(cap) * 7);
        }
        int passFrom = INT_MAX;
        const int got = std::max(0, g_TakeRects(&passFrom, pass_out.data(), cap));
        if (pass > 0 && got > 0)
        {
            size_t keep = 0;
            for (size_t k = 0; k + 7 <= rects.size(); k += 7)
            {
                if (static_cast<int>(rects[k]) < passFrom)
                {
                    std::copy(rects.begin() + static_cast<std::ptrdiff_t>(k), rects.begin() + static_cast<std::ptrdiff_t>(k + 7),
                              rects.begin() + static_cast<std::ptrdiff_t>(keep));
                    keep += 7;
                }
            }
            rects.resize(keep);
        }
        rects.insert(rects.end(), pass_out.begin(), pass_out.begin() + static_cast<std::ptrdiff_t>(got) * 7);
        from = std::min(from, passFrom);
        if (got < cap)
        {
            break;
        }
        if (cap >= kMaxTake)
        {
            log_line("draw frame=" + std::to_string(frame) + " rect take capped at " + std::to_string(kMaxTake) + " rectangles");
            break;
        }
    }
    const int fresh = static_cast<int>(rects.size() / 7);
    // list-start delivery: at the frame end, what a list start handed over and the frame no longer has goes
    const int withdrawn = mid ? 0 : withdraw_mid(frame, rects, fresh);
    // a list start's own rectangles only: the refused ones are tried again at the frame end
    if (rects.empty() && (mid || g_Retry.empty()))
    {
        if (!mid)
        {
            g_Mid.clear();
        }
        if (withdrawn > 0)
        {
            log_line("draw frame=" + std::to_string(frame) + " withdrawn=" + std::to_string(withdrawn));
        }
        return;
    }
    std::vector<int> retryLeft(static_cast<size_t>(fresh), kRetryFrames);
    if (!mid)
    {
        std::set<uint32_t> freshDst;
        for (int i = 0; i < fresh; i++)
        {
            freshDst.insert(rects[static_cast<size_t>(i) * 7 + 1]);
        }
        for (const auto& retry : g_Retry)
        {
            if (freshDst.count(retry.first[1]) != 0)
            {
                continue;    // a newer copy to the same place came in
            }
            rects.insert(rects.end(), retry.first.begin(), retry.first.end());
            retryLeft.push_back(retry.second - 1);
        }
        g_Retry.clear();
    }
    const int n = static_cast<int>(rects.size() / 7);
    if (n <= 0)
    {
        if (!mid)
        {
            g_Mid.clear();
        }
        return;
    }
    const auto t0 = clock::now();
    // the shown frame's copies wrote their destinations, also when lockstep did not see the write (a page
    // already open in this run): a buffer they wrote leaves the list below as after any CPU write, so the
    // live-buffer check never refuses a copy into an idle swap buffer
    if (g_CpuWrote != nullptr)
    {
        static std::vector<uint32_t> pages;
        pages.clear();
        for (int i = 0; i < fresh; i++)
        {
            const uint32_t* r = &rects[static_cast<size_t>(i) * 7];
            if (static_cast<int>(r[0]) != frame)
            {
                continue;
            }
            const int rows = static_cast<int>(r[4] & 0x3fffffffu);
            for (int k = 0; k < rows; k++)
            {
                const int64_t d = static_cast<int64_t>(r[1]) + static_cast<int64_t>(k) * static_cast<int32_t>(r[5]);
                if (d < 0 || r[3] == 0)
                {
                    continue;
                }
                for (int64_t pg = d >> 12; pg <= (d + r[3] - 1) >> 12; pg++)
                {
                    if (pages.empty() || pages.back() != static_cast<uint32_t>(pg))
                    {
                        pages.push_back(static_cast<uint32_t>(pg));
                    }
                }
            }
        }
        if (!pages.empty())
        {
            std::sort(pages.begin(), pages.end());
            pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
            // only pages lockstep would watch (wholly inside a listed buffer), as a CPU
            // write it saw would be; an edge page the destination shares with its own source buffer must not
            // take that buffer out of the list
            unsigned int listed[lockapi::kMaxBuffers * 5];
            const int nListed = g_MainBuffers(listed, lockapi::kMaxBuffers);
            pages.erase(std::remove_if(pages.begin(), pages.end(), [&](uint32_t pg) {
                const uint64_t a = static_cast<uint64_t>(pg) << 12, e = a + 4096;
                for (int k = 0; k < nListed; k++)
                {
                    if (a >= listed[k * 5] && e <= listed[k * 5 + 1])
                    {
                        return false;
                    }
                }
                return true;
            }), pages.end());
            if (!pages.empty())
            {
                g_CpuWrote(pages.data(), static_cast<int>(pages.size()));
            }
        }
    }
    unsigned int buffers[lockapi::kMaxBuffers * 5];
    const int count = g_MainBuffers(buffers, lockapi::kMaxBuffers);
    int added = 0, kept = 0, refused = 0, parts = 0, uncovered = 0;
    unsigned int provSent = 0, provTexels = 0;   // provenance
    std::vector<std::pair<int, uint32_t>> provAccepted;   // fresh records drawn as copies: index, source buffer
    std::set<uint32_t> provRefusedSrc;                     // source buffers with records sent to the map
    std::set<uint32_t> provSrc;                            // source buffers whose fresh records all go to the map
    static const char* const kProvOnly = "provenance";
    std::ostringstream why;
    // the images these rectangles start (a part of one that comes first joins it too)
    std::set<std::pair<uint32_t, uint32_t>> bases = g_Images;
    for (int i = 0; i < n; i++)
    {
        const uint32_t* r = &rects[static_cast<size_t>(i) * 7];
        if ((r[4] & 0x40000000u) != 0)
        {
            continue;   // a dropped copy starts no image
        }
        const int rows = static_cast<int>(r[4] & 0x3fffffffu);
        const LockBuffer lb = lock_buffer(buffers, count, r[2], rows, static_cast<int32_t>(r[6]));
        const uint32_t base = rows > 1 ? image_base(lb, r[1], r[2], r[3], rows, static_cast<int32_t>(r[5]),
                                                    static_cast<int32_t>(r[6]), bases, buffers, count) : 0;
        if (base != 0)
        {
            bases.insert({ lb.start, base });
        }
        // provenance: a fresh record from a 16-bit buffer whose rows no copy can draw (not packed, or a source
        // stride that is no row) sends its whole source's records to the map, none as copies (a copy each of
        // thousands of scattered rows would stall the frame)
        else if (g_ProvAdd != nullptr && i < fresh && lb.index >= 0 && lb.bpp == 2 && rows > 1)
        {
            const int32_t rds = static_cast<int32_t>(r[5]), rss = static_cast<int32_t>(r[6]);
            const int64_t stride = static_cast<int64_t>(lb.width) * lb.bpp;
            if (static_cast<uint32_t>(rds) != r[3] || (rss != stride && rss != -stride))
            {
                provSrc.insert(lb.start);
            }
        }
    }
    for (int i = 0; i < n; i++)
    {
        const uint32_t* r = &rects[static_cast<size_t>(i) * 7];
        uint32_t dst = r[1], src = r[2];
        const uint32_t len = r[3];
        // rows; bit 31: the copy's 5551 alpha bit forced on; bit 30: a dropped copy
        int rows = static_cast<int>(r[4] & 0x3fffffffu);
        if ((r[4] & 0x40000000u) != 0)
        {
            // the game wrote these texels with something that is not the picture this frame: a copy or image
            // of an earlier frame there must not keep showing. Shown frame's own records only: a rollback
            // re-run can drop what the first run vouched for, and a PC that rolls back must keep what others keep
            if (static_cast<int>(r[0]) == frame && !hidden)
            {
                uncover(r, rows, static_cast<int32_t>(r[5]));
                g_Drawn.erase(dst);
                g_ProvSent.erase(dst);   // provenance: the plugin cleared its map there (RmgkGfxLockUncover)
                uncovered++;
            }
            continue;
        }
        const int alphaFlag = (r[4] & 0x80000000u) != 0 ? 2 : 0;
        const int32_t ds = static_cast<int32_t>(r[5]), ss = static_cast<int32_t>(r[6]);
        // list-start delivery: the frame end (and a later list start) keeps what a list start drew or sent to
        // the map (from the picture before that list drew); nothing else changes for it
        if (i < fresh)
        {
            const auto m = g_Mid.find(dst);
            if (m != g_Mid.end() && std::equal(m->second.begin(), m->second.end(), r))
            {
                kept++;
                continue;
            }
        }
        // a skipped re-run frame's copy stays as that frame's run before made it, if that one made it too
        if (i < fresh && static_cast<int>(r[0]) < frame && g_StandingFrames.count(static_cast<int>(r[0])) != 0)
        {
            const auto made = [&](const std::map<uint32_t, std::array<uint32_t, 6>>& map)
            {
                const auto it = map.find(dst);
                return it != map.end() && static_cast<int>(it->second[0]) >= static_cast<int>(r[0]);
            };
            if (made(g_Drawn) || made(g_ProvSent))
            {
                kept++;
                continue;
            }
        }
        // the plugin stamps this record's image parts with the shown count of the frame it
        // came from (frames back from the shown one), so the image rules run alike at any rollback depth
        if (g_Stamp != nullptr)
        {
            // (in a re-run the shown count is still that of the last shown frame)
            const int now = hidden ? std::max(g_Frame, frame) + (mid ? 1 : 0) : frame;
            g_Stamp(static_cast<unsigned int>(std::max(0, now - static_cast<int>(r[0]))));
        }
        // the same copy of the same frame (a re-run that changed nothing) keeps its picture;
        // a new frame's copy is drawn from the picture shown now, even where it looks alike
        const std::array<uint32_t, 6> key = { r[0], src, len, static_cast<uint32_t>(rows), r[5], r[6] };
        const auto drawn = g_Drawn.find(dst);
        if (drawn != g_Drawn.end() && drawn->second == key)
        {
            kept++;
            continue;
        }
        const char* reason = nullptr;
        const LockBuffer lb = lock_buffer(buffers, count, src, rows, ss);
        const int b = lb.index;
        const uint32_t bpp = lb.bpp;
        const uint32_t start = lb.start, width = lb.width;
        const int height = lb.height;
        const int64_t stride = static_cast<int64_t>(width) * bpp;
        const uint32_t imageBase = image_base(lb, dst, src, len, rows, ds, ss, bases, buffers, count);
        if (imageBase != 0)
        {
            const int got = add_image_rect(lb, imageBase, src, len, rows, ss, alphaFlag);
            parts += got;
            if (got > 0)
            {
                g_Images.insert({ start, imageBase });
            }
            else
            {
                reason = "image_refused";
            }
        }
        else if (b < 0)
            reason = "source_not_in_picture";
        else if (bpp == 0)
            reason = "pixel_size";
        else if (rows > 1 && static_cast<uint32_t>(ds) != len)
            reason = "rows_not_packed";
        else if (rows > 1 && ss != stride && ss != -stride)
            reason = "source_stride";
        else if (len % bpp != 0 || (src >= start && (src - start) % bpp != 0))
            reason = "alignment";
        if (reason == nullptr && imageBase == 0 && i < fresh && bpp == 2 && provSrc.count(start) != 0)
        {
            reason = kProvOnly;   // provenance: its source's records go to the map (see above)
        }
        const int dir = ss < 0 ? -1 : 1;
        int y = 0;
        uint32_t x = 0;
        if (reason == nullptr && imageBase == 0)
        {
            // rows outside the buffer: first ones skipped, last ones dropped
            int64_t off = static_cast<int64_t>(src) - start;
            while (rows > 0 && (off < 0 || off / stride >= height))
            {
                off += ss;
                src = static_cast<uint32_t>(static_cast<int64_t>(src) + ss);
                dst += len;
                rows--;
            }
            y = static_cast<int>(off / stride);
            x = static_cast<uint32_t>((off % stride) / bpp);
            while (rows > 0 && (y + dir * (rows - 1) < 0 || y + dir * (rows - 1) >= height))
            {
                rows--;
            }
            if (rows <= 0)
                reason = "no_rows_in_picture";
            // a row past the right edge goes on at the left of the next row, as RDRAM holds the picture: the
            // plugin copies that part from there (once at most, rows going down; Mario Golf's putting view
            // copies 64-texel tiles from x = 8, the last of each row reads 8 texels of the next row)
            else if (x + len / bpp > width && (dir < 0 || len / bpp > width || y + rows >= height))
                reason = "row_past_width";
        }
        if (reason == nullptr && imageBase == 0)
        {
            // the live buffers hold the picture now: the plugin copies from them directly
            if (g_AddCopy(start, dst, len / bpp, static_cast<unsigned>(rows), x, static_cast<unsigned>(y), (dir < 0 ? 1 : 0) | alphaFlag) == 0)
            {
                reason = "plugin_refused";
            }
        }
        // only a copy handed to the plugin is kept; a refused one is tried again
        if (reason == nullptr)
        {
            g_Drawn[r[1]] = key;
            added++;
            if (mid)
            {
                std::array<uint32_t, 7> w;
                std::copy(r, r + 7, w.begin());
                g_Mid[r[1]] = w;
            }
            if (g_ProvAdd != nullptr && i < fresh && b >= 0 && bpp == 2)
            {
                provAccepted.push_back({ i, start });   // provenance: sent too if its source also had refused records
            }
        }
        else
        {
            g_Drawn.erase(r[1]);
            refused++;
            if (i < fresh && static_cast<int>(r[0]) == frame && !hidden)
            {
                // nothing of an earlier frame stays there (shown frame only)
                uncover(r, static_cast<int>(r[4] & 0x3fffffffu), ds);
                g_ProvSent.erase(r[1]);   // provenance: the uncover cleared the plugin's map there too
            }
            // provenance: a fresh record from a listed 16-bit buffer goes to the plugin's map, texel by
            // texel, with a snapshot of its source as shown now (not again for a re-run's same record)
            if (g_ProvAdd != nullptr && i < fresh && b >= 0 && bpp == 2)
            {
                const auto sent = g_ProvSent.find(r[1]);
                if (sent == g_ProvSent.end() || sent->second != key)
                {
                    provTexels += g_ProvAdd(start, r[1], r[2], r[3], r[4] & 0x3fffffffu, ds, ss);
                    g_ProvSent[r[1]] = key;
                    provSent++;
                }
                provRefusedSrc.insert(start);
                if (mid)
                {
                    std::array<uint32_t, 7> w;
                    std::copy(r, r + 7, w.begin());
                    g_Mid[r[1]] = w;
                }
            }
            // (a record the map holds is not tried again as a copy: its shape does not change)
            const bool inMap = g_ProvAdd != nullptr && i < fresh && b >= 0 && bpp == 2;
            if (!mid && !inMap && retryLeft[static_cast<size_t>(i)] > 0 && g_Retry.size() < 4096)
            {
                std::array<uint32_t, 7> keep;
                std::copy(r, r + 7, keep.begin());
                g_Retry.emplace_back(keep, retryLeft[static_cast<size_t>(i)]);
            }
            if (refused <= 4)
            {
                why << " " << reason << "@" << std::hex << r[1] << std::dec;
            }
        }
    }
    // provenance: a copy loop whose records were partly refused (Smash's wallpaper: straight rows
    // drawn as copies, word-swapped rows refused) has all its records in the map, so a load spanning both
    // kinds is composed whole; sources with no refused record (Kart, the Smash photo) send nothing
    for (const auto& pa : provAccepted)
    {
        if (provRefusedSrc.count(pa.second) == 0)
        {
            continue;
        }
        const uint32_t* r = &rects[static_cast<size_t>(pa.first) * 7];
        const std::array<uint32_t, 6> key = { r[0], r[2], r[3], r[4] & 0x3fffffffu, r[5], r[6] };
        const auto sent = g_ProvSent.find(r[1]);
        if (sent == g_ProvSent.end() || sent->second != key)
        {
            provTexels += g_ProvAdd(pa.second, r[1], r[2], r[3], r[4] & 0x3fffffffu, static_cast<int32_t>(r[5]),
                                    static_cast<int32_t>(r[6]));
            g_ProvSent[r[1]] = key;
            provSent++;
        }
    }
    if (g_Stamp != nullptr)
    {
        g_Stamp(0);
    }
    g_CopiesAdded += added;
    g_CopiesKept += kept;
    g_CopiesRefused += refused;
    std::ostringstream stream;
    stream << "draw frame=" << frame << " from=" << from << " rects=" << n << " retried=" << (n - fresh) << " added=" << added << " kept=" << kept
           << " refused=" << refused << " image_parts=" << parts << " uncovered=" << uncovered << " us=" << std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - t0).count();
    if (provSent > 0 || g_ProvStats != nullptr)
    {
        // provenance: records and texels sent now; the plugin's totals (mapped, composed, refused, blits, snapshots, cleared)
        unsigned int ps[6] = {};
        if (g_ProvStats != nullptr)
        {
            g_ProvStats(ps, 6);
        }
        stream << " prov=" << provSent << "/" << provTexels << " prov_total=" << ps[0] << "," << ps[1] << "," << ps[2] << ","
               << ps[3] << "," << ps[4] << "," << ps[5];
    }
    if (mid)
    {
        stream << " list_start=1";
    }
    else
    {
        stream << " withdrawn=" << withdrawn;
        g_Mid.clear();
    }
    stream << why.str();
    log_line(stream.str());
}


// list-start delivery (fblock.c lk_dl_start): before a shown frame's display list, the journal gained records
void dl_start()
{
    if (g_State != 1 || g_Frame < 0)
    {
        return;
    }
    draw(g_HiddenFrame >= 0 ? g_HiddenFrame : g_Frame, true);
}

// a shown frame starts
void arm_shown(int frame)
{
    if (!enabled())
    {
        return;
    }
    g_Frame = frame;
    if (g_State == 1)
    {
        if (!g_ViewOn)
        {
            // the plugin reads watched pages through the core's copy, never faulting
            g_SetView(g_Armed, g_Shadow, g_Pages);
            g_ViewOn = true;
        }
        unsigned int buffers[lockapi::kMaxBuffers * 5];
        const int count = g_MainBuffers(buffers, lockapi::kMaxBuffers);
        uint32_t ranges[lockapi::kMaxBuffers * 2];
        for (int i = 0; i < count; i++)
        {
            ranges[i * 2] = buffers[i * 5];
            ranges[i * 2 + 1] = buffers[i * 5 + 1];
        }
        g_Arm(ranges, count);
    }
    g_FrameBegin(frame);
}

// before a frame's pacing wait: the session start, if it is still to come
void prepare()
{
    (void)enabled();
}

// a hidden frame (a rollback's re-run of frame) starts: its copies replace the first run's.
// draws: 1 it draws into the main buffers, so its copies are drawn as it runs, as in a shown frame, 2 its lists are
// skipped and what its run before made stands
void run_hidden(int frame, int draws)
{
    if (!enabled())
    {
        return;
    }
    while (!g_StandingFrames.empty() && *g_StandingFrames.begin() < frame - 40)
    {
        g_StandingFrames.erase(g_StandingFrames.begin());
    }
    if (draws == 2)
    {
        g_StandingFrames.insert(frame);
    }
    else
    {
        g_StandingFrames.erase(frame);
    }
    if (g_State == 1 && draws == 1)
    {
        // the first run's copies are not this one's, even where they look alike
        const auto undo = [frame](auto& map)
        {
            for (auto it = map.begin(); it != map.end();)
            {
                it = static_cast<int>(it->second[0]) >= frame ? map.erase(it) : std::next(it);
            }
        };
        undo(g_Drawn);
        undo(g_ProvSent);
        g_Mid.clear();
        g_Retry.erase(std::remove_if(g_Retry.begin(), g_Retry.end(), [frame](const auto& retry) {
            return static_cast<int>(retry.first[0]) >= frame;
        }), g_Retry.end());
        g_HiddenFrame = frame;
        if (g_RunDraws != nullptr)
        {
            g_RunDraws(1);
        }
    }
    g_RunFrame(frame);
}

// the hidden frame ended
void after_hidden()
{
    if (g_HiddenFrame < 0)
    {
        return;
    }
    if (g_RunDraws != nullptr)
    {
        g_RunDraws(0);
    }
    draw(g_HiddenFrame);
    g_HiddenFrame = -1;
}

// the shown frame ended
void after_shown()
{
    if (!enabled())
    {
        return;
    }
    (void)g_FrameEnd();    // loads are learned at their first read (fblock.c lk_fault); nothing to re-run
    if (g_State == 1)
    {
        // copies the last lists dropped are freed here, before the pacing wait
        if (g_Reap != nullptr)
        {
            g_Reap();
        }
        long long stats[10] = {};
        uint32_t pages[64] = {};
        (void)g_TakeStats(stats, 10, pages, 64);
        // a main buffer the CPU wrote inside leaves the watched list until the GPU draws it again
        static uint32_t wrote[2048];
        const int wroteCount = g_WrotePages(wrote, 2048);
        if (wroteCount > 0)
        {
            g_CpuWrote(wrote, wroteCount);
        }
        draw(g_Frame);
    }
}

void reset()
{
    if (g_Session != nullptr && g_State > 0)
    {
        g_Session(0, 0);
    }
    if (g_State == 1)
    {
        g_Disarm();
        if (g_SetDListHook != nullptr)
        {
            g_SetDListHook(nullptr);   // list-start delivery goes with the session
        }
        if (g_SetDrawHook != nullptr)
        {
            g_SetDrawHook(nullptr);
        }
        g_SetView(nullptr, nullptr, 0);
    }
    g_SetDListHook = nullptr;
    g_RunDraws = nullptr;
    g_HiddenFrame = -1;
    g_StandingFrames.clear();
    g_SetDrawHook = nullptr;
    g_TakeDraws = nullptr;
    g_Mid.clear();
    if (g_Log != nullptr)
    {
        std::fprintf(g_Log, "end copies_added=%lld copies_kept=%lld copies_refused=%lld\n",
                     g_CopiesAdded, g_CopiesKept, g_CopiesRefused);
        std::fclose(g_Log);
        g_Log = nullptr;
    }
    g_Drawn.clear();
    g_ProvSent.clear();
    g_Retry.clear();
    g_Images.clear();
    g_CopiesAdded = g_CopiesKept = g_CopiesRefused = 0;
    g_Frame = -1;
    g_TakeRects = nullptr;
    g_WrotePages = nullptr;
    g_CpuWrote = nullptr;
    g_Uncover = nullptr;
    g_Stamp = nullptr;
    g_AddCopy = nullptr;
    g_SnapshotSources = nullptr;
    g_ViewOn = false;
    g_State = -1;
    g_FrameBegin = nullptr;
    g_FrameEnd = nullptr;
    g_RunFrame = nullptr;
    g_Session = nullptr;
    g_Horizon = nullptr;
    g_HorizonNow = 0;
    g_Offline = false;
    g_Arm = nullptr;
    g_Disarm = nullptr;
    g_TakeStats = nullptr;
    g_MainBuffers = nullptr;
    g_Reap = nullptr;
    g_SetView = nullptr;
    g_Armed = nullptr;
    g_Shadow = nullptr;
    g_Pages = 0;
}
// a running match goes on in a new session (a port swap, a late join), whose frames start again at 0: what
// was handed over in the old one is no frame's of the new one. The plugin keeps its copies and images
void restart_frames()
{
    if (g_State != 1)
    {
        return;
    }
    if (const auto restart = reinterpret_cast<void (*)()>(
            CoreGetLibrarySymbol((CoreLibraryHandle)m64p::Core.GetHandle(), "RmgkLockRestartFrames")))
    {
        restart();
    }
    g_Drawn.clear();
    g_ProvSent.clear();
    g_StandingFrames.clear();
    g_Mid.clear();
    // refused copies are still tried again, as ones from before frame 0
    for (auto& retry : g_Retry)
    {
        retry.first[0] = static_cast<uint32_t>(-1);
    }
    g_Frame = -1;
}

// the session's prediction window changed: the journal keeps the deepest rollback
// the session can still make (it never shrinks within a session)
void set_horizon(int window)
{
    if (g_State > 0 && g_Horizon != nullptr && window + 2 > g_HorizonNow)
    {
        g_HorizonNow = window + 2;
        g_Horizon(g_HorizonNow);
    }
}

// At the present: lockstep's frame-end work (rules, drawing) runs in the time the
// present leaves, before the wait (rollback_execute_end_frame), not after it.
std::chrono::steady_clock::time_point g_SpareDeadline{};
bool wants_spare()
{
    return g_State == 1 && !g_Offline;
}

// offline play and replay playback: the core's frame callback (shown frames only)
void offline_frame(unsigned int frameIndex)
{
    if (g_GekkoSession != nullptr
        )
    {
        return;
    }
    if (g_State < 0)
    {
        g_Offline = true;
    }
    if (!g_Offline || !enabled())
    {
        return;
    }
    if (g_Frame >= 0)
    {
        after_shown();
    }
    arm_shown(static_cast<int>(frameIndex) + 1);
}

void offline_end()
{
    if (g_Offline)
    {
        reset();
    }
}
} // namespace fblock

bool save_gekko_state(const PendingGekkoSave& save)
{
    const bool timingEnabled =
        g_GekkoLogEnabled || g_RmgkPacingTraceEnabled;
    const auto beginTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    CoreRollbackState state;
    if (g_GekkoLogEnabled)
    {
        std::ostringstream stream;
        stream << "save_state begin frame=" << save.frame
               << " state_ptr=" << static_cast<void*>(save.state)
               << " state_len_ptr=" << static_cast<void*>(save.stateLen)
               << " checksum_ptr=" << static_cast<void*>(save.checksum);
        write_gekko_log(stream.str());
    }

    if (save.state == nullptr || save.stateLen == nullptr)
    {
        write_gekko_log("save_state result=fail reason=null_event_buffer");
        CoreSetError("GekkoNet save event did not provide a state buffer");
        return false;
    }

    // A frame that gets a checksum needs its save.
    const bool stateChecked = rmgk_statelog::wants_frame(save.frame);
    if (!save.stateOptional || kSpectateProbeEnabled || stateChecked)
    {
        const bool saved = g_GekkoDeltaSaves
            ? CoreRollbackSaveDeltaStateInto(state, save.state, static_cast<int>(g_GekkoStateCapacity), save.frame)
            : CoreRollbackSaveGameStateInto(state, save.state, static_cast<int>(g_GekkoStateCapacity), save.frame);
        if (!saved)
        {
            g_GekkoLastSaveStateUs = timingEnabled
                ? std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - beginTime).count()
                : 0;
            std::ostringstream stream;
            stream << "save_state result=fail frame=" << save.frame << " delta=" << (g_GekkoDeltaSaves ? 1 : 0)
                   << " capacity=" << g_GekkoStateCapacity << " elapsed_us=" << g_GekkoLastSaveStateUs;
            write_gekko_stall_log(stream.str());
            return false;
        }

        if (state.len < 1 || static_cast<unsigned int>(state.len) > g_GekkoStateCapacity)
        {
            std::ostringstream stream;
            stream << "save_state result=fail reason=state_too_large len=" << state.len
                   << " capacity=" << g_GekkoStateCapacity;
            write_gekko_stall_log(stream.str());
            CoreSetError("GekkoNet rollback state exceeded configured state buffer");
            return false;
        }

        if (state.buffer != save.state)
        {
            write_gekko_log("save_state result=fail reason=state_not_written_in_place");
            CoreSetError("GekkoNet rollback state was not saved into the provided state buffer");
            return false;
        }
    }

    // Mark omitted snapshots as empty. The core also reports checksum zero when it writes rollback bytes.
    *save.stateLen = static_cast<unsigned int>(state.len);
    if (save.checksum != nullptr)
    {
        *save.checksum = static_cast<unsigned int>(state.checksum);
    }
    if (stateChecked)
    {
        rmgk_statelog::on_save(g_GekkoSessionEpoch.load(), save.frame, save.state, *save.stateLen, save.checksum);
    }
    CoreNetplaySaveTrackStateSaved(save.frame);
    // A state saved for its checksum alone is no start for a redraw, so match
    // reports don't change what is drawn again.
    const bool onlyForChecksum = stateChecked && save.stateOptional && !kSpectateProbeEnabled;
    for (RanGekkoFrame& ran : g_GekkoRanFrames)
    {
        // the storage goes from frame to frame
        if (ran.save.state == save.state)
        {
            ran.save = {};
        }
        if (ran.frame == save.frame && state.len > 0 && !onlyForChecksum)
        {
            ran.save = save;
        }
    }

    g_GekkoLastSaveStateUs = timingEnabled
        ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - beginTime).count()
        : 0;

    if (g_GekkoLogEnabled && (g_GekkoLogFrames < kGekkoMaxLoggedFrames || g_GekkoLastSaveStateUs >= 2000))
    {
        std::ostringstream stream;
        stream << "save_state result=" << (state.len == 0 ? "metadata_only" : "ok")
               << " frame=" << save.frame
               << " len=" << state.len
               << " checksum=" << static_cast<unsigned int>(state.checksum)
               << " elapsed_us=" << g_GekkoLastSaveStateUs;
        write_gekko_log(stream.str());
    }

    // Spectate keyframe: when the UI asked for one and we aren't already holding a snapshot,
    // capture a FULL normal-format savestate of THIS frame (not GekkoNet's stripped rollback
    // save in save.state). A cold spectator must load a complete state via the normal path;
    // the rollback variant omits the TLB LUT and isn't zeroed (fine for a warm same-machine
    // reload, wrong for a cold join). This callback is deferred until end-frame, so the full
    // state is after the event's labelled frame and stays aligned with the next krec input.
    // The full save is read-only on the
    // device and calls no plugins (verified in savestates_save_m64p), so it cannot disturb the
    // live rollback. The core writes it straight into the pending keyframe buffer, which
    // keeps its capacity from one keyframe to the next; a state that doesn't fit is saved
    // the old way, into a buffer the core allocates, and copied. HOLD the snapshot —
    // it's only committed once the recording flushes this frame to the krec without an
    // intervening rollback, so the bytes match the confirmed krec a spectator replays.
    bool captureKeyframe = g_GekkoKeyframeRequested.load(std::memory_order_relaxed) &&
                           !g_GekkoKeyframePending;
    // Wait for a frame where the game read controller input, so the snapshot
    // has a matching replay entry to confirm before sharing it.
    if (captureKeyframe && g_GekkoFrameInputBuffer.find(save.frame) == g_GekkoFrameInputBuffer.end())
    {
        captureKeyframe = false;
    }
    if (captureKeyframe && save.frame >= 0)
    {
        std::vector<unsigned char>& keyframe = g_GekkoKeyframePendingBuf;
        const size_t keyframeCapacity = kKeyframeCapacity + CoreGetNetplayExtraRam() + CoreGetSessionMempakStateBytes();
        if (keyframe.capacity() < keyframeCapacity)
        {
            // what it holds is an old keyframe's bytes at most: don't copy them over
            keyframe.clear();
            keyframe.reserve(keyframeCapacity);
        }
        keyframe.resize(keyframe.capacity());
        CoreRollbackState fullState{};
        bool captured = CoreRollbackSaveFullStateInto(fullState, keyframe.data(),
                static_cast<int>(std::min<size_t>(keyframe.size(), INT_MAX)), save.frame) &&
            fullState.buffer == keyframe.data() && fullState.len > 0 &&
            static_cast<size_t>(fullState.len) <= keyframe.size();
        if (captured)
        {
            keyframe.resize(static_cast<size_t>(fullState.len));
        }
        else
        {
            // Its capacity grows to this state's size, for the next keyframe.
            keyframe.clear();
            fullState = {};
            if (CoreRollbackSaveFullStateInto(fullState, nullptr, 0, save.frame) &&
                fullState.buffer != nullptr && fullState.len > 0)
            {
                keyframe.assign(fullState.buffer, fullState.buffer + fullState.len);
                captured = true;
            }
            CoreRollbackFreeGameState(fullState);
        }
        if (captured)
        {
            g_GekkoKeyframePendingLiveFrame = save.frame;
            g_GekkoKeyframePending = true;
            g_GekkoKeyframeRequested.store(false, std::memory_order_relaxed);
            // This diagnostic is intentionally opt-in: repeatedly hashing savestates is
            // too expensive for normal live broadcasting.
            g_GekkoSpectateProbeStartFrame = kSpectateProbeEnabled ? save.frame : -1;
            if (g_GekkoLogEnabled)
            {
                std::ostringstream stream;
                stream << "keyframe snapshot frame=" << save.frame
                       << " full_len=" << keyframe.size() << " rollback_len=" << state.len;
                write_gekko_log(stream.str());
            }
        }
    }

    // Spectate divergence probe (diagnostic): hash the broadcaster's confirmed state for
    // the keyframe frame and the following frames so a spectator's replayed-state hashes
    // can be diffed against them (see Emulation.cpp). Rollback can re-save a frame more
    // than once; when reading the log, take the LAST hash logged per frame number.
    if (g_GekkoSpectateProbeStartFrame >= 0 &&
        save.frame >= g_GekkoSpectateProbeStartFrame &&
        save.frame <= g_GekkoSpectateProbeStartFrame + kSpectateProbeWindow)
    {
        const uint64_t h = rmgk_gekko::hash_bytes(save.state, static_cast<size_t>(state.len));
        std::ostringstream stream;
        stream << "spectate_probe side=host frame=" << save.frame
               << " hash=" << std::hex << h << std::dec
               << " len=" << state.len;
        rmgk_gekko::write_spectate_probe(stream.str());
    }

    // A save state the player asked for: the same kind of copy, of this frame.
    user_save_capture(save.frame);

    return true;
}

bool load_gekko_state(const GekkoGameEvent* event)
{
    user_save_on_load(event->data.load.frame);
    const bool timingEnabled =
        g_GekkoLogEnabled || g_RmgkPacingTraceEnabled;
    const auto beginTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    CoreRollbackState state;
    state.buffer = event->data.load.state;
    state.len = static_cast<int>(event->data.load.state_len);
    state.frame = event->data.load.frame;
    if (!CoreRollbackLoadGameState(state))
    {
        g_GekkoLastLoadStateUs = timingEnabled
            ? std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - beginTime).count()
            : 0;
        std::ostringstream stream;
        stream << "load_state result=fail elapsed_us=" << g_GekkoLastLoadStateUs;
        write_gekko_log(stream.str());
        return false;
    }
    rmgk::replay::OnRollbackLoadFast(event->data.load.frame);
    g_GekkoLastLoadStateUs = timingEnabled
        ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - beginTime).count()
        : 0;

    if (g_GekkoLogEnabled && (g_GekkoLogFrames < kGekkoMaxLoggedFrames || g_GekkoLastLoadStateUs >= 2000))
    {
        std::ostringstream stream;
        stream << "load_state result=ok frame=" << event->data.load.frame
               << " len=" << event->data.load.state_len
               << " elapsed_us=" << g_GekkoLastLoadStateUs;
        write_gekko_log(stream.str());
    }
    return true;
}

// Session start: the new session runs the delay and window it was started
// with, and re-reads whatever live values are set from its first frame.
void reset_live_settings(int localDelay, int predictionWindow)
{
    g_GekkoLiveLocalDelaySeen = -1;
    g_GekkoLivePredictionWindowSeen = -1;
    g_GekkoLocalDelay = localDelay;
    g_GekkoTargetLocalDelay = localDelay;
    g_GekkoPredictionWindow = predictionWindow;
    g_GekkoPreviousSampledInputs.clear();
    g_GekkoDelayStepWaitFrames = 0;
}

// Pick up live values set since the last frame. A new prediction window applies
// now: GekkoNet grows its rollback storage before any prediction can use the
// extra frames, and a smaller window only stops new predictions early. A new
// delay only becomes the target that step_local_delay() moves toward.
void apply_live_settings()
{
    const int window = g_GekkoLivePredictionWindow.load(std::memory_order_relaxed);
    if (window != g_GekkoLivePredictionWindowSeen)
    {
        g_GekkoLivePredictionWindowSeen = window;
        const int clampedWindow = std::clamp(window, 1, kGekkoMaxPredictionWindow);
        if (window >= 0 && clampedWindow != g_GekkoPredictionWindow)
        {
            const bool applied = gekko_set_prediction_window(g_GekkoSession,
                static_cast<unsigned char>(clampedWindow));
            std::ostringstream stream;
            stream << "prediction_window change from=" << g_GekkoPredictionWindow
                   << " to=" << clampedWindow
                   << " result=" << (applied ? "ok" : "fail");
            write_gekko_stall_log(stream.str());
            if (applied)
            {
                g_GekkoPredictionWindow = clampedWindow;
                fblock::set_horizon(clampedWindow);
            }
        }
    }

    const int delay = g_GekkoLiveLocalDelay.load(std::memory_order_relaxed);
    if (delay != g_GekkoLiveLocalDelaySeen)
    {
        g_GekkoLiveLocalDelaySeen = delay;
        const int clampedDelay = std::clamp(delay, 0, 10);
        if (delay >= 0 && clampedDelay != g_GekkoTargetLocalDelay)
        {
            std::ostringstream stream;
            stream << "local_delay target from=" << g_GekkoTargetLocalDelay
                   << " to=" << clampedDelay
                   << " current=" << g_GekkoLocalDelay;
            write_gekko_stall_log(stream.str());
            g_GekkoTargetLocalDelay = clampedDelay;
            g_GekkoDelayStepWaitFrames = 0;
        }
    }
}

// Move the local input delay one frame toward g_GekkoTargetLocalDelay, before
// this frame's input is added. GekkoNet keeps the input stream sequential:
// raising the delay sends the last input once more, lowering it discards the
// input added this frame. Either way every peer receives the same stream, so
// the change can't desync; one frame per step stretches the input over a
// raise instead of freezing it, and a lowering step waits for a frame it can
// discard losslessly (see kGekkoDelayStepMaxWaitFrames).
void step_local_delay(const std::vector<uint32_t>& sampledInputs)
{
    const bool inputRepeated = sampledInputs == g_GekkoPreviousSampledInputs;
    g_GekkoPreviousSampledInputs = sampledInputs;
    if (g_GekkoLocalDelay == g_GekkoTargetLocalDelay)
    {
        return;
    }

    const bool lowering = g_GekkoTargetLocalDelay < g_GekkoLocalDelay;
    if (lowering && !inputRepeated &&
        ++g_GekkoDelayStepWaitFrames < kGekkoDelayStepMaxWaitFrames)
    {
        return;
    }

    const int nextDelay = g_GekkoLocalDelay + (lowering ? -1 : 1);
    for (const int handle : g_GekkoLocalHandles)
    {
        if (handle >= 0)
        {
            gekko_set_local_delay(g_GekkoSession, handle, static_cast<unsigned char>(nextDelay));
        }
    }

    std::ostringstream stream;
    stream << "local_delay step from=" << g_GekkoLocalDelay
           << " to=" << nextDelay
           << " target=" << g_GekkoTargetLocalDelay
           << " waited_frames=" << g_GekkoDelayStepWaitFrames;
    write_gekko_stall_log(stream.str());
    g_GekkoLocalDelay = nextDelay;
    g_GekkoDelayStepWaitFrames = 0;
}

// ---------------------------------------------------------------------------
// Waiting for the pad's next state.
//
// Many pads deliver new states on a schedule of their own: an Xbox pad every
// 8 ms, a raphnet adapter on a slow USB port every 5-6 ms. Against 16.7 ms
// frames, the newest state at the controller read is anywhere from fresh to
// a whole interval old. The input plugin measures its own device's schedule
// (InputGetPadSchedule); when it says the next state is due within
// t = min(interval / 2, 4 ms), the read waits for it, so the frame counts
// input from up to a whole interval later for a wait that averages about a
// quarter of one. The read itself is unchanged and so are the values; the
// input goes out on average about 1 ms later. Keyboards, devices faster than
// 2 ms and schedules that aren't steady make nothing wait.
//
// A wait never takes the time this frame's own work needs before its present
// (pad_wait_latest). That work depends mostly on how many frames a rollback
// re-simulates, and GekkoNet knows a pending rollback as soon as the inputs
// that cause it arrive: the network is polled before the wait, and again
// during it, so a rollback that shows up mid-wait can cut it short.
// ---------------------------------------------------------------------------
constexpr int kPadWaitMinIntervalUs = 2000;
constexpr int kPadWaitMaxUs = 4000;
// Where rollback_period() clamps time sync's speed-up.
constexpr double kPadWaitSpeedUpLimit = 1.01;
// While a match starts, time sync catches the two sides up and often sits at
// its limit for a few seconds; that isn't this PC falling behind, so the guard
// counts from this many frames in. After that the wait stays off while time
// sync is at its limit and kPadWaitSpeedUpOffFor after.
constexpr long long kPadWaitSpeedUpGraceFrames = 600;
constexpr auto kPadWaitSpeedUpOffFor = std::chrono::seconds{1};
// The same goes for the catch-up after any frame gap (Lag Stats' hitch test: a
// stall on remote input or a local hitch, see pad_wait_frame_gap): the guard
// doesn't trip for kPadWaitSpeedUpGraceFrames after one. In testers' logs every
// frame at the limit past a match's start came within 342 frames of a gap. So
// that gaps that keep coming can't hold the guard off for good, the gap grace
// forgives at most kPadWaitGapGraceBudget frames at the limit over the last
// kPadWaitGapGraceBuckets buckets of kPadWaitGapGraceBucketFrames frames
// (3000-3600 frames): a third of a minute, where the most any tester's PC spent
// at the limit in a minute was 990 frames.
constexpr int kPadWaitGapGraceBudget = 1200;
constexpr long long kPadWaitGapGraceBucketFrames = 600;
constexpr std::size_t kPadWaitGapGraceBuckets = 6;
// While waiting, the network is polled this often.
constexpr auto kPadWaitPollStep = std::chrono::microseconds{250};
// The safety valve for a PC that is out of time: when kPadWaitLateLimit of the
// last kPadWaitLateWindow frames that waited presented late, the wait is off for
// kPadWaitLateOffFor. Skipped waits cost nothing and don't count, and neither
// do waits whose frame then stood still for remote input: the stall, not the
// wait, decides whether such a frame is late (most late waits in testers' logs).
constexpr int kPadWaitLateWindow = 32;
constexpr int kPadWaitLateLimit = 4;
constexpr auto kPadWaitLateOffFor = std::chrono::seconds{3};
// Seen pad ages go into 100 us bins up to 40 ms (the last bin holds the rest), for their p95.
constexpr int kPadAgeBinUs = 100;
constexpr int kPadAgeBins = 400;

struct PadWait
{
    InputPadScheduleFn schedule = nullptr;
    InputPadStateAgeFn stateAge = nullptr; // null for input plugins that can't tell
    bool resolved = false;
    std::chrono::steady_clock::time_point offUntil{};
    // The last kPadWaitLateWindow frames that waited, 1 = it presented late.
    std::uint32_t lateBits = 0;
    int lateCount = 0;
    // The speed-up guard's grace after a frame gap: the last frame (counted in
    // `frames`) it covers, and the frames at the limit it forgave, by bucket.
    long long gapGraceEnd = 0, gapGraceBucket = 0;
    std::array<int, kPadWaitGapGraceBuckets> gapGraceForgiven{};
    bool gapGraceLogged = false; // the current grace has forgiven a frame (and said so)
    // Session totals, for the summary line.
    long long frames = 0, offFrames = 0, unknownFrames = 0, fastFrames = 0, unsteadyFrames = 0,
        notDueFrames = 0, noBudgetFrames = 0, wanted = 0, budgetSkips = 0, waits = 0, waitUs = 0,
        maxWaitUs = 0, speedUpGraceFrames = 0, rollbackKnown = 0, cutShort = 0, lateAfterWait = 0,
        frameGaps = 0, speedUpGapGraceFrames = 0, gapGraceBudgetOut = 0, waitsStalled = 0,
        lateAfterWaitStalled = 0, scheduleKnownFrame = -1;
    int offForLate = 0, offForSpeedUp = 0;
    int intervalUs = 0, marginUs = 0;
    long long lastWaitUs = 0; // this frame's, for the verbose log and the valve
    bool stalled = false;     // this frame stood still for remote input after its wait (for the valve)
    // This frame's pad at entry to wait_for_pad_state, until the read (record_pad_age_at_read).
    struct Entry
    {
        bool valid = false;
        int control = 0;
        bool steady = false;
        int intervalUs = 0, dueInUs = 0, marginUs = 0;
        std::chrono::steady_clock::time_point at{};
        int seenUs = -1;
    } entry;
    // Pad age at the read, session totals (record_pad_age_at_read).
    long long ageSchedFrames = 0, ageSchedBeforeUs = 0, ageSchedReadUs = 0;
    long long ageSeenFrames = 0, ageSeenBeforeUs = 0, ageSeenReadUs = 0;
    std::array<std::uint32_t, kPadAgeBins> ageSeenBeforeBins{}, ageSeenReadBins{};
    // Of the frames that waited and had a seen age, those whose read got a newer state.
    long long waitsAgeKnown = 0, waitsNewState = 0;
};
PadWait g_PadWait; // emulation thread

void log_pad_wait_summary()
{
    const PadWait& wait = g_PadWait;
    if (wait.frames == 0)
        return;
    std::ostringstream stream;
    stream << "pad_wait frames=" << wait.frames << " waits=" << wait.waits
           << " wait_avg_us=" << (wait.waits ? wait.waitUs / wait.waits : 0)
           << " wait_max_us=" << wait.maxWaitUs
           << " wait_per_frame_us=" << wait.waitUs / wait.frames
           << " budget_skips=" << wait.budgetSkips << " no_budget_yet=" << wait.noBudgetFrames
           << " not_due=" << wait.notDueFrames << " unsteady=" << wait.unsteadyFrames
           << " fast=" << wait.fastFrames << " unknown=" << wait.unknownFrames
           << " off_frames=" << wait.offFrames
           << " off_for_speed_up=" << wait.offForSpeedUp
           << " interval_us=" << wait.intervalUs << " margin_us=" << wait.marginUs;
    const auto mean = [](long long sum, long long count) { return count ? std::to_string(sum / count) : std::string("-"); };
    // The upper edge of the bin the 95th percentile falls in.
    const auto p95 = [](const std::array<std::uint32_t, kPadAgeBins>& bins, long long count) {
        if (count == 0)
            return std::string("-");
        const long long rank = (count * 95 + 99) / 100;
        long long seen = 0;
        int bin = 0;
        while (bin < kPadAgeBins - 1 && (seen += bins[bin]) < rank)
            ++bin;
        return std::to_string(static_cast<long long>(bin + 1) * kPadAgeBinUs);
    };
    stream << " age_sched_before_us=" << mean(wait.ageSchedBeforeUs, wait.ageSchedFrames)
           << " age_sched_read_us=" << mean(wait.ageSchedReadUs, wait.ageSchedFrames)
           << " age_sched_frames=" << wait.ageSchedFrames;
    if (wait.stateAge == nullptr)
    {
        stream << " age_seen_before_us=absent age_seen_before_p95_us=absent age_seen_read_us=absent"
               << " age_seen_read_p95_us=absent age_seen_frames=absent";
    }
    else
    {
        stream << " age_seen_before_us=" << mean(wait.ageSeenBeforeUs, wait.ageSeenFrames)
               << " age_seen_before_p95_us=" << p95(wait.ageSeenBeforeBins, wait.ageSeenFrames)
               << " age_seen_read_us=" << mean(wait.ageSeenReadUs, wait.ageSeenFrames)
               << " age_seen_read_p95_us=" << p95(wait.ageSeenReadBins, wait.ageSeenFrames)
               << " age_seen_frames=" << wait.ageSeenFrames;
    }
    if (wait.stateAge == nullptr)
        stream << " waits_new_state=absent waits_age_known=absent";
    else
        stream << " waits_new_state=" << wait.waitsNewState << " waits_age_known=" << wait.waitsAgeKnown;
    stream << " rollback_known=" << wait.rollbackKnown << " cut_short=" << wait.cutShort
           << " late_after_wait=" << wait.lateAfterWait << " off_for_late=" << wait.offForLate
           << " speed_up_ignored_frames=" << wait.speedUpGraceFrames
           << " swap_blocked_frames=" << g_SwapBlock.blockedFrames << " swap_blocked_entries=" << g_SwapBlock.entries
           << " frame_gaps=" << wait.frameGaps << " speed_up_gap_grace_frames=" << wait.speedUpGapGraceFrames
           << " gap_grace_budget_out_frames=" << wait.gapGraceBudgetOut
           << " waits_stalled=" << wait.waitsStalled << " late_after_wait_stalled=" << wait.lateAfterWaitStalled
           << " schedule_known_frame=" << wait.scheduleKnownFrame;
    write_gekko_stall_log(stream.str());
}

// A frame gap as Lag Stats counts one (kLagHitchPeriods or longer, a stall on
// remote input or a local hitch), or a late join's hold: this PC fell behind,
// and time sync's speed-up after it is a catch-up. Called at the end of the
// begin phase of the frame after the gap, so the grace starts with the next one.
void pad_wait_frame_gap()
{
    PadWait& wait = g_PadWait;
    ++wait.frameGaps;
    wait.gapGraceEnd = wait.frames + kPadWaitSpeedUpGraceFrames;
    wait.gapGraceLogged = false;
}

// Whether a frame at time sync's speed-up limit falls in the grace after a frame
// gap with budget left (see kPadWaitGapGraceBudget); if so it is counted against it.
bool pad_wait_gap_grace(PadWait& wait)
{
    if (wait.frames > wait.gapGraceEnd)
        return false;
    const long long bucket = wait.frames / kPadWaitGapGraceBucketFrames;
    const auto buckets = static_cast<long long>(kPadWaitGapGraceBuckets);
    // Empty the buckets the window has moved on to since the last count.
    for (long long b = wait.gapGraceBucket + 1; b <= bucket && b <= wait.gapGraceBucket + buckets; ++b)
        wait.gapGraceForgiven[static_cast<std::size_t>(b % buckets)] = 0;
    wait.gapGraceBucket = std::max(wait.gapGraceBucket, bucket);
    int forgiven = 0;
    for (const int count : wait.gapGraceForgiven)
        forgiven += count;
    if (forgiven >= kPadWaitGapGraceBudget)
    {
        ++wait.gapGraceBudgetOut;
        return false;
    }
    ++wait.gapGraceForgiven[static_cast<std::size_t>(bucket % buckets)];
    ++wait.speedUpGapGraceFrames;
    if (!wait.gapGraceLogged)
    {
        // Once per grace, where today's guard would have tripped.
        wait.gapGraceLogged = true;
        std::ostringstream stream;
        stream << "pad_wait speed_up_limit ignored reason=after_frame_gap frames_since_gap="
               << wait.frames - (wait.gapGraceEnd - kPadWaitSpeedUpGraceFrames)
               << " forgiven_in_window=" << forgiven + 1;
        write_gekko_stall_log(stream.str());
    }
    return true;
}

// How old the newest pad state is at the controller read: at entry to
// wait_for_pad_state (where the read would be without a wait) and right after
// the read (submit_local_input). Every frame that asked the schedule comes
// here, whether it waited or not.
//  - Predicted, any input plugin with a schedule: time since the schedule's last
//    state arrival (grid point + margin), on frames whose schedule is steady and
//    at least kPadWaitMinIntervalUs.
//  - Seen, input plugins with InputGetPadStateAgeUs: time since the plugin saw
//    the newest state (RMG-Input: saw the state change; the GameCube adapter
//    and raphnet plugins: got the newest report), on frames where that was
//    less than 1.5 intervals before entry (a pad held still has no meaningful
//    age). RMG-Input's sample thread looks about every millisecond and the read
//    stamps a change it finds itself, but a state that arrived since the last
//    of those isn't seen yet, so its figures run about half a look (~0.5 ms)
//    high, at entry and at the read alike.
//  - waits_new_state: of the frames that waited and had a seen age, those whose
//    read got a state newer than the newest one at entry.
void record_pad_age_at_read()
{
    using namespace std::chrono;
    PadWait& wait = g_PadWait;
    if (!wait.entry.valid)
        return;
    wait.entry.valid = false;
    const PadWait::Entry& e = wait.entry;
    const long long elapsedUs = std::max<long long>(0, duration_cast<microseconds>(steady_clock::now() - e.at).count());
    if (e.steady && e.intervalUs >= kPadWaitMinIntervalUs)
    {
        // The schedule's next arrival is due + margin from entry (never before
        // entry); the one before it came a whole interval earlier.
        const long long untilArrivalUs = std::clamp<long long>(
            static_cast<long long>(e.dueInUs) + std::max(e.marginUs, 0), 0, e.intervalUs);
        const long long beforeUs = (e.intervalUs - untilArrivalUs) % e.intervalUs;
        ++wait.ageSchedFrames;
        wait.ageSchedBeforeUs += beforeUs;
        wait.ageSchedReadUs += (beforeUs + elapsedUs) % e.intervalUs;
    }
    if (wait.stateAge != nullptr && e.seenUs >= 0 && e.intervalUs > 0 &&
        e.seenUs < e.intervalUs + e.intervalUs / 2)
    {
        const int seenReadUs = wait.stateAge(e.control);
        if (seenReadUs >= 0)
        {
            ++wait.ageSeenFrames;
            wait.ageSeenBeforeUs += e.seenUs;
            wait.ageSeenReadUs += seenReadUs;
            ++wait.ageSeenBeforeBins[std::min(e.seenUs / kPadAgeBinUs, kPadAgeBins - 1)];
            ++wait.ageSeenReadBins[std::min(seenReadUs / kPadAgeBinUs, kPadAgeBins - 1)];
            if (wait.lastWaitUs > 0)
            {
                // The same state would be elapsed older now; 50 us for rounding.
                ++wait.waitsAgeKnown;
                if (seenReadUs + 50 < e.seenUs + elapsedUs)
                    ++wait.waitsNewState;
            }
        }
    }
}

// The latest moment a pad wait may end and still leave this frame's own work
// its room before the present deadline. The room is planned from the most work
// of the last 16 frames that re-simulated as many frames as this one will
// (depth: what GekkoNet knows is pending), plus 2 ms, at least 2.5 ms; a
// deeper rollback's frames stand in while there are fewer than 4 of them.
// Without those, the plan frame_work_latest uses: the most work of any recent
// frame plus 1 ms, at least 4 ms. False until the pacer has timed enough frames.
bool pad_wait_latest(int depth, std::chrono::steady_clock::time_point& latest)
{
    using namespace std::chrono;
    if (!g_RollbackPresentPacerInitialized || !g_LagMeter.pacerRan || !g_LobbyTiming.recentWork.back().count())
        return false;
    steady_clock::duration reserve{};
    bool planned = false;
    for (int bucket = std::min(std::max(depth, 0), 7); bucket < 8 && !planned; bucket++)
    {
        const int count = g_LobbyTiming.workByDepthCount[static_cast<size_t>(bucket)];
        if (count < 4)
            continue;
        const auto& work = g_LobbyTiming.workByDepth[static_cast<size_t>(bucket)];
        const auto worst = *std::max_element(work.begin(), work.begin() + count);
        reserve = std::max<steady_clock::duration>(microseconds{2500}, worst + milliseconds{2});
        planned = true;
    }
    if (!planned)
    {
        const auto worst = *std::max_element(g_LobbyTiming.recentWork.begin(), g_LobbyTiming.recentWork.end());
        reserve = std::max<steady_clock::duration>(milliseconds{4}, worst + milliseconds{1});
    }
    const auto period = rollback_period();
    latest = g_RollbackPresentTargetTime + period - present_lead(period) - reserve;
    return true;
}

// The wait itself, in steps of kPadWaitPollStep with a network poll after each:
// a rollback that shows up meanwhile brings its work forward, and the wait ends
// where the plan for that rollback says. Returns the time waited.
long long pad_wait_until(PadWait& wait, std::chrono::steady_clock::time_point target, int depth)
{
    using namespace std::chrono;
    const auto start = steady_clock::now();
    for (auto now = start; now < target; now = steady_clock::now())
    {
        wait_for_frame_phase(std::min(target, now + kPadWaitPollStep));
        gekko_network_poll(g_GekkoSession);
        const int pending = gekko_pending_rollback(g_GekkoSession);
        if (pending > depth)
        {
            depth = pending;
            steady_clock::time_point latest;
            if (pad_wait_latest(depth, latest) && latest < target)
            {
                target = latest;
                ++wait.cutShort;
            }
        }
    }
    return duration_cast<microseconds>(steady_clock::now() - start).count();
}

// From the present pacer, for each real frame: whether a frame that waited for
// its pad state presented late. Too many of those and the wait goes off for a while.
void pad_wait_presented(bool late)
{
    PadWait& wait = g_PadWait;
    if (wait.lastWaitUs <= 0)
        return;
    if (late)
        ++wait.lateAfterWait;
    // A frame that stood still for remote input after its wait says nothing
    // about whether the wait fits: it stays out of the window.
    if (wait.stalled)
    {
        ++wait.waitsStalled;
        if (late)
            ++wait.lateAfterWaitStalled;
        return;
    }
    const bool dropped = (wait.lateBits >> (kPadWaitLateWindow - 1)) & 1u;
    wait.lateBits = (wait.lateBits << 1) | (late ? 1u : 0u);
    wait.lateCount += (late ? 1 : 0) - (dropped ? 1 : 0);
    if (wait.lateCount >= kPadWaitLateLimit)
    {
        ++wait.offForLate;
        wait.offUntil = std::chrono::steady_clock::now() + kPadWaitLateOffFor;
        wait.lateBits = 0;
        wait.lateCount = 0;
        write_gekko_stall_log("pad_wait off reason=late_presents for_s=3");
    }
}

void pad_wait_decide(PadWait& wait, bool steady, int intervalUs, int dueInUs, int marginUs,
                     std::chrono::steady_clock::time_point now);

// Right before a real frame's controller read, on the emulation thread. Frames
// re-run by a rollback and the game's own controller polls never come here.
void wait_for_pad_state()
{
    using namespace std::chrono;
    PadWait& wait = g_PadWait;
    wait.lastWaitUs = 0;
    wait.stalled = false;
    wait.entry.valid = false;
    if (!wait.resolved)
    {
        wait.schedule = CoreGetInputPadSchedule();
        wait.stateAge = CoreGetInputPadStateAge();
        wait.resolved = true;
    }
    if (wait.schedule == nullptr || g_GekkoDebugInputProvider)
        return;
    {
        std::lock_guard<std::mutex> lock(g_GekkoClientReplayMutex);
        if (g_GekkoClientReplayMode == ClientInputReplayMode::Playing)
            return;
    }
    // With several players on this PC, only the local player's own controller:
    // the others are read in the same call and lose nothing by it.
    const std::size_t seat = static_cast<std::size_t>(g_GekkoLocalPlayer - 1);
    if (g_GekkoLocalPlayer < 1 || seat >= g_GekkoLocalHandles.size() || g_GekkoLocalHandles[seat] < 0)
        return;
    const int control = seat < g_GekkoSeatControllers.size() ? g_GekkoSeatControllers[seat] : 0;
    if (control < 0)
        return;

    ++wait.frames;
    int intervalUs = 0, dueInUs = 0, marginUs = 0;
    // Asked even while off: asking keeps the plugin measuring.
    const bool steady = wait.schedule(control, &intervalUs, &dueInUs, &marginUs) != 0;
    if (intervalUs > 0)
    {
        wait.intervalUs = intervalUs;
        wait.marginUs = marginUs;
        if (wait.scheduleKnownFrame < 0)
            wait.scheduleKnownFrame = wait.frames;
    }

    const auto now = steady_clock::now();
    wait.entry = {true, control, steady, intervalUs, dueInUs, marginUs, now,
                  wait.stateAge != nullptr ? wait.stateAge(control) : -1};
    pad_wait_decide(wait, steady, intervalUs, dueInUs, marginUs, now);
}

// Whether this frame waits for the pad's next state, and the wait. now is
// when the schedule was asked.
void pad_wait_decide(PadWait& wait, bool steady, int intervalUs, int dueInUs, int marginUs,
                     std::chrono::steady_clock::time_point now)
{
    using namespace std::chrono;
    // Time sync at its speed-up limit: this PC is behind, and reading later adds
    // to that. Not while a match starts or a frame gap is caught up on.
    if (g_GekkoTimesyncTargetScale >= kPadWaitSpeedUpLimit - 1e-9)
    {
        if (wait.frames <= kPadWaitSpeedUpGraceFrames)
        {
            ++wait.speedUpGraceFrames;
        }
        else if (!pad_wait_gap_grace(wait))
        {
            if (now >= wait.offUntil)
            {
                ++wait.offForSpeedUp;
                write_gekko_stall_log(wait.frames <= wait.gapGraceEnd
                    ? "pad_wait off reason=speed_up_limit until=1s_after gap_grace=budget_spent"
                    : "pad_wait off reason=speed_up_limit until=1s_after");
            }
            wait.offUntil = std::max(wait.offUntil, now + kPadWaitSpeedUpOffFor);
        }
    }
    if (now < wait.offUntil)
    {
        ++wait.offFrames;
        return;
    }
    if (intervalUs <= 0)
    {
        ++wait.unknownFrames;
        return;
    }
    if (intervalUs < kPadWaitMinIntervalUs)
    {
        ++wait.fastFrames;
        return;
    }
    if (!steady)
    {
        ++wait.unsteadyFrames;
        return;
    }

    const int limitUs = std::min(intervalUs / 2, kPadWaitMaxUs);
    const int waitUs = std::min(dueInUs + std::max(marginUs, 0), limitUs);
    if (dueInUs > limitUs || waitUs <= 0)
    {
        ++wait.notDueFrames;
        return;
    }
    const auto target = now + microseconds{waitUs};
    // The rollback the next update_session will run, as far as the inputs received so far tell.
    const int depth = std::max(0, gekko_pending_rollback(g_GekkoSession));
    steady_clock::time_point latest;
    if (!pad_wait_latest(depth, latest))
    {
        ++wait.noBudgetFrames;
        return;
    }

    // Never into the room the frame's own work needs before the present. A
    // skip costs nothing: the read just happens now.
    ++wait.wanted;
    if (depth > 0)
        ++wait.rollbackKnown;
    if (target > latest)
    {
        ++wait.budgetSkips;
        return;
    }
    const long long waited = pad_wait_until(wait, target, depth);
    ++wait.waits;
    wait.waitUs += waited;
    wait.maxWaitUs = std::max(wait.maxWaitUs, waited);
    wait.lastWaitUs = waited;
}

// Whether anyone plays on this PC (rmgk_gekko::local_input_changes). The
// detector is the emulation thread's alone; the count is all that leaves it.
static LobbyInputActivity g_InputActivity;
static std::atomic<bool> g_InputActivityRestart{true};
static std::atomic<std::uint64_t> g_InputActivityChanges{0};

// Read-only: looks at what this frame sampled for the controllers played on
// this PC, and changes nothing that's sent or played.
static void note_input_activity(const std::vector<uint32_t>& physicalInputs, bool localOnlySession)
{
    if (g_InputActivityRestart.exchange(false, std::memory_order_relaxed))
    {
        g_InputActivity.reset();
    }
    bool active = false;
    for (int player = 1; player <= g_GekkoPlayers; player++)
    {
        const size_t playerIndex = static_cast<size_t>(player - 1);
        if (playerIndex >= g_GekkoLocalHandles.size() || g_GekkoLocalHandles[playerIndex] < 0)
        {
            continue;
        }
        const int controller = !g_GekkoSeatControllers.empty() ? g_GekkoSeatControllers[playerIndex]
            : localOnlySession ? static_cast<int>(playerIndex) : 0;
        if (controller < 0 || static_cast<size_t>(controller) >= physicalInputs.size())
        {
            continue;
        }
        active = g_InputActivity.observe(controller, physicalInputs[static_cast<size_t>(controller)]) || active;
    }
    if (active)
    {
        g_InputActivityChanges.fetch_add(1, std::memory_order_relaxed);
    }
}

bool submit_local_input()
{
    // Several local controllers without a seat table: the local testing session.
    // A host alone in a lobby match has one, in whichever seat they sit.
    const bool localOnlySession = g_GekkoSeatControllers.empty() && g_GekkoRemoteHandle < 0 &&
        std::count_if(g_GekkoLocalHandles.begin(), g_GekkoLocalHandles.end(),
            [](int handle) { return handle >= 0; }) > 1;
    int samplePlayers = localOnlySession ? g_GekkoPlayers : 1;
    for (const int controller : g_GekkoSeatControllers)
    {
        samplePlayers = std::max(samplePlayers, controller + 1);
    }
    std::vector<uint32_t> physicalInputs(static_cast<size_t>(std::max(samplePlayers, 1)), 0);
    if (!CoreRollbackSampleInput(physicalInputs.data(), g_GekkoInputSize, samplePlayers))
    {
        write_gekko_log("add_local_input sample=fail");
        return false;
    }
    const auto sampleCompleteUs = g_RmgkPacingTraceEnabled ? rmgk_pacing_trace_now_us() : -1;
    note_input_activity(physicalInputs, localOnlySession);
    const int sampledDelay = g_GekkoLocalDelay;
    step_local_delay(physicalInputs);

    bool submitted = false;

    for (int player = 1; player <= g_GekkoPlayers; player++)
    {
        const size_t playerIndex = static_cast<size_t>(player - 1);
        const int handle = playerIndex < g_GekkoLocalHandles.size() ? g_GekkoLocalHandles[playerIndex] : -1;
        if (handle < 0)
        {
            continue;
        }

        const int controller = !g_GekkoSeatControllers.empty() ? g_GekkoSeatControllers[playerIndex]
            : localOnlySession ? static_cast<int>(playerIndex) : 0;
        uint32_t input = physicalInputs[static_cast<size_t>(controller)];
        const bool replayableSeat = !localOnlySession && player == g_GekkoLocalPlayer;
        {
            std::lock_guard<std::mutex> lock(g_GekkoClientReplayMutex);
            if (replayableSeat && g_GekkoLocalPlayer > 1 && g_GekkoClientReplayMode == ClientInputReplayMode::Recording)
            {
                g_GekkoClientReplayInputs.push_back(input);
                if (g_GekkoClientReplayInputs.size() >= kGekkoClientReplayFrames)
                {
                    g_GekkoClientReplayMode = ClientInputReplayMode::Playing;
                    g_GekkoClientReplayIndex = 0;
                    write_gekko_log("client_input_replay mode=playing recorded_frames=600");
                }
            }
            else if (replayableSeat && g_GekkoLocalPlayer > 1 && g_GekkoClientReplayMode == ClientInputReplayMode::Playing &&
                !g_GekkoClientReplayInputs.empty())
            {
                input = g_GekkoClientReplayInputs[g_GekkoClientReplayIndex++];
                if (g_GekkoClientReplayIndex >= g_GekkoClientReplayInputs.size())
                {
                    g_GekkoClientReplayIndex = 0;
                }
            }
            if (sampleCompleteUs >= 0 && player == g_GekkoLocalPlayer && !g_GekkoDebugInputProvider &&
                g_GekkoClientReplayMode != ClientInputReplayMode::Playing && g_GekkoLocalDelay >= sampledDelay)
            {
                // A decrease drops this read. Padding inserted by an increase
                // has no corresponding physical read of its own.
                const int target = gekko_current_frame(g_GekkoSession) + g_GekkoLocalDelay;
                auto& sample = g_TraceLocalSamples[static_cast<std::size_t>(target) % g_TraceLocalSamples.size()];
                if (sample.frame != target)
                    sample = {target, g_GekkoLocalDelay, sampleCompleteUs};
            }
            // The next official sample is assigned current + 1 + local delay.
            // During a delay transition or input replay its source/target can differ.
#ifdef NETPLAY
            if (g_GekkoUsingIceAdapter && player == g_GekkoLocalPlayer) {
                const bool liveInput = g_GekkoLocalDelay == g_GekkoTargetLocalDelay &&
                    g_GekkoClientReplayMode != ClientInputReplayMode::Playing && !g_GekkoDebugInputProvider;
                LobbyButtonHints::arm(gekko_current_frame(g_GekkoSession), g_GekkoLocalDelay, input, liveInput, controller);
            }
#endif
        }
        // only a script could make this one up
        if (g_GekkoUnplugsPorts && input == CoreNetplayPortUnplugged)
        {
            input = 0;
        }
        gekko_add_local_input(g_GekkoSession, handle, &input);
        submitted = true;

        if (player != g_GekkoLocalPlayer)
        {
            continue;
        }

        const bool changed = input != g_GekkoLastSubmittedInput;
        if (changed)
        {
            g_GekkoLocalInputLogRepeats = 0;
        }
        else
        {
            g_GekkoLocalInputLogRepeats++;
        }

        if (g_GekkoLogEnabled &&
            (changed || g_GekkoLocalInputLogRepeats <= 20 || (g_GekkoLocalInputLogRepeats % 60) == 0))
        {
            std::ostringstream stream;
            stream << "add_local_input local_player=" << player
                   << " handle=" << handle
                   << " physical_p" << (controller + 1) << "=" << hex_input(input)
                   << " repeat=" << g_GekkoLocalInputLogRepeats;
            write_gekko_log(stream.str());
        }
        g_GekkoLastSubmittedInput = input;
    }

    return submitted;
}

bool latch_gekko_input(const GekkoGameEvent* event)
{
    // GekkoNet's blob is packed by handle — one entry per actor. The latched
    // buffer we hand the PIF is packed by port — one entry per seat, including
    // the empty ones.
    const int actorBytes = g_GekkoActors * g_GekkoInputSize;
    const int expectedBytes = g_GekkoPlayers * g_GekkoInputSize;
    if (event->data.adv.inputs == nullptr || static_cast<int>(event->data.adv.input_len) < actorBytes)
    {
        write_gekko_log("sync_input result=fail reason=shape");
        return false;
    }

    if (static_cast<int>(g_GekkoLatchedInput.size()) != expectedBytes)
    {
        g_GekkoLatchedInput.resize(static_cast<size_t>(expectedBytes));
    }
    std::memset(g_GekkoLatchedInput.data(), 0, static_cast<size_t>(expectedBytes));
    for (int player = 1; player <= g_GekkoPlayers; player++)
    {
        const size_t playerIndex = static_cast<size_t>(player - 1);
        const int handle = playerIndex < g_GekkoPlayerHandles.size() ? g_GekkoPlayerHandles[playerIndex] : -1;
        // handle == -1 is an intentionally empty seat (a gap below an occupied
        // port). start_lobby_session already proved every *occupied* seat got an
        // actor, so a hole here is by design: a port without a controller, or in
        // a match that has one in every port, the memset zeros, which the N64
        // reads as a controller holding nothing.
        if (handle < 0)
        {
            if (g_GekkoUnplugsPorts)
            {
                std::memcpy(g_GekkoLatchedInput.data() + (playerIndex * static_cast<size_t>(g_GekkoInputSize)),
                    &CoreNetplayPortUnplugged, sizeof(CoreNetplayPortUnplugged));
            }
            continue;
        }
        if (handle >= g_GekkoActors)
        {
            write_gekko_log("sync_input result=fail reason=handle_map");
            return false;
        }

        std::memcpy(g_GekkoLatchedInput.data() + (playerIndex * static_cast<size_t>(g_GekkoInputSize)),
            event->data.adv.inputs + (handle * g_GekkoInputSize),
            static_cast<size_t>(g_GekkoInputSize));
    }
    g_GekkoHasLatchedInput = true;

    if (g_GekkoDebugInputProvider != nullptr)
    {
        std::vector<uint32_t> debugInputs(static_cast<size_t>(g_GekkoPlayers), 0);
        for (int player = 0; player < g_GekkoPlayers; player++)
        {
            std::memcpy(&debugInputs[static_cast<size_t>(player)],
                g_GekkoLatchedInput.data() + (player * g_GekkoInputSize),
                std::min(g_GekkoInputSize, static_cast<int>(sizeof(uint32_t))));
        }

        if (!g_GekkoDebugInputProvider(debugInputs.data(), g_GekkoPlayers, g_GekkoDebugUserData))
        {
            write_gekko_log("sync_input result=fail reason=debug_provider");
            return false;
        }

        std::memset(g_GekkoLatchedInput.data(), 0, static_cast<size_t>(expectedBytes));
        for (int player = 0; player < g_GekkoPlayers; player++)
        {
            std::memcpy(g_GekkoLatchedInput.data() + (player * g_GekkoInputSize),
                &debugInputs[static_cast<size_t>(player)],
                std::min(g_GekkoInputSize, static_cast<int>(sizeof(uint32_t))));
        }
    }

#ifdef RMGK_HAVE_P2P_TRANSPORT
    // This run may not read the controllers, although the one with the
    // predicted inputs did. Only the last run says whether a frame has a record.
    if (event->data.adv.rolling_back)
    {
        g_GekkoFrameInputBuffer.erase(event->data.adv.frame);
    }
#endif

    // Remember which frame/flags this latched input belongs to so that
    // synchronize_input — invoked from the rollback PIF callback only when
    // the game actually issues a JCMD_CONTROLLER_READ that frame — can push
    // it to the per-frame recording buffer. Pushing here instead would record
    // one entry per gekko advance regardless of whether the emulator polled
    // the controller, which drifts against playback (PlaybackBuffer consumes
    // one entry per PIF poll) and silently desyncs the .krec.
    g_GekkoLatchedFrame = event->data.adv.frame;
    g_GekkoLatchedRunningAhead = event->data.adv.running_ahead;
    if (!event->data.adv.running_ahead && event->data.adv.frame >= 0)
    {
        RanGekkoFrame& ran = g_GekkoRanFrames[static_cast<size_t>(event->data.adv.frame) % g_GekkoRanFrames.size()];
        ran.frame = event->data.adv.frame;
        ran.input = g_GekkoLatchedInput;
        ran.save = {};
    }

    if (g_GekkoLogEnabled &&
        (g_GekkoLogFrames < kGekkoMaxLoggedFrames || g_GekkoLatchedInput != g_GekkoLastLatchedInput))
    {
        std::ostringstream stream;
        stream << "sync_input result=ok frame=" << event->data.adv.frame
               << " rolling_back=" << (event->data.adv.rolling_back ? "true" : "false")
               << " running_ahead=" << (event->data.adv.running_ahead ? "true" : "false");
        for (int player = 0; player < g_GekkoPlayers; player++)
        {
            uint32_t input = 0;
            std::memcpy(&input, g_GekkoLatchedInput.data() + (player * g_GekkoInputSize),
                std::min(g_GekkoInputSize, static_cast<int>(sizeof(input))));
            stream << " p" << (player + 1) << "=" << hex_input(input);
        }
        write_gekko_log(stream.str());
        g_GekkoLastLatchedInput = g_GekkoLatchedInput;
        g_GekkoLogFrames++;
    }
    return true;
}

bool is_local_seat(int slot);

// A player who leaves the new session unplugs their controller, on every PC at
// the frame they agree on. After gekko_start.
void set_left_player_input()
{
    if (g_GekkoUnplugsPorts)
    {
        gekko_set_disconnected_input(g_GekkoSession, &CoreNetplayPortUnplugged);
    }
}

// Whether every remote player's input through `frame` has arrived. Inputs that
// have arrived are never predicted, so no rollback can begin at or before it.
bool remote_inputs_received_through(int frame)
{
    if (g_GekkoSession == nullptr)
    {
        return false;
    }
    for (int player = 1; player <= g_GekkoPlayers; player++)
    {
        if (is_local_seat(player) || player > static_cast<int>(g_GekkoPlayerHandles.size()))
        {
            continue;
        }
        const int handle = g_GekkoPlayerHandles[static_cast<size_t>(player - 1)];
        if (handle < 0)
        {
            continue;
        }
        GekkoPeerStats stats = {};
        if (!gekko_peer_stats(g_GekkoSession, handle, &stats) || stats.last_received_frame < frame)
        {
            return false;
        }
    }
    return true;
}

// Runs a visible frame's save on the next frame, after its network poll and
// controller read but before any event of the next update. Nothing changes the
// emulator in between, and by then an input that makes the state unneeded may
// have arrived. Doing it here also keeps the copy off the controller read.
bool process_pending_saves()
{
    const bool timingEnabled =
        g_GekkoLogEnabled || g_RmgkPacingTraceEnabled;
    const auto beginTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    const size_t pendingCount = g_GekkoPendingSaves.size();
    for (auto& save : g_GekkoPendingSaves)
    {
        // A load of this frame would begin a rollback at the next one.
        if (!save.stateOptional && remote_inputs_received_through(save.frame + 1))
        {
            save.stateOptional = true;
        }
        if (!save_gekko_state(save))
        {
            g_GekkoPendingSaves.clear();
            return false;
        }
    }
    g_GekkoPendingSaves.clear();
    g_GekkoLastPendingSaveUs = timingEnabled
        ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - beginTime).count()
        : 0;
    if (g_GekkoLogEnabled && pendingCount > 0)
    {
        std::ostringstream stream;
        stream << "pending_saves result=ok count=" << pendingCount
               << " elapsed_us=" << g_GekkoLastPendingSaveUs
               << " last_save_us=" << g_GekkoLastSaveStateUs;
        write_gekko_log(stream.str());
    }
    return true;
}

// Whether this PC plays a seat (1-indexed).
bool is_local_seat(int slot)
{
    if (slot == g_GekkoLocalPlayer)
    {
        return true;
    }
    return slot >= 1 && static_cast<size_t>(slot) <= g_GekkoSeatControllers.size() &&
        g_GekkoSeatControllers[static_cast<size_t>(slot - 1)] >= 0;
}

// How many actors this PC adds to a session.
int local_seat_count()
{
    if (g_GekkoSeatControllers.empty())
    {
        return 1;
    }
    return static_cast<int>(std::count_if(g_GekkoSeatControllers.begin(), g_GekkoSeatControllers.end(),
        [](int controller) { return controller >= 0; }));
}

// Append per-peer GekkoNet network stats (one labelled segment per remote actor)
// to a log stream. The session only exposes counters per handle via
// gekko_network_stats(), and the rest of this file historically logged just
// g_GekkoRemoteHandle (the FIRST remote) — blind to peers 2 and 3 in a 4-player
// mesh. Since the local sim blocks until EVERY peer's input arrives, a freeze is
// almost always one specific peer stalling; logging all of them lets a single
// logging client name the culprit (whichever peer's kb_recv flatlines / ping goes
// stale during the stall).
void append_peer_network_stats(std::ostringstream& stream)
{
    if (g_GekkoSession == nullptr)
    {
        return;
    }
    for (int player = 1; player <= g_GekkoPlayers; player++)
    {
        if (is_local_seat(player))
        {
            continue;
        }
        if (player > static_cast<int>(g_GekkoPlayerHandles.size()))
        {
            continue;
        }
        const int handle = g_GekkoPlayerHandles[static_cast<size_t>(player - 1)];
        if (handle < 0)
        {
            continue;
        }
        GekkoNetworkStats stats = {};
        gekko_network_stats(g_GekkoSession, handle, &stats);
        stream << " peer" << player << "_handle=" << handle
               << " peer" << player << "_ping_ms=" << stats.last_ping
               << " peer" << player << "_avg_ping_ms=" << std::fixed << std::setprecision(1) << stats.avg_ping
               << " peer" << player << "_jitter_ms=" << stats.jitter
               << " peer" << player << "_kb_sent=" << std::setprecision(2) << stats.kb_sent
               << " peer" << player << "_kb_recv=" << stats.kb_received;
    }
}

// Run this frame early if it is a catch-up frame (see kGekkoCatchUpThresholdFrames).
// Called once per real frame, before the pad and remote input waits: they plan
// around the present deadline this moves.
void apply_gekko_catch_up(bool isSampleFrame)
{
    if (g_GekkoTimesyncSampleCounter < kGekkoCatchUpStartFrames || !g_RollbackPresentPacerInitialized)
    {
        g_GekkoCatchUpFramesLeft = 0;
        g_GekkoCatchUpNextCheck = 0;
        g_GekkoCatchUpOwed = 0;
        return;
    }
    // While the driver holds each swap for the display, a frame can't be early.
    if (isSampleFrame && g_GekkoTimesyncSampleCounter >= g_GekkoCatchUpNextCheck && !g_SwapBlock.blocked)
    {
        // The peer furthest ahead of us counts: gekko_frames_ahead() averages
        // over the peers, which hides a gap to only one of them.
        double framesBehind = 0.0;
        lag_for_each_remote([&framesBehind](int, const GekkoPeerStats& peer) {
            framesBehind = std::max(framesBehind, -static_cast<double>(peer.frames_ahead));
        });
        if (framesBehind > kGekkoCatchUpThresholdFrames)
        {
            // Sit out the next check: frames_ahead averages 26 frames, half of them
            // the peer's late reports, so it would still count the gap this closes.
            g_GekkoCatchUpNextCheck = g_GekkoTimesyncSampleCounter + 2 * kGekkoAsymTimesyncIntervalFrames;
            // Slippi's count: 2 frames from 1.6 behind, 3 from 2.6.
            g_GekkoCatchUpFramesLeft = std::min(
                static_cast<int>(framesBehind - kGekkoCatchUpThresholdFrames) + 2, kGekkoCatchUpMaxFrames);
            std::ostringstream stream;
            stream << "catch_up frames=" << g_GekkoCatchUpFramesLeft
                   << " frames_behind=" << std::fixed << std::setprecision(2) << framesBehind;
            write_gekko_stall_log(stream.str());
        }
    }
    if (g_GekkoCatchUpFramesLeft > 0 && g_GekkoTimesyncSampleCounter % kGekkoCatchUpSpacingFrames == 0)
    {
        g_GekkoCatchUpFramesLeft--;
        g_GekkoCatchUpOwed++;
        g_RollbackPresentTargetTime -= rollback_period();
    }
}

void apply_gekko_frame_pacing()
{
    // Read the delay-balanced frame error every call (cheap, just a member
    // access in GekkoSession) but only recompute the target scale on sample
    // frames. With unequal local delays, zero intentionally means the
    // lower-delay peer is numerically ahead by the delay difference. The
    // per-frame lerp below carries the speed scale toward the cached target
    // between samples. Both the sample cadence and the target computation depend
    // on the active pacing model (see GekkoPacingMode); the lerp tail is shared.
    const float framesAhead = gekko_frames_ahead(g_GekkoSession);
    const bool asymmetric = (g_GekkoPacingMode == GekkoPacingMode::Asymmetric);
    const int intervalFrames =
        asymmetric ? kGekkoAsymTimesyncIntervalFrames : kGekkoSymTimesyncIntervalFrames;
    const double lerp = asymmetric ? kGekkoAsymTimesyncLerp : kGekkoSymTimesyncLerp;
    const bool isSampleFrame =
        (g_GekkoTimesyncSampleCounter % intervalFrames) == 0;
    if (isSampleFrame)
    {
        if (asymmetric)
        {
            // Asymmetric correction: the behind player speeds up at twice the
            // authority the ahead player slows down, with a deadzone biased
            // toward sitting slightly ahead. Ramp linearly to the cap over the
            // configured frame window, matching Slippi's shouldAdvanceOnlineFrame.
            double deviation = 0.0;
            if (framesAhead < -kGekkoAsymTimesyncBehindDeadzone)
            {
                const double multiplier =
                    std::min(-static_cast<double>(framesAhead) / kGekkoAsymTimesyncSpeedUpWindow, 1.0);
                deviation = multiplier * kGekkoAsymTimesyncMaxSpeedUp;
            }
            else if (framesAhead > kGekkoAsymTimesyncAheadDeadzone)
            {
                const double multiplier =
                    std::min(static_cast<double>(framesAhead) / kGekkoAsymTimesyncSlowDownWindow, 1.0);
                deviation = multiplier * -kGekkoAsymTimesyncMaxSlowDown;
            }
            g_GekkoTimesyncTargetScale = 1.0 + deviation;
        }
        else
        {
            // Symmetric correction: a single signed strength*frames_ahead nudge
            // clamped to a wide scale window, recomputed every frame so a client
            // drifting ahead is pulled back immediately. Stronger and more
            // reactive than the asymmetric model.
            double newTarget = 1.0;
            if (framesAhead >= kGekkoSymTimesyncDeadzone || framesAhead <= -kGekkoSymTimesyncDeadzone)
            {
                newTarget = 1.0 - (static_cast<double>(framesAhead) * kGekkoSymTimesyncStrength);
                newTarget = std::clamp(newTarget, kGekkoSymTimesyncMinScale, kGekkoSymTimesyncMaxScale);
            }
            g_GekkoTimesyncTargetScale = newTarget;
        }
    }
    if (asymmetric)
    {
        apply_gekko_catch_up(isSampleFrame);
    }
    g_GekkoTimesyncSampleCounter++;

    g_GekkoSpeedScale += (g_GekkoTimesyncTargetScale - g_GekkoSpeedScale) * lerp;
    CoreRollbackSetTimesyncScale(g_GekkoSpeedScale);

    g_RmgkTraceFramesAhead = framesAhead;
    g_RmgkTraceTargetScale = g_GekkoTimesyncTargetScale;
    g_RmgkTraceInternalScale = g_GekkoSpeedScale;
    g_RmgkTraceClampedScale =
        std::clamp(g_GekkoSpeedScale, 0.99, 1.01);
    g_RmgkTracePacingMode =
        static_cast<int>(g_GekkoPacingMode);
    g_RmgkTraceSampleFrame = isSampleFrame ? 1 : 0;

    g_GekkoPacingLogFrames++;
    if (g_GekkoLogEnabled &&
        (g_GekkoTimesyncTargetScale != 1.0 || g_GekkoPacingLogFrames <= 10 || (g_GekkoPacingLogFrames % 60) == 0))
    {
        std::ostringstream stream;
        stream << "pacing mode=" << (asymmetric ? "asym" : "sym")
               << " frames_ahead=" << std::fixed << std::setprecision(2) << framesAhead
               << " sample=" << (isSampleFrame ? 1 : 0)
               << " target_scale=" << std::setprecision(4) << g_GekkoTimesyncTargetScale
               << " speed_scale=" << g_GekkoSpeedScale;

        append_peer_network_stats(stream);

        write_gekko_log(stream.str());
    }
}

// Drain slots queued by request_disconnect_player() and force GekkoNet to drop
// those actors now. Runs on the emulation thread (inside the frame pump), so it
// touches the GekkoNet session safely; the cross-thread hand-off is just the
// mutex-guarded slot list. (Already inside the file's RMGK_HAVE_GEKKONET block.)
#ifdef RMGK_HAVE_P2P_TRANSPORT
// Commit the oldest buffered frame's input to the replay, and hand a held
// spectate keyframe to the UI once its frame is committed.
void commit_oldest_recorded_frame()
{
    auto it = g_GekkoFrameInputBuffer.begin();
    g_GekkoLastRecordedFrame = it->first;
    n02::recordingWriteInputs(it->second.data(), static_cast<int>(it->second.size()));
    // Spectate input probe: log the confirmed krec input per frame (the exact
    // bytes a spectator must replay) so it can be diffed against the
    // spectator's applied input — revealing whether the boundary divergence is
    // an input misalignment or hidden state.
    if (g_GekkoSpectateProbeStartFrame >= 0 &&
        it->first >= g_GekkoSpectateProbeStartFrame &&
        it->first <= g_GekkoSpectateProbeStartFrame + kSpectateProbeWindow &&
        g_GekkoInputSize >= 4)
    {
        // Label by krec RECORD INDEX (not the GekkoNet frame) so it shares the
        // spectator's coordinate system — the spectator counts records from 0.
        // The record for this frame was just written above, so its 0-based index
        // is recordingFrameCount() - 1.
        const int hostRecordIdx = n02::recordingFrameCount() - 1;
        std::ostringstream istream;
        istream << "spectate_input side=host frame=" << hostRecordIdx
                << " gekko=" << it->first;
        const std::vector<unsigned char>& in = it->second;
        const int players = static_cast<int>(in.size()) / g_GekkoInputSize;
        for (int p = 0; p < players && p < 2; p++)
        {
            const size_t off = static_cast<size_t>(p) * g_GekkoInputSize;
            char buf[32];
            snprintf(buf, sizeof(buf), " p%d=%02x%02x%02x%02x", p,
                     in[off], in[off + 1], in[off + 2], in[off + 3]);
            istream << buf;
        }
        rmgk_gekko::write_spectate_probe(istream.str());
    }
    // Confirm a held keyframe once its frame has flushed to the krec: it's
    // now past the rollback horizon and survived any rollback (else the
    // Load handler would have discarded it), so the snapshot matches the
    // confirmed krec. Hand it to the UI thread to compress + upload.
    if (g_GekkoKeyframePending && it->first == g_GekkoKeyframePendingLiveFrame)
    {
        {
            std::lock_guard<std::mutex> lock(g_GekkoKeyframeReadyMutex);
            // Hand the bytes over without copying them. The pending side takes the
            // ready side's buffer for the next capture: the one take_keyframe's caller
            // gave back, or a keyframe nobody took.
            g_GekkoKeyframeReadyBuf.swap(g_GekkoKeyframePendingBuf);
            // Publish the krec RECORD INDEX of the NEXT input after this state,
            // not the GekkoNet frame. recordingWriteInputs just wrote F, whose
            // zero-based index is recordingFrameCount()-1; because the deferred
            // save ran after F, replay must begin with the following record.
            g_GekkoKeyframeReadyFrame =
                n02::recordingFrameCount() - 1 + kKeyframeNextInputOffset;
            g_GekkoKeyframeReady = true;
        }
        // A viewer starting here doesn't see the port changes before it.
        n02::recordingRepeatPortChanges();
        g_GekkoKeyframePending = false;
        if (g_GekkoLogEnabled)
        {
            std::ostringstream stream;
            stream << "keyframe confirmed live_frame=" << g_GekkoKeyframePendingLiveFrame
                   << " replay_frame=" << g_GekkoKeyframeReadyFrame
                   << " len=" << g_GekkoKeyframeReadyBuf.size();
            write_gekko_log(stream.str());
        }
    }
    g_GekkoFrameInputBuffer.erase(it);
}
#endif

// Drop the remote player in `slot` from the session now.
void disconnect_seat(int slot, const char* reason)
{
    if (slot < 1 || slot > g_GekkoPlayers || is_local_seat(slot) ||
        static_cast<size_t>(slot) > g_GekkoPlayerHandles.size())
    {
        return;
    }
    const int handle = g_GekkoPlayerHandles[static_cast<size_t>(slot - 1)];
    if (handle < 0)
    {
        return;
    }
    gekko_disconnect_player(g_GekkoSession, handle);
    // The next update drops the event this makes before it's read.
    rmgk_statelog::on_left(slot);
#ifdef NETPLAY
    if (g_GekkoUsingIceAdapter)
        LobbyButtonHints::drop(slot);
#endif
    std::ostringstream stream;
    stream << "force_disconnect slot=" << slot << " handle=" << handle
           << " reason=" << reason;
    write_gekko_log(stream.str());
}

// Drop every seat the remote PC `peerId` plays in the session now.
void disconnect_peer_seats(std::uint64_t peerId, const char* reason)
{
    if (peerId == 0)
    {
        return;
    }
    for (int slot = 1; slot <= g_GekkoPlayers && static_cast<size_t>(slot) <= g_GekkoSeatPeers.size(); slot++)
    {
        if (g_GekkoSeatPeers[static_cast<size_t>(slot - 1)] == peerId)
        {
            disconnect_seat(slot, reason);
        }
    }
}

void process_pending_disconnects()
{
    std::vector<int> slots;
    std::vector<std::uint64_t> peers;
    {
        std::lock_guard<std::mutex> lock(g_GekkoDisconnectMutex);
        if (g_GekkoPendingDisconnectSlots.empty() && g_GekkoPendingDisconnectPeers.empty())
        {
            return;
        }
        slots.swap(g_GekkoPendingDisconnectSlots);
        peers.swap(g_GekkoPendingDisconnectPeers);
    }
    for (int slot : slots)
    {
        disconnect_seat(slot, "lobby_peer_left");
    }
    for (std::uint64_t peer : peers)
    {
        disconnect_peer_seats(peer, "lobby_peer_left");
        if (std::find(g_GekkoCutDepartedPeers.begin(), g_GekkoCutDepartedPeers.end(), peer) ==
            g_GekkoCutDepartedPeers.end())
        {
            g_GekkoCutDepartedPeers.push_back(peer);
        }
    }
}

// A value for a key=value log line: no spaces, quotes or '='.
std::string log_token(std::string text)
{
    for (char& c : text)
    {
        if (c == ' ' || c == '\t' || c == '"' || c == '=')
            c = '_';
    }
    return text.empty() ? std::string("-") : text;
}

// One line at a match's start: the input plugin, which of the pad wait's and
// the button hints' exports it has, and each local player's controller as far
// as RMG-Core can tell from the settings, without asking the plugin anything.
void log_local_inputs(int localPlayer, const std::vector<LobbyLocalSeat>& extraLocals)
{
    if (!g_GekkoLogEnabled && !g_GekkoStallLogEnabled)
        return;
    CorePlugin plugin;
    std::string file = CorePluginsGetCurrent(CorePluginType::Input, plugin) ? plugin.File : std::string();
    file.erase(0, file.find_last_of("/\\") + 1); // npos + 1 erases nothing
    // With RMG-Input-Mixed each controller has its own type (0 USB/keyboard,
    // 1 raphnet, 2 GameCube); with another plugin they all have its one.
    const bool mixed = CoreIsMixedInputPlugin(file);
    const std::array<int, 4> controllerTypes = mixed ? CoreGetInputPlayerTypes(file) : std::array<int, 4>{};
    const bool anyRaphnet = file.find("raphnet") != std::string::npos ||
        std::find(controllerTypes.begin(), controllerTypes.end(), 1) != controllerTypes.end();
    const bool rmgInput = !mixed && file.find("RMG-Input") != std::string::npos && file.find("GCA") == std::string::npos;
    std::ostringstream stream;
    stream << "local_inputs plugin=" << log_token(file)
           << " pad_schedule=" << (CoreGetInputPadSchedule() != nullptr)
           << " pad_state_age=" << (CoreGetInputPadStateAge() != nullptr)
           << " hint_pad_samples=" << (CoreGetInputArmPadSamples() != nullptr)
           << " hint_raphnet_buttons=" << (CoreGetRaphnetArmHint() != nullptr)
           << " hint_raphnet_samples=" << (CoreGetRaphnetArmPadSamples() != nullptr);
    if (anyRaphnet)
    {
        static constexpr const char* modes[] = {"automatic", "cached", "direct"};
        const int mode = CoreSettingsGetIntValue(SettingsID::RaphnetInput_PollingMode);
        stream << " raphnet_polling_mode=" << (mode >= 0 && mode <= 2 ? modes[mode] : "unknown")
               << " raphnet_auto_cached_now=" << CoreRaphnetAutoUsesCache()
               << " raphnet_latency_warning=" << CoreHasRaphnetLatencyWarning();
    }
    std::vector<std::pair<int, int>> seats{{localPlayer, 0}}; // seat, controller
    for (const LobbyLocalSeat& seat : extraLocals)
        seats.emplace_back(seat.slot, seat.controller);
    for (const auto& [seat, controller] : seats)
    {
        const std::string key = " seat" + std::to_string(seat) + "_";
        stream << key << "controller=" << controller;
        if (mixed)
        {
            static constexpr const char* typeNames[] = {"usb", "raphnet", "gamecube"};
            const int type = controller >= 0 && controller < 4 ? controllerTypes[static_cast<size_t>(controller)] : -1;
            stream << key << "type=" << (type >= 0 && type <= 2 ? typeNames[type] : "unknown");
            if (type != 0)
                continue;
        }
        else if (!rmgInput)
            continue;
        const std::string section = "Rosalie's Mupen GUI - Input Plugin Profile " + std::to_string(controller);
        if (!CoreSettingsSectionExists(section))
        {
            stream << key << "profile=missing";
            continue;
        }
        static constexpr const char* types[] = {"none", "automatic", "keyboard", "joystick"};
        const int type = CoreSettingsGetIntValue(SettingsID::Input_DeviceType, section);
        stream << key << "plugged_in=" << CoreSettingsGetBoolValue(SettingsID::Input_PluggedIn, section)
               << key << "device_type=" << (type >= 0 && type <= 3 ? types[type] : "unknown")
               << key << "device=" << log_token(CoreSettingsGetStringValue(SettingsID::Input_DeviceName, section));
    }
    write_gekko_stall_log(stream.str());
}

#ifdef NETPLAY
void log_late_join(const std::string& message)
{
    write_gekko_stall_log("late_join " + message);
    CoreAddCallbackMessage(CoreDebugMessageType::Info, "Rollback late join: " + message);
}
#endif

// Add one actor per occupied seat, walking seats in order so every peer hands
// out the same handles. Empty seats get no actor; latch_gekko_input fills in
// their input. Seats played on the same remote PC share its address, which is how
// GekkoNet expects them: it packs and unpacks a PC's inputs by the order those
// actors were added, and that order is the same everywhere.
bool add_lobby_actors(const LobbyRemotePeer* remotes, int numRemotes, int localDelay, int epoch = 0)
{
    // GekkoNetAddress.data is a raw pointer, so the endpoint strings must
    // outlive the gekko_add_actor calls.
    std::vector<std::string> remoteAddrStrings(static_cast<size_t>(numRemotes));
    for (int i = 0; i < numRemotes; i++)
    {
        remoteAddrStrings[static_cast<size_t>(i)] = remotes[i].userId != 0
            ? "ice:" + std::to_string(remotes[i].userId)
            : remotes[i].ip + ":" + std::to_string(remotes[i].port);
    }

    for (int player = 1; player <= g_GekkoPlayers; player++)
    {
        if (is_local_seat(player))
        {
            const int handle = gekko_add_actor(g_GekkoSession, GekkoLocalPlayer, nullptr);
            if (handle < 0)
            {
                write_gekko_log("gekko_add_actor result=fail type=local");
                return false;
            }
            if (player == g_GekkoLocalPlayer)
            {
                g_GekkoLocalHandle = handle;
            }
            g_GekkoPlayerHandles[static_cast<size_t>(player - 1)] = handle;
            g_GekkoLocalHandles[static_cast<size_t>(player - 1)] = handle;
            gekko_set_local_delay(g_GekkoSession, handle, static_cast<unsigned char>(localDelay));
            if (g_GekkoLogEnabled)
            {
                std::ostringstream stream;
                stream << "gekko_add_actor result=ok player=" << player
                       << " type=local handle=" << handle
                       << " local_delay=" << localDelay;
                write_gekko_log(stream.str());
            }
            continue;
        }

        // Find the remote entry that owns this slot.
        int remoteIndex = -1;
        for (int i = 0; i < numRemotes; i++)
        {
            if (remotes[i].slot == player)
            {
                remoteIndex = i;
                break;
            }
        }
        if (remoteIndex < 0)
        {
            // Nobody owns this seat — an intentional gap, not a missing
            // endpoint. The callers already proved that: remote slots are
            // unique, in range, and none collides with ours, so the only
            // seats left unclaimed are the empty ones. Add no actor and
            // leave g_GekkoPlayerHandles[seat-1] == -1; latch_gekko_input
            // fills in that port's input. Every peer walks seats in the
            // same ascending order, so the surviving actors get identical
            // handles on both ends.
            if (g_GekkoLogEnabled)
            {
                std::ostringstream stream;
                stream << "gekko_add_actor skipped player=" << player << " reason=empty_seat";
                write_gekko_log(stream.str());
            }
            continue;
        }
        if (static_cast<size_t>(player) <= g_GekkoSeatPeers.size())
        {
            g_GekkoSeatPeers[static_cast<size_t>(player - 1)] = remotes[remoteIndex].userId;
        }
        std::string& addrString = remoteAddrStrings[static_cast<size_t>(remoteIndex)];
        GekkoNetAddress address = {};
        address.data = addrString.data();
        address.size = static_cast<unsigned int>(addrString.size());
        const int handle = gekko_add_actor(g_GekkoSession, GekkoRemotePlayer, &address);
        if (handle < 0)
        {
            write_gekko_log("gekko_add_actor result=fail type=remote");
            return false;
        }
        if (g_GekkoRemoteHandle < 0)
        {
            g_GekkoRemoteHandle = handle;
        }
        g_GekkoPlayerHandles[static_cast<size_t>(player - 1)] = handle;
        if (g_GekkoLogEnabled)
        {
            std::ostringstream stream;
            stream << "gekko_add_actor result=ok player=" << player
                   << " type=remote handle=" << handle
                   << " remote=" << addrString;
            write_gekko_log(stream.str());
        }
    }

    if (g_GekkoLocalHandle < 0)
    {
        write_gekko_log("add_lobby_actors result=fail reason=no_local_handle");
        return false;
    }
#ifdef NETPLAY
    // Every remote seat can be predicted from its PC's button hints.
    std::vector<LobbyButtonHints::RemoteSeat> hintSeats;
    if (g_GekkoUsingIceAdapter)
    {
        for (int i = 0; i < numRemotes; i++)
            hintSeats.push_back({remotes[i].slot, remotes[i].userId});
    }
    LobbyButtonHints::set_log(write_gekko_stall_log);
    LobbyButtonHints::reset(g_LobbyMatchId, epoch, g_GekkoLocalPlayer, hintSeats);
    for (const auto& remote : hintSeats)
    {
        const size_t seat = static_cast<size_t>(remote.seat - 1);
        if (seat < g_GekkoPlayerHandles.size() && g_GekkoPlayerHandles[seat] >= 0)
            gekko_set_input_predictor(g_GekkoSession, g_GekkoPlayerHandles[seat],
                LobbyButtonHints::predictor(remote.seat), LobbyButtonHints::observer(remote.seat));
    }
    // This PC's own seats get the observer alone, for their stick statistics.
    for (int player = 1; g_GekkoUsingIceAdapter && player <= g_GekkoPlayers; player++)
    {
        const int handle = g_GekkoLocalHandles[static_cast<size_t>(player - 1)];
        if (handle >= 0)
            gekko_set_input_predictor(g_GekkoSession, handle, nullptr, LobbyButtonHints::observer(player));
    }
#else
    (void)epoch;
#endif
    return true;
}

#ifdef NETPLAY
// Start a GekkoNet session over the room's ICE mesh with these remote players,
// on the channel of the match's session `epoch`. A late join starts every
// client's next session this way; the seat layout (g_GekkoPlayers,
// g_GekkoLocalPlayer) stays the match's.
bool create_ice_session(const std::vector<LobbyRemotePeer>& remotes, int localDelay,
    int predictionWindow, int epoch)
{
    if (!gekko_create(&g_GekkoSession, GekkoGameSession))
    {
        write_gekko_log("gekko_create result=fail");
        return false;
    }

    GekkoConfig config = {};
    config.num_players = static_cast<unsigned char>(remotes.size()) + static_cast<unsigned char>(local_seat_count());
    config.max_spectators = 0;
    config.input_prediction_window = static_cast<unsigned char>(predictionWindow);
    config.input_size = static_cast<unsigned int>(g_GekkoInputSize);
    configure_gekko_state_storage(config);
    config.limited_saving = false;
    config.desync_detection = true;
    config.check_distance = 10;
    gekko_start(g_GekkoSession, &config);
    set_left_player_input();

    g_GekkoUsingIceAdapter = true;
    g_GekkoUsingExternalSocket = false;
    g_GekkoIceStaleChannel = g_GekkoIceChannel;
    g_GekkoIceChannel = lobby_ice_gekko_channel(epoch);
    g_GekkoCurrentFrame.store(-1);
    g_GekkoSessionEpoch.store(epoch);
    g_TraceLocalSamples.fill({});
    g_LobbyTiming.recentWork.fill({});
    g_LobbyTiming.decisionStart = {};
    g_LobbyTiming.nextWork = 0;
    g_LobbyTiming.frameDepth = -1;
    gekko_net_adapter_set(g_GekkoSession, &g_GekkoIceAdapter);
    gekko_set_runahead(g_GekkoSession, 0);
    // Drops stay the lobby's call, as in start_lobby_session.
    gekko_set_disconnect_timeout(g_GekkoSession, kGekkoLobbyPeerTimeoutMs);

    g_GekkoActors = static_cast<int>(remotes.size()) + local_seat_count();
    g_GekkoLocalHandle = -1;
    g_GekkoRemoteHandle = -1;
    g_GekkoPlayerHandles.assign(static_cast<size_t>(g_GekkoPlayers), -1);
    g_GekkoSeatPeers.assign(static_cast<size_t>(g_GekkoPlayers), 0);
    g_GekkoLocalHandles.assign(static_cast<size_t>(g_GekkoPlayers), -1);
    g_GekkoLatchedInput.assign(static_cast<size_t>(g_GekkoPlayers * g_GekkoInputSize), 0);
    g_GekkoHasLatchedInput = false;
    g_GekkoLatchedFrame = -1;
    g_GekkoLatchedRunningAhead = false;
    g_GekkoPendingSaves.clear();
    g_GekkoRanFrames = {};
    g_GekkoLastLoadFrame = -1;
    g_GekkoShownFrame = -1;
    reset_live_settings(localDelay, predictionWindow);
    lag_meter_new_session(remotes);

    std::ostringstream stream;
    stream << "session start epoch=" << epoch
           << " seats=" << g_GekkoPlayers
           << " actors=" << g_GekkoActors
           << " local_player=" << g_GekkoLocalPlayer
           << " local_delay=" << localDelay
           << " prediction_window=" << predictionWindow;
    for (const LobbyRemotePeer& remote : remotes)
        stream << " remote=slot" << remote.slot << "@ice:" << remote.userId;
    log_late_join(stream.str());

    return add_lobby_actors(remotes.data(), static_cast<int>(remotes.size()), localDelay, epoch);
}

// Take this PC's seats from a port swap: its player's port and any other
// players on it, checked against the remote players of the new session. The
// number of ports stays the match's.
bool apply_seat_layout(const LobbySeatLayout& layout, const std::vector<LobbyRemotePeer>& remotes)
{
    const int players = g_GekkoPlayers;
    if (layout.localPlayer < 1 || layout.localPlayer > players)
    {
        return false;
    }
    bool slotSeen[5] = { false, false, false, false, false }; // index 1..4
    slotSeen[layout.localPlayer] = true;
    std::vector<int> controllers;
    if (!layout.extraLocals.empty())
    {
        controllers.assign(static_cast<size_t>(players), -1);
        controllers[static_cast<size_t>(layout.localPlayer - 1)] = 0;
    }
    for (const LobbyLocalSeat& seat : layout.extraLocals)
    {
        if (seat.slot < 1 || seat.slot > players || slotSeen[seat.slot] ||
            seat.controller < 0 || seat.controller > 3)
        {
            return false;
        }
        slotSeen[seat.slot] = true;
        controllers[static_cast<size_t>(seat.slot - 1)] = seat.controller;
    }
    for (const LobbyRemotePeer& remote : remotes)
    {
        if (remote.slot < 1 || remote.slot > players || slotSeen[remote.slot])
        {
            return false;
        }
        slotSeen[remote.slot] = true;
    }
    g_GekkoLocalPlayer = layout.localPlayer;
    g_GekkoSeatControllers = std::move(controllers);
    return true;
}

// Leave the session held at a cut for the next one: with a late joiner in it,
// or with a port swap's new ports (layout). The emulator keeps its state:
// every frame before the cut is final on every peer, so the new session
// simply continues from it. cutFrame is the frame it was cut at, not run yet.
bool start_next_session(const std::vector<LobbyRemotePeer>& remotes, int epoch, const LobbySeatLayout* layout, int cutFrame)
{
    if (layout != nullptr)
    {
        // A live replay viewer who starts at the cut itself would start from a
        // state in which the paks haven't moved yet: take that keyframe again
        // in the new session.
        bool dropped = g_GekkoKeyframePending;
        g_GekkoKeyframePending = false;
#ifdef RMGK_HAVE_P2P_TRANSPORT
        {
            std::lock_guard<std::mutex> lock(g_GekkoKeyframeReadyMutex);
            if (g_GekkoKeyframeReady && g_GekkoFrameInputBuffer.empty() &&
                g_GekkoKeyframeReadyFrame == n02::recordingFrameCount())
            {
                g_GekkoKeyframeReady = false;
                dropped = true;
            }
        }
#endif
        if (dropped)
        {
            g_GekkoKeyframeRequested.store(true, std::memory_order_relaxed);
        }
    }
#ifdef RMGK_HAVE_P2P_TRANSPORT
    // The new session numbers its frames from 0 again, so commit everything
    // the replay is still holding back; none of it can roll back any more.
    while (!g_GekkoFrameInputBuffer.empty())
    {
        commit_oldest_recorded_frame();
    }
#endif
    // Counted from the last input in the replay. A later frame may have read
    // the controllers at first, but not when it ran again.
    g_GekkoFramesSinceInput = g_GekkoLastRecordedFrame >= 0
        ? std::max(cutFrame - 1 - g_GekkoLastRecordedFrame, 0)
        : g_GekkoFramesSinceInput + cutFrame;
    g_GekkoMaxObservedFrame = -1;
    g_GekkoLastRecordedFrame = -1;
    // The new session's frame numbers start over too.
    CoreNetplaySaveTrackReset();
    rmgk::replay::OnRollbackSessionReset(true);
    if (g_GekkoKeyframePending)
    {
        // A snapshot with no replay frame left to confirm it against; take a
        // fresh one in the new session instead.
        g_GekkoKeyframePending = false;
        g_GekkoKeyframeRequested.store(true, std::memory_order_relaxed);
    }
    if (g_UserSavePhase == UserSavePhase::Held)
    {
        // Its frame number belongs to the old session; take the save again in
        // the new one.
        g_UserSavePhase = UserSavePhase::Armed;
    }
    g_GekkoSpectateProbeStartFrame = -1;
    if (g_LobbyMatchId)
    {
        for (const std::string& line : LobbyButtonHints::summary())
            write_gekko_stall_log(line);
    }

    gekko_destroy(&g_GekkoSession);
    g_GekkoSession = nullptr;
    g_GekkoStallReported = false;
    g_GekkoWaitingLoops = 0;
    g_GekkoSpeedScale = 1.0;
    g_GekkoTimesyncSampleCounter = 0;
    g_GekkoTimesyncTargetScale = 1.0;
    CoreRollbackSetTimesyncScale(1.0);
    g_RollbackPresentPacerInitialized = false;
    fblock::restart_frames();

    if (layout != nullptr)
    {
        std::ostringstream stream;
        stream << "port swap local_player=" << g_GekkoLocalPlayer << "->" << layout->localPlayer;
        for (const LobbyLocalSeat& seat : layout->extraLocals)
            stream << " local=slot" << seat.slot << "@controller" << seat.controller;
        log_late_join(stream.str());
        if (!apply_seat_layout(*layout, remotes))
        {
            log_late_join("port swap result=fail reason=bad_layout");
            CoreSetError("Couldn't move the players to their new ports.");
            return false;
        }

        // Their paks go with them, on every PC at this same frame, and in the
        // replay ahead of the new session's first input.
        const int pakMap = CoreGetSessionPakMap();
        const int nextPakMap = CoreSwapPakMapPorts(pakMap, layout->swapA, layout->swapB);
        if (nextPakMap != pakMap)
        {
            if (!CoreSetSessionPakMap(nextPakMap))
            {
                log_late_join("port swap result=fail reason=paks");
                CoreSetError("Couldn't move the players' controller paks to their new ports.");
                return false;
            }
#ifdef RMGK_HAVE_P2P_TRANSPORT
            n02::recordingWritePakMap(nextPakMap, g_GekkoFramesSinceInput);
#endif
            std::ostringstream pakStream;
            pakStream << "port swap pak_map=0x" << std::hex << pakMap << "->0x" << nextPakMap << std::dec
                      << " frames_since_input=" << g_GekkoFramesSinceInput;
            log_late_join(pakStream.str());
        }
    }

    if (rmgk_matchreport::running())
    {
        report_waits();
        rmgk_statelog::next_session(epoch);
        rmgk_matchreport::event("session", std::to_string(epoch) + " " + std::to_string(g_GekkoLocalPlayer) + " " +
            rmgk_matchreport::clock_text());
    }

    if (!create_ice_session(remotes, g_GekkoTargetLocalDelay, g_GekkoPredictionWindow, epoch))
    {
        CoreSetError(layout != nullptr
            ? "Couldn't start the rollback session with the new ports."
            : "Couldn't start the rollback session that adds the new player.");
        return false;
    }

    // A player the lobby dropped while everyone held at the cut may still
    // have been in the session this PC released into.
    for (std::uint64_t peer : g_GekkoCutDepartedPeers)
    {
        disconnect_peer_seats(peer, "left_during_cut");
    }
    g_GekkoCutDepartedPeers.clear();
    return true;
}

bool run_hidden_frame(int frame);

// Run the events of an update made while the session holds at a cut: loads,
// saves and re-simulated frames, as late inputs correct earlier predictions.
// The advance limit keeps the session from running a new frame.
bool run_held_events(GekkoGameEvent** events, int count)
{
    for (int i = 0; i < count; i++)
    {
        GekkoGameEvent* event = events[i];
        if (event == nullptr)
        {
            continue;
        }
        switch (event->type)
        {
        case GekkoSaveEvent:
        {
            PendingGekkoSave save;
            save.frame = event->data.save.frame;
            save.stateOptional = event->data.save.state_optional;
            save.checksum = event->data.save.checksum;
            save.stateLen = event->data.save.state_len;
            save.state = event->data.save.state;
            if (!save_gekko_state(save))
            {
                return false;
            }
            break;
        }
        case GekkoLoadEvent:
            if (g_GekkoKeyframePending &&
                event->data.load.frame <= g_GekkoKeyframePendingLiveFrame)
            {
                g_GekkoKeyframePending = false;
                g_GekkoKeyframeRequested.store(true, std::memory_order_relaxed);
            }
            if (!load_gekko_state(event))
            {
                return false;
            }
            break;
        case GekkoAdvanceEvent:
            if (!event->data.adv.rolling_back)
            {
                log_late_join("cut result=fail reason=advanced_past_cut");
                CoreSetError("The rollback session ran past the late join's cut.");
                return false;
            }
            if (!latch_gekko_input(event) || !run_hidden_frame(event->data.adv.frame))
            {
                write_gekko_log("cut_resim result=fail");
                return false;
            }
            if (rmgk::replay::IsReplayArmed() && !event->data.adv.running_ahead)
            {
                rmgk::replay::OnRollbackFrameFast(event->data.adv.frame);
            }
            g_GekkoHasLatchedInput = false;
            break;
        default:
            break;
        }
    }
    return true;
}

// The late join cut, checked at the start of every frame. Returns 0 to stop
// emulation, 1 to go on with the frame: in the same session, or in the new
// one once the cut is released.
int run_admit_cut()
{
    int frame = -1;
    bool captureState = false;
    {
        std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
        if (g_GekkoAdmitCancel)
        {
            g_GekkoAdmitCancel = false;
            g_GekkoAdmitRelease = false;
            g_GekkoAdmitHasLayout = false;
            if (g_GekkoAdmitPhase != AdmitCutPhase::None)
            {
                gekko_set_advance_limit(g_GekkoSession, -1);
                g_GekkoAdmitPhase = AdmitCutPhase::None;
                log_late_join("cut cancelled");
            }
            return 1;
        }
        if (g_GekkoAdmitPhase == AdmitCutPhase::None || g_GekkoAdmitPhase == AdmitCutPhase::Passed)
        {
            return 1;
        }
        frame = g_GekkoAdmitFrame;
        captureState = g_GekkoAdmitCaptureState;
        const int current = gekko_current_frame(g_GekkoSession);
        if (g_GekkoAdmitPhase == AdmitCutPhase::Requested)
        {
            std::ostringstream stream;
            if (current > frame)
            {
                g_GekkoAdmitPhase = AdmitCutPhase::Passed;
                stream << "cut passed frame=" << frame << " current=" << current;
                log_late_join(stream.str());
                return 1;
            }
            gekko_set_advance_limit(g_GekkoSession, frame);
            g_GekkoAdmitPhase = AdmitCutPhase::Armed;
            // Only drops from here on can miss the new session's roster.
            g_GekkoCutDepartedPeers.clear();
            stream << "cut armed frame=" << frame << " current=" << current;
            log_late_join(stream.str());
        }
        if (current < frame)
        {
            return 1;
        }
    }

    // At the cut: no new frame runs until the cut is released or cancelled.
    // Keep the session polling so late inputs still arrive and roll back
    // earlier frames, and every peer still gets what it needs from us. The
    // last frame's save goes first: the held updates load and replay frames,
    // and the release replaces the session.
    if (!process_pending_saves())
    {
        log_late_join("cut result=fail reason=save");
        return 0;
    }
    const auto holdBegin = std::chrono::steady_clock::now();
    {
        std::ostringstream stream;
        stream << "cut hold frame=" << frame << " confirmed=" << gekko_confirmed_frame(g_GekkoSession);
        log_late_join(stream.str());
    }
    std::vector<LobbyRemotePeer> remotes;
    int epoch = 0;
    bool hasLayout = false;
    LobbySeatLayout layout;
    for (;;)
    {
        if (g_GekkoStopRequested.load(std::memory_order_relaxed))
        {
            write_gekko_log("begin_frame result=stop_requested");
            return 0;
        }

        gekko_network_poll(g_GekkoSession);
        process_pending_disconnects();
        int count = 0;
        GekkoGameEvent** events = gekko_update_session(g_GekkoSession, &count);
        log_session_events();
        if (!run_held_events(events, count))
        {
            return 0;
        }

        bool reachedNow = false;
        {
            std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
            reachedNow = g_GekkoAdmitPhase == AdmitCutPhase::Armed &&
                gekko_confirmed_frame(g_GekkoSession) >= frame - 1;
        }
        if (reachedNow)
        {
            // Every frame before the cut is final, so this is the state every
            // peer holds now. The host snapshots it in the full format a
            // freshly booted emulator can load.
            std::vector<unsigned char> captured;
            if (captureState)
            {
                CoreRollbackState fullState{};
                if (CoreRollbackSaveFullStateInto(fullState, nullptr, 0, frame) &&
                    fullState.buffer != nullptr && fullState.len > 0)
                {
                    captured.assign(fullState.buffer, fullState.buffer + fullState.len);
                }
                CoreRollbackFreeGameState(fullState);
            }
            std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
            g_GekkoAdmitState = std::move(captured);
            g_GekkoAdmitPhase = AdmitCutPhase::Reached;
            std::ostringstream stream;
            stream << "cut reached frame=" << frame
                   << " state_len=" << g_GekkoAdmitState.size()
                   << " waited_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - holdBegin).count();
            log_late_join(stream.str());
        }

        {
            std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
            if (g_GekkoAdmitCancel)
            {
                g_GekkoAdmitCancel = false;
                g_GekkoAdmitRelease = false;
                g_GekkoAdmitHasLayout = false;
                g_GekkoAdmitPhase = AdmitCutPhase::None;
                g_GekkoAdmitState.clear();
                gekko_set_advance_limit(g_GekkoSession, -1);
                g_RollbackPresentPacerInitialized = false;
                lag_meter_gap();
                log_late_join("cut cancelled while holding");
                return 1;
            }
            if (g_GekkoAdmitPhase == AdmitCutPhase::Reached && g_GekkoAdmitRelease)
            {
                g_GekkoAdmitRelease = false;
                g_GekkoAdmitPhase = AdmitCutPhase::None;
                g_GekkoAdmitState.clear();
                remotes = g_GekkoAdmitRemotes;
                epoch = g_GekkoAdmitEpoch;
                hasLayout = g_GekkoAdmitHasLayout;
                layout = g_GekkoAdmitLayout;
                g_GekkoAdmitHasLayout = false;
                break;
            }
        }

        rmgk::timing::PreciseWaitFor(
            std::chrono::microseconds{kGekkoWaitSleepUs},
            std::chrono::microseconds{kGekkoWaitSleepUs});
    }

    {
        std::ostringstream stream;
        stream << "cut released frame=" << frame << " epoch=" << epoch
               << " held_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - holdBegin).count();
        log_late_join(stream.str());
    }
    return start_next_session(remotes, epoch, hasLayout ? &layout : nullptr, frame) ? 1 : 0;
}

// A late joiner's start, checked at the start of every frame while it lasts.
// Returns 0 to stop emulation, 1 to run the boot frame, 2 once the session
// exists and this frame goes on normally.
int run_join_hold()
{
    if (g_GekkoJoinHoldPhase == JoinHoldPhase::BootFrame)
    {
        // Nothing synchronizes this frame; the loaded state replaces it.
        std::fill(g_GekkoLatchedInput.begin(), g_GekkoLatchedInput.end(), 0);
        g_GekkoHasLatchedInput = true;
        g_GekkoLatchedFrame = -1;
        g_GekkoJoinHoldPhase = JoinHoldPhase::Holding;
        log_late_join("joiner boot frame");
        return 1;
    }

    g_GekkoJoinHolding.store(true, std::memory_order_relaxed);
    log_late_join("joiner holding for the game state");
    std::vector<unsigned char> state;
    for (;;)
    {
        if (g_GekkoStopRequested.load(std::memory_order_relaxed))
        {
            g_GekkoJoinHolding.store(false, std::memory_order_relaxed);
            write_gekko_log("begin_frame result=stop_requested");
            return 0;
        }
        {
            std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
            if (g_GekkoJoinStateReady)
            {
                state = std::move(g_GekkoJoinState);
                g_GekkoJoinState.clear();
                g_GekkoJoinStateReady = false;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    g_GekkoJoinHolding.store(false, std::memory_order_relaxed);

    CoreRollbackState loadState{};
    loadState.buffer = state.data();
    loadState.len = static_cast<int>(state.size());
    loadState.frame = 0;
    if (state.empty() || !CoreRollbackLoadGameState(loadState))
    {
        log_late_join("joiner load result=fail");
        CoreSetError("Couldn't load the game state from the host. Your ROM or RMG-K version may differ from theirs.");
        return 0;
    }
    rmgk::replay::OnStateLoaded(true);
    {
        std::ostringstream stream;
        stream << "joiner loaded state len=" << state.size();
        log_late_join(stream.str());
    }
#ifdef RMGK_HAVE_P2P_TRANSPORT
    // The joiner's replay starts here, from this state: the session that
    // starts next records its inputs, the first after this state first.
    n02::recordingJoinStateLoaded();
#endif

    g_GekkoJoinHoldPhase = JoinHoldPhase::None;
    if (!create_ice_session(g_GekkoJoinRemotes, g_GekkoJoinDelay, g_GekkoJoinPredictionWindow, g_GekkoJoinEpoch))
    {
        CoreSetError("Couldn't start the rollback session to join the match.");
        return 0;
    }
    g_RollbackPresentPacerInitialized = false;
    return 2;
}
#endif // NETPLAY

// Runs a frame of a rollback's re-run. It is never shown: the frame that ends the update draws the picture, so its
// display lists need no drawing, except where the plugin says so. RMGK_ROLLBACK_RENDER=1 keeps drawing them, to
// compare.
bool run_hidden_frame(int frame)
{
    static const bool keepRendering = []()
    {
        const char* value = std::getenv("RMGK_ROLLBACK_RENDER");
        return value != nullptr && value[0] == '1';
    }();
    const bool skipRendering = !keepRendering && CorePluginsSetGfxSkipHiddenRendering(true);
    CorePluginsSetGfxSessionFrame(frame);
    fblock::run_hidden(frame, skipRendering ? CorePluginsGetGfxRerunDraws() : 0);
    const bool ranFrame = CoreRollbackRunFrame(CoreFrameOutput_None);
    fblock::after_hidden();
    if (skipRendering)
    {
        CorePluginsSetGfxSkipHiddenRendering(false);
    }
    return ranFrame;
}

// A frame took a picture from a main buffer whose draws a re-run had dropped: the frames up to last, which just
// ran, run once more with the input they had, and draw this time. The emulator ends in the state it was in.
bool redraw_frames(int last)
{
    // no frame to go up to yet (a rollback with no new frame after it): the request stays for the next call
    if (last < 0 || g_GekkoLastLoadFrame < 0)
    {
        return true;
    }
    const auto ranAt = [](int frame) -> RanGekkoFrame&
    {
        return g_GekkoRanFrames[static_cast<size_t>(frame) % g_GekkoRanFrames.size()];
    };
    int oldest = -1;    // the first frame with a state before it; the next save takes that state's place
    for (int frame = last - 1; frame >= 0 && ranAt(frame).frame == frame; frame--)
    {
        if (ranAt(frame).save.state != nullptr)
        {
            oldest = frame + 1;
        }
    }
    const int first = CorePluginsTakeGfxRedrawFrame(oldest);
    if (first < 0)
    {
        return true;
    }
    // the newest state kept before it, else the oldest one there is
    int from = last;
    for (int frame = last - 1; frame >= 0 && ranAt(frame).frame == frame && from >= first; frame--)
    {
        if (ranAt(frame).save.state != nullptr)
        {
            from = frame;
        }
    }
    bool loaded = false;
    for (; from < last && !loaded; from++)
    {
        const PendingGekkoSave& save = ranAt(from).save;
        if (save.state == nullptr)
        {
            continue;
        }
        CoreRollbackState state;
        state.buffer = save.state;
        state.len = static_cast<int>(*save.stateLen);
        state.frame = from;
        loaded = CoreRollbackLoadGameState(state);
    }
    if (!loaded)
    {
        CorePluginsGfxRedrawNotRun();
        return true;
    }

    const std::vector<unsigned char> latchedInput = g_GekkoLatchedInput;
    const bool hasLatchedInput = g_GekkoHasLatchedInput;
    const int latchedFrame = g_GekkoLatchedFrame;
    bool ok = true;
    for (int frame = from; frame <= last && ok; frame++)
    {
        RanGekkoFrame& ran = ranAt(frame);
        g_GekkoLatchedInput = ran.input;
        g_GekkoHasLatchedInput = true;
        g_GekkoLatchedFrame = -1;    // recorded when it ran first
        ok = run_hidden_frame(frame);
        CoreNetplaySaveTrackStateSaved(frame);
        if (ok && ran.save.state != nullptr)
        {
            // the load dropped the states after it
            CoreRollbackState state;
            ok = g_GekkoDeltaSaves
                ? CoreRollbackSaveDeltaStateInto(state, ran.save.state, static_cast<int>(g_GekkoStateCapacity), frame)
                : CoreRollbackSaveGameStateInto(state, ran.save.state, static_cast<int>(g_GekkoStateCapacity), frame);
            if (ok)
            {
                *ran.save.stateLen = static_cast<unsigned int>(state.len);
            }
        }
    }
    g_GekkoLatchedInput = latchedInput;
    g_GekkoHasLatchedInput = hasLatchedInput;
    g_GekkoLatchedFrame = latchedFrame;
    if (!ok)
    {
        write_gekko_stall_log("redraw_frames result=fail");
    }
    return ok;
}

// The controllers (0-3) whose rumble is on for a rumble pak of the session's
// (NetplayControllers.hpp).
int g_GekkoRumbleControllers = 0;

// A rumble pak on a port this PC plays turns that player's controller's
// motor on and off with the game: the session's pak only keeps the game's
// latch, so a rollback re-running frames never touches a motor. As
// submit_local_input picks the controller of each port.
void update_session_rumble()
{
    const int ports = CoreGetSessionRumbleMask();
    if (ports == 0 && g_GekkoRumbleControllers == 0)
    {
        return;
    }

    const bool localOnlySession = g_GekkoSeatControllers.empty() && g_GekkoRemoteHandle < 0 &&
        std::count_if(g_GekkoLocalHandles.begin(), g_GekkoLocalHandles.end(),
            [](int handle) { return handle >= 0; }) > 1;
    int controllers = 0;
    for (size_t port = 0; port < g_GekkoLocalHandles.size() && port < 4; port++)
    {
        if (g_GekkoLocalHandles[port] < 0 || ((ports >> port) & 1) == 0)
        {
            continue;
        }
        const int controller = !g_GekkoSeatControllers.empty() ?
            (port < g_GekkoSeatControllers.size() ? g_GekkoSeatControllers[port] : -1) :
            localOnlySession ? static_cast<int>(port) : 0;
        if (controller >= 0 && controller < 4)
        {
            controllers |= 1 << controller;
        }
    }

    for (int controller = 0; controller < 4; controller++)
    {
        if (((controllers ^ g_GekkoRumbleControllers) >> controller) & 1)
        {
            CorePluginsInputSetRumble(controller, ((controllers >> controller) & 1) != 0);
        }
    }
    g_GekkoRumbleControllers = controllers;
}

void stop_session_rumble()
{
    for (int controller = 0; controller < 4; controller++)
    {
        if ((g_GekkoRumbleControllers >> controller) & 1)
        {
            CorePluginsInputSetRumble(controller, false);
        }
    }
    g_GekkoRumbleControllers = 0;
}

int rollback_execute_begin_frame(void* userData)
{
    (void)userData;
    const bool timingEnabled =
        g_GekkoLogEnabled || g_RmgkPacingTraceEnabled;
    const auto beginTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    int summaryEventCount = 0;
    int summarySaveCount = 0;
    int summaryLoadCount = 0;
    int summaryRollbackAdvanceCount = 0;
    int summaryRunaheadAdvanceCount = 0;
    int summaryWaitLoops = 0;
    long long summaryNetworkPollUs = 0;
    long long summaryPacingUs = 0;
    long long summarySubmitInputUs = 0;
    long long summaryUpdateSessionUs = 0;
    long long summaryLatchInputUs = 0;
    long long summarySaveUs = 0;
    long long summaryLoadUs = 0;
    long long summaryResimUs = 0;
    long long summaryMaxResimUs = 0;
    long long summaryWaitUs = 0;
    long long summaryMaxWaitUs = 0;
    long long summaryDebugBeginUs = 0;

#ifdef NETPLAY
    if (g_GekkoJoinHoldPhase != JoinHoldPhase::None)
    {
        const int held = run_join_hold();
        if (held != 2)
        {
            return held;
        }
    }
#endif
    if (g_GekkoSession == nullptr)
    {
        return 0;
    }
    // lockstep's session start (list files, code patching) runs before the first pacing wait, not
    // after it; later frames return at once
    fblock::prepare();
    // the last shown frame took a picture from draws a rollback had dropped
    if (!redraw_frames(g_GekkoShownFrame))
    {
        write_gekko_log("begin_frame result=fail reason=redraw");
        return 0;
    }
    if (g_GekkoStopRequested.load(std::memory_order_relaxed))
    {
        write_gekko_log("begin_frame result=stop_requested");
        CoreNetplaySaveTrackSessionEnd(gekko_confirmed_frame(g_GekkoSession));
        return 0;
    }
    if (g_GekkoDebugBeginFrame != nullptr)
    {
        // The hook may change the emulator, so save the last frame first.
        if (!process_pending_saves())
        {
            write_gekko_log("begin_frame result=fail reason=save");
            return 0;
        }
        const auto debugBeginTime = timingEnabled
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        if (!g_GekkoDebugBeginFrame(g_GekkoDebugUserData))
        {
            write_gekko_log("begin_frame result=fail reason=debug_hook");
            return 0;
        }
        if (timingEnabled)
        {
            summaryDebugBeginUs =
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - debugBeginTime).count();
        }
    }

    g_GekkoHasLatchedInput = false;

    const auto networkPollTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    gekko_network_poll(g_GekkoSession);
    lag_meter_listen(std::chrono::steady_clock::now());
    // A new prediction window can reorganize the state storage the pending
    // save writes to.
    if (g_GekkoLivePredictionWindow.load(std::memory_order_relaxed) != g_GekkoLivePredictionWindowSeen &&
        !process_pending_saves())
    {
        write_gekko_log("begin_frame result=fail reason=save");
        return 0;
    }
    // Live delay / prediction changes land on the frame boundary, before this
    // frame's local input is added.
    apply_live_settings();
#ifdef NETPLAY
    // A late join stops the session on its cut frame and continues in a new
    // one, all before this frame's input is added.
    if (run_admit_cut() == 0)
    {
        return 0;
    }
#endif
    g_GekkoCurrentFrame.store(gekko_current_frame(g_GekkoSession));
    if (timingEnabled)
    {
        summaryNetworkPollUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - networkPollTime).count();
    }

    const auto pacingTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    apply_gekko_frame_pacing();
    if (timingEnabled)
    {
        summaryPacingUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - pacingTime).count();
    }

    wait_for_pad_state();
    const auto submitInputTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    if (!submit_local_input())
    {
        return 0;
    }
    record_pad_age_at_read();
    if (timingEnabled)
    {
        const auto elapsed = std::chrono::steady_clock::now() - submitInputTime;
        summarySubmitInputUs = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    }

    // The previous frame's save, before this update's events can load or
    // replay frames.
    if (!g_GekkoPendingSaves.empty())
    {
        if (!process_pending_saves())
        {
            write_gekko_log("begin_frame result=fail reason=save");
            return 0;
        }
        summarySaveUs += g_GekkoLastPendingSaveUs;
    }

    RemoteInputWindow window;
    bool offerWindow = false;
    {
        const auto now = std::chrono::steady_clock::now();
        // Every frame's own work is timed: the reserve below and the pad wait
        // (wait_for_pad_state) both keep room for it.
        g_LobbyTiming.decisionStart = now;
        std::chrono::steady_clock::time_point latest;
        if (g_GekkoRemoteHandle >= 0 && g_LobbyTiming.remoteDecisionShift.count() && frame_work_latest(latest))
        {
            window.deadline = std::min(latest, now + g_LobbyTiming.remoteDecisionShift);
            offerWindow = now < window.deadline;
        }
    }

    for (;;)
    {
        if (g_GekkoStopRequested.load(std::memory_order_relaxed))
        {
            write_gekko_log("begin_frame result=stop_requested");
            CoreNetplaySaveTrackSessionEnd(gekko_confirmed_frame(g_GekkoSession));
            return 0;
        }

        // Apply lobby-driven force-disconnects before every update_session,
        // including while we wait on a peer's input. If the peer we're stalled
        // on leaves, this ends the wait right away instead of after the lobby
        // session's long silence timeout.
        process_pending_disconnects();

        int count = 0;
        const bool measureWork = g_LobbyTiming.decisionStart != std::chrono::steady_clock::time_point{};
        const auto updateSessionTime = (timingEnabled || measureWork)
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        GekkoGameEvent** events;
        if (offerWindow)
        {
            events = gekko_update_session_with_input_wait(g_GekkoSession, &count, wait_for_remote_input, &window);
            // A fully stalled poll is accounted for as a whole below.
            if (count != 0)
                g_LobbyTiming.decisionStart += std::chrono::microseconds{window.waitedUs};
            offerWindow = false; // Prediction-limit retries get no extra wait.
        }
        else
        {
            events = gekko_update_session(g_GekkoSession, &count);
        }
        if (timingEnabled)
        {
            summaryUpdateSessionUs +=
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - updateSessionTime).count();
        }
        log_session_events();

        // Lightweight stall diagnostics: a stall we reported has now resolved
        // (events arrived) — emit one compact end record before the wait counter is
        // cleared below, so the log captures the freeze's total wall-clock duration.
        if (count != 0 && g_GekkoStallReported &&
            (g_GekkoStallLogEnabled || g_GekkoLogEnabled))
        {
            const long long waitedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - g_GekkoStallBeginTime).count();
            std::ostringstream stream;
            stream << "stall end waited_ms=" << waitedMs
                   << " loops=" << g_GekkoWaitingLoops
                   << " frames_ahead=" << std::fixed << std::setprecision(2)
                   << gekko_frames_ahead(g_GekkoSession);
            append_peer_network_stats(stream);
            write_gekko_stall_log(stream.str());
            g_GekkoStallReported = false;
        }

        if (count == 0)
        {
            if (g_GekkoWaitingLoops == 0 &&
                (g_GekkoStallLogEnabled || g_GekkoLogEnabled))
            {
                g_GekkoStallBeginTime = std::chrono::steady_clock::now();
                g_GekkoStallReported = false;
            }
            g_GekkoWaitingLoops++;
            summaryWaitLoops++;

            // Lightweight stall diagnostics: once a wait grows past a normal
            // sub-frame hitch, snapshot per-peer network stats at a coarse
            // wall-clock cadence. A peer whose kb_recv stops climbing across these
            // snapshots is the one starving the mesh.
            if (g_GekkoStallLogEnabled || g_GekkoLogEnabled)
            {
                const auto stallNow = std::chrono::steady_clock::now();
                const long long waitedMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(stallNow - g_GekkoStallBeginTime).count();
                const long long sinceSnapMs =
                    std::chrono::duration_cast<std::chrono::milliseconds>(stallNow - g_GekkoStallLastSnapshotTime).count();
                if (waitedMs >= kGekkoStallReportThresholdMs &&
                    (!g_GekkoStallReported || sinceSnapMs >= kGekkoStallSnapshotIntervalMs))
                {
                    g_GekkoStallLastSnapshotTime = stallNow;
                    std::ostringstream stream;
                    stream << "stall " << (g_GekkoStallReported ? "ongoing" : "begin")
                           << " waited_ms=" << waitedMs
                           << " loops=" << g_GekkoWaitingLoops
                           << " frames_ahead=" << std::fixed << std::setprecision(2)
                           << gekko_frames_ahead(g_GekkoSession);
                    append_peer_network_stats(stream);
                    write_gekko_stall_log(stream.str());
                    g_GekkoStallReported = true;
                }
            }

            if (g_GekkoLogEnabled &&
                (g_GekkoWaitingLoops <= 20 || (g_GekkoWaitingLoops % 60) == 0))
            {
                std::ostringstream stream;
                stream << "update_session result=waiting loop=" << g_GekkoWaitingLoops
                       << " events=0";
                write_gekko_log(stream.str());
            }
        }
        else if (g_GekkoLogEnabled)
        {
            std::ostringstream stream;
            stream << "update_session result=events count=" << count;
            for (int i = 0; i < count; i++)
            {
                if (events[i] != nullptr)
                {
                    stream << " event" << i << "=" << gekko_game_event_name(events[i]->type);
                    if (events[i]->type == GekkoAdvanceEvent)
                    {
                        stream << "(frame=" << events[i]->data.adv.frame
                               << ",rollback=" << (events[i]->data.adv.rolling_back ? "true" : "false")
                               << ",runahead=" << (events[i]->data.adv.running_ahead ? "true" : "false")
                               << ")";
                    }
                    else if (events[i]->type == GekkoSaveEvent)
                    {
                        stream << "(frame=" << events[i]->data.save.frame << ")";
                    }
                    else if (events[i]->type == GekkoLoadEvent)
                    {
                        stream << "(frame=" << events[i]->data.load.frame
                               << ",len=" << events[i]->data.load.state_len << ")";
                    }
                }
            }
            write_gekko_log(stream.str());
            g_GekkoWaitingLoops = 0;
        }
        else
        {
            g_GekkoWaitingLoops = 0;
        }

        bool deferSavesUntilFrameEnd = false;
        int visibleInputFrame = -1;
        summaryEventCount += count;
        // An update that rolls back is timed whatever the logging, for local_freeze lines.
        const int loadsBefore = summaryLoadCount;
        const auto eventsTime = count > 0 ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        for (int i = 0; i < count; i++)
        {
            GekkoGameEvent* event = events[i];
            if (event == nullptr)
            {
                continue;
            }

            switch (event->type)
            {
            case GekkoSaveEvent:
            {
                summarySaveCount++;
                PendingGekkoSave save;
                save.frame = event->data.save.frame;
                save.stateOptional = event->data.save.state_optional;
                save.checksum = event->data.save.checksum;
                save.stateLen = event->data.save.state_len;
                save.state = event->data.save.state;
                if (deferSavesUntilFrameEnd)
                {
                    write_gekko_log("save_state result=deferred");
                    g_GekkoPendingSaves.push_back(save);
                }
                else if (!save_gekko_state(save))
                {
                    return 0;
                }
                else
                {
                    summarySaveUs += g_GekkoLastSaveStateUs;
                }
                break;
            }
            case GekkoLoadEvent:
                summaryLoadCount++;
                write_gekko_log("load_state begin");
                // A rollback to frame <= a held keyframe means that frame may be
                // re-simulated differently than we snapshotted — discard the pending
                // keyframe so we never commit a state that diverges from the krec.
                // Re-arm the request so the next polled frame is captured instead of
                // waiting for the UI's next periodic request.
                if (g_GekkoKeyframePending &&
                    event->data.load.frame <= g_GekkoKeyframePendingLiveFrame)
                {
                    g_GekkoKeyframePending = false;
                    g_GekkoKeyframeRequested.store(true, std::memory_order_relaxed);
                    write_gekko_log("keyframe discarded reason=rollback");
                }
                if (!load_gekko_state(event))
                {
                    return 0;
                }
                g_GekkoLastLoadFrame = event->data.load.frame;
                summaryLoadUs += g_GekkoLastLoadStateUs;
                break;
            case GekkoAdvanceEvent:
                write_gekko_log("advance_frame begin");
            {
                const auto latchInputTime = timingEnabled
                    ? std::chrono::steady_clock::now()
                    : std::chrono::steady_clock::time_point{};
                if (!latch_gekko_input(event))
                {
                    return 0;
                }
                if (timingEnabled)
                {
                    summaryLatchInputUs +=
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - latchInputTime).count();
                }

                if (event->data.adv.rolling_back || event->data.adv.running_ahead)
                {
                    if (event->data.adv.rolling_back)
                    {
                        summaryRollbackAdvanceCount++;
                    }
                    if (event->data.adv.running_ahead)
                    {
                        summaryRunaheadAdvanceCount++;
                    }
                    const auto runFrameBeginTime = timingEnabled
                        ? std::chrono::steady_clock::now()
                        : std::chrono::steady_clock::time_point{};
                    const bool ranFrame = run_hidden_frame(event->data.adv.frame);
                    if (!ranFrame)
                    {
                        write_gekko_log("advance_frame result=fail reason=run_frame");
                        return 0;
                    }
                    if (rmgk::replay::IsReplayArmed() &&
                        event->data.adv.rolling_back && !event->data.adv.running_ahead)
                    {
                        rmgk::replay::OnRollbackFrameFast(event->data.adv.frame);
                    }
                    g_GekkoLastRunFrameUs = timingEnabled
                        ? std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - runFrameBeginTime).count()
                        : 0;
                    summaryResimUs += g_GekkoLastRunFrameUs;
                    summaryMaxResimUs = std::max(summaryMaxResimUs, g_GekkoLastRunFrameUs);
                    if (g_GekkoLogEnabled)
                    {
                        CoreRollbackRunFrameStats runFrameStats;
                        const bool hasRunFrameStats = CoreRollbackGetRunFrameStats(runFrameStats);
                        std::ostringstream stream;
                        stream << "advance_frame result=rollback_frame_ok elapsed_us=" << g_GekkoLastRunFrameUs
                               << " rolling_back=" << (event->data.adv.rolling_back ? "true" : "false")
                               << " running_ahead=" << (event->data.adv.running_ahead ? "true" : "false");
                        if (hasRunFrameStats)
                        {
                            stream << " core_total_us=" << runFrameStats.totalUs
                                   << " r4300_us=" << runFrameStats.r4300Us
                                   << " vi_us=" << runFrameStats.viUs
                                   << " new_frame_us=" << runFrameStats.newFrameUs
                                   << " cheats_us=" << runFrameStats.cheatsUs
                                   << " pacing_us=" << runFrameStats.pacingUs
                                   << " input_us=" << runFrameStats.inputUs
                                   << " pause_us=" << runFrameStats.pauseUs
                                   << " netplay_us=" << runFrameStats.netplayUs
                                   << " dynarec_recompiles=" << runFrameStats.dynarecRecompileCount
                                   << " dynarec_recompile_us=" << runFrameStats.dynarecRecompileUs
                                   << " dynarec_invalidate_us=" << runFrameStats.dynarecInvalidateUs
                                   << " dynarec_full_invalidates=" << runFrameStats.dynarecFullInvalidateCount
                                   << " dynarec_range_invalidates=" << runFrameStats.dynarecRangeInvalidateCount
                                   << " dynarec_block_invalidates=" << runFrameStats.dynarecBlockInvalidateCount
                                   << " dynarec_verify_dirty_count=" << runFrameStats.dynarecVerifyDirtyCount
                                   << " dynarec_verify_dirty_us=" << runFrameStats.dynarecVerifyDirtyUs
                                   << " dynarec_get_addr_count=" << runFrameStats.dynarecGetAddrCount
                                   << " dynarec_get_addr_us=" << runFrameStats.dynarecGetAddrUs
                                   << " dynarec_get_addr_ht_count=" << runFrameStats.dynarecGetAddrHtCount
                                   << " dynarec_get_addr_32_count=" << runFrameStats.dynarecGetAddr32Count
                                   << " dynarec_dynamic_linker_count=" << runFrameStats.dynarecDynamicLinkerCount
                                   << " dynarec_dynamic_linker_us=" << runFrameStats.dynarecDynamicLinkerUs
                                   << " dynarec_dynamic_linker_ds_count=" << runFrameStats.dynarecDynamicLinkerDsCount
                                   << " dynarec_dynamic_linker_ds_us=" << runFrameStats.dynarecDynamicLinkerDsUs
                                   << " cached_code_full_invalidates=" << runFrameStats.cachedCodeFullInvalidateCount
                                   << " cached_code_range_invalidates=" << runFrameStats.cachedCodeRangeInvalidateCount
                                   << " interrupt_count=" << runFrameStats.interruptCount
                                   << " interrupt_us=" << runFrameStats.interruptUs
                                   << " interrupt_max_us=" << runFrameStats.interruptMaxUs
                                   << " interrupt_max_type=" << runFrameStats.interruptMaxType
                                   << " interrupt_vi_count=" << runFrameStats.interruptViCount
                                   << " interrupt_vi_us=" << runFrameStats.interruptViUs
                                   << " interrupt_compare_count=" << runFrameStats.interruptCompareCount
                                   << " interrupt_compare_us=" << runFrameStats.interruptCompareUs
                                   << " interrupt_check_count=" << runFrameStats.interruptCheckCount
                                   << " interrupt_check_us=" << runFrameStats.interruptCheckUs
                                   << " interrupt_si_count=" << runFrameStats.interruptSiCount
                                   << " interrupt_si_us=" << runFrameStats.interruptSiUs
                                   << " interrupt_pi_count=" << runFrameStats.interruptPiCount
                                   << " interrupt_pi_us=" << runFrameStats.interruptPiUs
                                   << " interrupt_ai_count=" << runFrameStats.interruptAiCount
                                   << " interrupt_ai_us=" << runFrameStats.interruptAiUs
                                   << " interrupt_sp_count=" << runFrameStats.interruptSpCount
                                   << " interrupt_sp_us=" << runFrameStats.interruptSpUs
                                   << " interrupt_dp_count=" << runFrameStats.interruptDpCount
                                   << " interrupt_dp_us=" << runFrameStats.interruptDpUs
                                   << " interrupt_rsp_dma_count=" << runFrameStats.interruptRspDmaCount
                                   << " interrupt_rsp_dma_us=" << runFrameStats.interruptRspDmaUs
                                   << " interrupt_rsp_task_count=" << runFrameStats.interruptRspTaskCount
                                   << " interrupt_rsp_task_us=" << runFrameStats.interruptRspTaskUs
                                   << " ai_set_frequency_count=" << runFrameStats.aiSetFrequencyCount
                                   << " ai_set_frequency_us=" << runFrameStats.aiSetFrequencyUs
                                   << " ai_push_samples_count=" << runFrameStats.aiPushSamplesCount
                                   << " ai_push_samples_us=" << runFrameStats.aiPushSamplesUs
                                   << " ai_fifo_pop_count=" << runFrameStats.aiFifoPopCount
                                   << " ai_fifo_pop_us=" << runFrameStats.aiFifoPopUs
                                   << " ai_raise_interrupt_count=" << runFrameStats.aiRaiseInterruptCount
                                   << " ai_raise_interrupt_us=" << runFrameStats.aiRaiseInterruptUs
                                   << " emumode=" << runFrameStats.emumode
                                   << " cp0_count_before=" << runFrameStats.cp0CountBefore
                                   << " cp0_count_after=" << runFrameStats.cp0CountAfter
                                   << " cp0_count_delta=" << (runFrameStats.cp0CountAfter - runFrameStats.cp0CountBefore)
                                   << " next_interrupt_before=" << runFrameStats.nextInterruptBefore
                                   << " next_interrupt_after=" << runFrameStats.nextInterruptAfter
                                   << " pc_before=0x" << std::hex << runFrameStats.pcBefore
                                   << " pc_after=0x" << runFrameStats.pcAfter
                                   << " dynarec_pcaddr_before=0x" << runFrameStats.dynarecPcaddrBefore
                                   << " dynarec_pcaddr_after=0x" << runFrameStats.dynarecPcaddrAfter
                                   << " cp0_last_addr_before=0x" << runFrameStats.cp0LastAddrBefore
                                   << " cp0_last_addr_after=0x" << runFrameStats.cp0LastAddrAfter << std::dec
                                   << " dynarec_cycle_count_before=" << runFrameStats.dynarecCycleCountBefore
                                   << " dynarec_cycle_count_after=" << runFrameStats.dynarecCycleCountAfter
                                   << " dynarec_pending_exception_before=" << runFrameStats.dynarecPendingExceptionBefore
                                   << " dynarec_pending_exception_after=" << runFrameStats.dynarecPendingExceptionAfter
                                   << " dynarec_stop_before=" << runFrameStats.dynarecStopBefore
                                   << " dynarec_stop_after=" << runFrameStats.dynarecStopAfter
                                   << " delay_slot_before=" << runFrameStats.delaySlotBefore
                                   << " delay_slot_after=" << runFrameStats.delaySlotAfter
                                   << " current_frame_before=" << runFrameStats.currentFrameBefore
                                   << " current_frame_after=" << runFrameStats.currentFrameAfter
                                   << " output_flags=" << runFrameStats.outputFlags;
                        }
                        write_gekko_log(stream.str());
                    }
                    g_GekkoHasLatchedInput = false;
                }
                else
                {
                    write_gekko_log("advance_frame result=real_frame_ready");
                    visibleInputFrame = event->data.adv.frame;
                    deferSavesUntilFrameEnd = true;
                }
                break;
            }
            default:
                break;
            }
        }
        if (summaryLoadCount > 0 && !redraw_frames(visibleInputFrame - 1))
        {
            return 0;
        }
        if (summaryLoadCount > loadsBefore)
        {
            const long long rolledBackUs = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - eventsTime).count();
            g_LagMeter.rollbackUs += rolledBackUs;
            g_FrameTime.total.resimUs += rolledBackUs;
        }

        if (visibleInputFrame >= 0)
        {
            if (g_GekkoDebugFrameOutput >= 0)
            {
                CoreSetFrameOutput(g_GekkoDebugFrameOutput);
                if (g_GekkoLogEnabled && g_GekkoLogFrames < kGekkoMaxLoggedFrames)
                {
                    std::ostringstream stream;
                    stream << "debug_frame_output flags=" << g_GekkoDebugFrameOutput;
                    write_gekko_log(stream.str());
                }
            }
            if (g_GekkoLogEnabled)
            {
                const auto endTime = std::chrono::steady_clock::now();
                const auto elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(endTime - beginTime).count();
                if (elapsedUs >= 2000 || summaryRollbackAdvanceCount > 0 || summaryLoadCount > 0 || summaryWaitLoops > 0)
                {
                    std::ostringstream stream;
                    stream << "frame_summary elapsed_us=" << elapsedUs
                           << " events=" << summaryEventCount
                           << " saves=" << summarySaveCount
                           << " loads=" << summaryLoadCount
                           << " rollback_advances=" << summaryRollbackAdvanceCount
                           << " runahead_advances=" << summaryRunaheadAdvanceCount
                           << " wait_loops=" << summaryWaitLoops
                           << " debug_begin_us=" << summaryDebugBeginUs
                           << " network_poll_us=" << summaryNetworkPollUs
                           << " pacing_us=" << summaryPacingUs
                           << " pad_wait_us=" << g_PadWait.lastWaitUs
                           << " submit_input_us=" << summarySubmitInputUs
                           << " update_session_us=" << summaryUpdateSessionUs
                           << " latch_input_us=" << summaryLatchInputUs
                           << " save_total_us=" << summarySaveUs
                           << " load_total_us=" << summaryLoadUs
                           << " resim_total_us=" << summaryResimUs
                           << " resim_max_us=" << summaryMaxResimUs
                           << " last_load_us=" << g_GekkoLastLoadStateUs
                           << " last_save_us=" << g_GekkoLastSaveStateUs
                           << " last_run_frame_us=" << g_GekkoLastRunFrameUs
                           << " pending_save_us=" << g_GekkoLastPendingSaveUs
                           << " frames_ahead=" << std::fixed << std::setprecision(2)
                           << gekko_frames_ahead(g_GekkoSession)
                           << " target_scale=" << std::setprecision(4) << g_GekkoTimesyncTargetScale
                           << " speed_scale=" << g_GekkoSpeedScale;
                    if (summaryWaitLoops > 0 || summaryLoadCount > 0)
                    {
                        append_peer_network_stats(stream);
                    }
                    write_gekko_log(stream.str());
                }
            }
            const auto traceBeginTotalUs = timingEnabled
                ? std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - beginTime).count()
                : 0;

            rmgk_pacing_trace_begin_frame(
                summaryEventCount,
                summarySaveCount,
                summaryLoadCount,
                summaryRollbackAdvanceCount,
                summaryRunaheadAdvanceCount,
                summaryWaitLoops,
                summaryDebugBeginUs,
                traceBeginTotalUs,
                summaryNetworkPollUs,
                summaryPacingUs,
                summarySubmitInputUs,
                summaryUpdateSessionUs,
                summaryLatchInputUs,
                summarySaveUs,
                summaryLoadUs,
                summaryResimUs,
                summaryMaxResimUs,
                summaryWaitUs,
                summaryMaxWaitUs,
                visibleInputFrame,
                window.waitedUs);

            // The pad wait ran before this update; a stall after it is no fault of the wait.
            g_PadWait.stalled = summaryWaitLoops > 0;
            g_FrameTime.frame = visibleInputFrame;
            lag_meter_frame(summaryLoadCount, summaryRollbackAdvanceCount);
            g_LobbyTiming.frameDepth = summaryRollbackAdvanceCount;
            write_gekko_log("begin_frame result=real_frame");
            CorePluginsSetGfxSessionFrame(visibleInputFrame);
            fblock::arm_shown(visibleInputFrame);
            g_GekkoShownFrame = visibleInputFrame;
            return 1;
        }

        //std::this_thread::sleep_for(std::chrono::microseconds(kGekkoWaitSleepUs)); // Not accurate enough in windows
        const auto traceWaitBegin = std::chrono::steady_clock::now();

        rmgk::timing::PreciseWaitFor(
            std::chrono::microseconds{kGekkoWaitSleepUs},
            std::chrono::microseconds{kGekkoWaitSleepUs});

        const auto retryEnd = std::chrono::steady_clock::now();
        if (measureWork)
        {
            // An empty poll and its retry wait are network stall time. If we
            // restored or replayed frames, keep that work and exclude only the wait.
            g_LobbyTiming.decisionStart += retryEnd - (count == 0 ? updateSessionTime : traceWaitBegin);
        }
        const long long traceWaitUs =
            std::chrono::duration_cast<std::chrono::microseconds>(retryEnd - traceWaitBegin).count();
        lag_meter_waited(traceWaitUs);

        summaryWaitUs += traceWaitUs;
        summaryMaxWaitUs =
            std::max(summaryMaxWaitUs, traceWaitUs);
    }
}

int rollback_execute_end_frame(void* userData)
{
    (void)userData;
    // Fallback for video backends that present without a VidExt GL swap.
    rmgk_gekko::pace_after_present();
    fblock::after_shown();
    if (fblock::g_SpareDeadline != std::chrono::steady_clock::time_point{})
    {
        // the rest of the present's wait, after lockstep's work (pace_after_present)
        const long long waited = wait_for_frame_phase(fblock::g_SpareDeadline);
        fblock::g_SpareDeadline = {};
        if (g_RmgkPacingTraceEnabled && g_RmgkPacingTraceActiveRow < g_RmgkPacingTraceRows.size())
            g_RmgkPacingTraceRows[g_RmgkPacingTraceActiveRow].afterPresentWaitUs = waited;
    }
    const bool timingEnabled =
        g_GekkoLogEnabled || g_RmgkPacingTraceEnabled;
    const auto beginTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    write_gekko_log("end_frame begin");
    const auto pendingSaveBeginTime = timingEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    // The save itself waits for the next frame (see process_pending_saves),
    // but the confirmation below needs this frame's save data tracked now.
    for (const PendingGekkoSave& save : g_GekkoPendingSaves)
    {
        CoreNetplaySaveTrackStateSaved(save.frame);
    }
    if (g_GekkoSession != nullptr)
    {
        const int confirmedFrame = gekko_confirmed_frame(g_GekkoSession);
        CoreNetplaySaveTrackEndFrame(confirmedFrame);
        if (rmgk::replay::IsReplayArmed() &&
            g_GekkoHasLatchedInput && g_GekkoLatchedFrame >= 0 && !g_GekkoLatchedRunningAhead)
        {
            rmgk::replay::OnRollbackFrameFast(g_GekkoLatchedFrame);
        }
        rmgk::replay::OnRollbackConfirmedFast(confirmedFrame);
    }
    user_save_check_confirmed();
    if (rmgk_statelog::active() && g_GekkoSession != nullptr)
    {
        // A save still waiting can replace its frame's state.
        int confirmed = gekko_confirmed_frame(g_GekkoSession);
        for (const PendingGekkoSave& save : g_GekkoPendingSaves)
        {
            confirmed = std::min(confirmed, save.frame - 1);
        }
        rmgk_statelog::on_confirmed(confirmed);
    }
    const auto pendingSaveUs = timingEnabled
        ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - pendingSaveBeginTime).count()
        : 0;
    long long debugEndUs = 0;
    if (g_GekkoDebugEndFrame != nullptr)
    {
        // The hook may change the emulator, so save this frame first.
        if (!process_pending_saves())
        {
            write_gekko_log("end_frame result=fail reason=save");
            return 0;
        }
        const auto debugEndBeginTime = timingEnabled
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        if (!g_GekkoDebugEndFrame(g_GekkoDebugUserData))
        {
            write_gekko_log("end_frame result=fail reason=debug_hook");
            return 0;
        }
        if (timingEnabled)
        {
            debugEndUs =
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - debugEndBeginTime).count();
        }
    }
    g_GekkoHasLatchedInput = false;
    update_session_rumble();

    const auto traceEndTotalUs = timingEnabled
        ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - beginTime).count()
        : 0;

    rmgk_pacing_trace_end_frame(
        traceEndTotalUs,
        pendingSaveUs,
        debugEndUs);

    if (g_GekkoLogEnabled)
    {
        const auto totalUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - beginTime).count();
        std::ostringstream stream;
        stream << "end_frame result=ok total_us=" << totalUs
               << " pending_save_us=" << pendingSaveUs
               << " debug_end_us=" << debugEndUs;
        write_gekko_log(stream.str());
    }
    else
    {
        write_gekko_log("end_frame result=ok");
    }
    return 1;
}
#endif
} // namespace

CORE_EXPORT bool rmgk_gekko::start_p2p_session(const char* gameName, int players, int inputSize,
    int localPlayer, unsigned short localPort, const char* remoteIp, unsigned short remotePort, int localDelay, int predictionWindow)
{
#ifndef RMGK_HAVE_GEKKONET
    (void)gameName;
    (void)players;
    (void)inputSize;
    (void)localPlayer;
    (void)localPort;
    (void)remoteIp;
    (void)remotePort;
    (void)localDelay;
    (void)predictionWindow;
    return false;
#else
    close_session();

    g_GekkoLocalPlayer = localPlayer;
    g_GekkoStopRequested.store(false, std::memory_order_relaxed);
    reset_gekko_log();

    if (gameName == nullptr || players < 2 || players > 4 || inputSize != static_cast<int>(sizeof(uint32_t)) ||
        localPlayer < 1 || localPlayer > players || remoteIp == nullptr || remoteIp[0] == '\0' || remotePort == 0)
    {
        write_gekko_log("start_p2p_session result=fail reason=invalid_params");
        return false;
    }

    if (!gekko_create(&g_GekkoSession, GekkoGameSession))
    {
        write_gekko_log("gekko_create result=fail");
        return false;
    }

    const int clampedLocalDelay = std::clamp(localDelay, 0, 10);
    const int clampedPredictionWindow = std::clamp(predictionWindow, 1, kGekkoMaxPredictionWindow);
    lag_meter_reset(nullptr, 0);

    g_GekkoSessionLocalDelay = clampedLocalDelay;
    g_GekkoSessionPredictionWindow = clampedPredictionWindow;

    GekkoConfig config = {};
    config.num_players = static_cast<unsigned char>(players);
    config.max_spectators = 0;
    config.input_prediction_window = static_cast<unsigned char>(clampedPredictionWindow);
    config.input_size = static_cast<unsigned int>(inputSize);
    configure_gekko_state_storage(config);
    config.limited_saving = false;
    config.desync_detection = true;
    config.check_distance = 10;
    gekko_start(g_GekkoSession, &config);
    reset_live_settings(clampedLocalDelay, clampedPredictionWindow);
#ifdef RMGK_HAVE_P2P_TRANSPORT
    p2p_rollback_transport_clear();
    gekko_net_adapter_set(g_GekkoSession, &g_GekkoP2PAdapter);
#else
#ifdef _WIN32
    CoreSetError("GekkoNet P2P transport is unavailable in this build");
    close_session();
    return false;
#else
    try
    {
        gekko_net_adapter_set(g_GekkoSession, gekko_default_adapter(localPort));
    }
    catch (const std::exception& e)
    {
        std::ostringstream stream;
        stream << "start_p2p_session result=fail reason=adapter local_port=" << localPort
               << " error=" << e.what();
        write_gekko_log(stream.str());
        CoreSetError("GekkoNet adapter initialization failed: " + std::string(e.what()));
        close_session();
        return false;
    }
#endif
#endif
    gekko_set_runahead(g_GekkoSession, 0);

    g_GekkoPlayers = players;
    g_GekkoActors = players; // direct P2P seats are always contiguous 1..players
    g_GekkoInputSize = inputSize;
    g_GekkoLocalHandle = -1;
    g_GekkoRemoteHandle = -1;
    g_GekkoPlayerHandles.assign(static_cast<size_t>(players), -1);
    g_GekkoLocalHandles.assign(static_cast<size_t>(players), -1);
    g_GekkoLatchedInput.assign(static_cast<size_t>(players * inputSize), 0);
    g_GekkoHasLatchedInput = false;
    g_GekkoLatchedFrame = -1;
    g_GekkoLatchedRunningAhead = false;
    g_GekkoFrameInputBuffer.clear();
    rmgk::replay::OnRollbackSessionReset(false);
    g_GekkoMaxObservedFrame = -1;
    g_GekkoLastRecordedFrame = -1;
    g_GekkoFramesSinceInput = 0;
    g_GekkoPendingSaves.clear();
    g_GekkoRanFrames = {};
    g_GekkoLastLoadFrame = -1;
    g_GekkoShownFrame = -1;

    if (g_GekkoLogEnabled)
    {
        std::ostringstream stream;
        stream << "start_p2p_session game=" << gameName
               << " players=" << players
               << " input_size=" << inputSize
               << " local_player=" << localPlayer
               << " local_port=" << localPort
               << " remote_ip=" << remoteIp
               << " remote_port=" << remotePort
               << " local_delay=" << localDelay
               << " clamped_local_delay=" << clampedLocalDelay
               << " prediction_window=" << predictionWindow
               << " clamped_prediction_window=" << clampedPredictionWindow
               << " cpu_mode=dynarec"
               << " dynarec_rollback=pumped"
               << " state_capacity=" << g_GekkoStateCapacity;
        write_gekko_log(stream.str());
    }

    std::string remoteAddress = std::string(remoteIp) + ":" + std::to_string(remotePort);
#ifdef RMGK_HAVE_P2P_TRANSPORT
    remoteAddress = "p2p-peer";
    g_GekkoP2PRemoteAddress = remoteAddress;
#endif
    for (int player = 1; player <= players; player++)
    {
        if (player == localPlayer)
        {
            const int handle = gekko_add_actor(g_GekkoSession, GekkoLocalPlayer, nullptr);
            if (handle < 0)
            {
                write_gekko_log("gekko_add_actor result=fail type=local");
                close_session();
                return false;
            }
            g_GekkoLocalHandle = handle;
            g_GekkoPlayerHandles[static_cast<size_t>(player - 1)] = handle;
            g_GekkoLocalHandles[static_cast<size_t>(player - 1)] = handle;
            gekko_set_local_delay(g_GekkoSession, handle, static_cast<unsigned char>(clampedLocalDelay));
            if (g_GekkoLogEnabled)
            {
                std::ostringstream stream;
                stream << "gekko_add_actor result=ok player=" << player << " type=local handle=" << handle;
                write_gekko_log(stream.str());
            }
        }
        else
        {
            GekkoNetAddress address = {};
            address.data = remoteAddress.data();
            address.size = static_cast<unsigned int>(remoteAddress.size());
            const int handle = gekko_add_actor(g_GekkoSession, GekkoRemotePlayer, &address);
            if (handle < 0)
            {
                write_gekko_log("gekko_add_actor result=fail type=remote");
                close_session();
                return false;
            }
            if (g_GekkoRemoteHandle < 0)
            {
                g_GekkoRemoteHandle = handle;
            }
            g_GekkoPlayerHandles[static_cast<size_t>(player - 1)] = handle;
            if (g_GekkoLogEnabled)
            {
                std::ostringstream stream;
                stream << "gekko_add_actor result=ok player=" << player
                       << " type=remote handle=" << handle
                       << " remote=" << remoteAddress;
                write_gekko_log(stream.str());
            }
        }
    }

    if (g_GekkoLocalHandle < 0)
    {
        write_gekko_log("start_p2p_session result=fail reason=no_local_handle");
        close_session();
        return false;
    }

    if (!install_core_input_callback())
    {
        write_gekko_log("install_core_input_callback result=fail");
        close_session();
        return false;
    }
    write_gekko_log("install_core_input_callback result=ok");
    report_match_started(true, false, players, 1, 1, clampedLocalDelay, clampedPredictionWindow);
    return true;
#endif
}

CORE_EXPORT bool rmgk_gekko::start_lobby_session(const char* gameName, int players, int inputSize,
    int localPlayer, unsigned short localPort,
    const LobbyRemotePeer* remotes, int numRemotes,
    int localDelay, int predictionWindow, int joinEpoch,
    const std::vector<LobbyLocalSeat>& extraLocals, uint64_t matchId)
{
#ifndef RMGK_HAVE_GEKKONET
    (void)extraLocals;
    (void)matchId;
    (void)joinEpoch;
    (void)gameName;
    (void)players;
    (void)inputSize;
    (void)localPlayer;
    (void)localPort;
    (void)remotes;
    (void)numRemotes;
    (void)localDelay;
    (void)predictionWindow;
    return false;
#else
    // The lobby lends its anchor descriptor immediately before starting the
    // match, but close_session() treats the descriptor as session state and
    // clears it. Latch the lend across the cleanup, or every lobby match falls
    // through to the default adapter and tries to bind a port the lobby's own
    // socket still holds — which can never succeed under the shared-socket
    // model (the anchor is deliberately never released).
    const ExtSocket lentSocket = g_GekkoExternalSocket.load();
    close_session();
    g_GekkoExternalSocket.store(lentSocket);
#ifdef NETPLAY
    g_LobbyMatchId = matchId;
#else
    (void)matchId;
#endif

    g_GekkoLocalPlayer = localPlayer;
    g_GekkoStopRequested.store(false, std::memory_order_relaxed);
    reset_gekko_log();

    // `players` is the highest occupied SEAT, not the player count — seats may
    // be sparse (P1 + P3 with P2 empty), so numRemotes can be short of
    // players - 1. It can never exceed it: seats are unique and one is ours.
    // It can be 0: a host playing alone until someone is added.
    const int numLocals = static_cast<int>(extraLocals.size()) + 1;
    if (gameName == nullptr || players < 2 || players > 4 || inputSize != static_cast<int>(sizeof(uint32_t)) ||
        localPlayer < 1 || localPlayer > players || (remotes == nullptr && numRemotes > 0) ||
        numRemotes < 0 || numRemotes + numLocals > players || (joinEpoch >= 0 && numRemotes < 1))
    {
        write_gekko_log("start_lobby_session result=fail reason=invalid_params");
        return false;
    }
    configure_lobby_timing();
    {
        CoreNetplayControllers controllers;
        g_GekkoUnplugsPorts = CoreGetSessionControllers(controllers) && controllers.PluggedPorts != 0;
    }

    // Validate per-remote ICE identities (or legacy endpoints) and slot
    // uniqueness before we touch GekkoNet.
    bool slotSeen[5] = { false, false, false, false, false }; // index 1..4
    slotSeen[localPlayer] = true;
    if (!extraLocals.empty())
    {
        g_GekkoSeatControllers.assign(static_cast<size_t>(players), -1);
        g_GekkoSeatControllers[static_cast<size_t>(localPlayer - 1)] = 0;
    }
    for (const LobbyLocalSeat& seat : extraLocals)
    {
        if (seat.slot < 1 || seat.slot > players || slotSeen[seat.slot] ||
            seat.controller < 0 || seat.controller > 3)
        {
            g_GekkoSeatControllers.clear();
            write_gekko_log("start_lobby_session result=fail reason=bad_local_seat");
            return false;
        }
        slotSeen[seat.slot] = true;
        g_GekkoSeatControllers[static_cast<size_t>(seat.slot - 1)] = seat.controller;
    }
    bool sawIce = false;
    bool sawLegacyEndpoint = false;
    for (int i = 0; i < numRemotes; i++)
    {
        const LobbyRemotePeer& peer = remotes[i];
        if (peer.slot < 1 || peer.slot > players ||
            slotSeen[peer.slot] ||
            (peer.userId == 0 && (peer.ip.empty() || peer.port == 0)))
        {
            write_gekko_log("start_lobby_session result=fail reason=bad_remote_peer");
            return false;
        }
        sawIce = sawIce || peer.userId != 0;
        sawLegacyEndpoint = sawLegacyEndpoint || peer.userId == 0;
        slotSeen[peer.slot] = true;
    }
    if (sawIce && sawLegacyEndpoint)
    {
        write_gekko_log("start_lobby_session result=fail reason=mixed_lobby_transports");
        return false;
    }
    log_local_inputs(localPlayer, extraLocals);
    // Alone there's nobody to reach yet, and anyone added later comes through ICE.
    bool useIce = sawIce || numRemotes == 0;
#ifdef NETPLAY
    // A late joiner holds on its boot frame until it's connected to everyone.
    if (useIce && joinEpoch < 0)
    {
        for (int i = 0; i < numRemotes; ++i)
        {
            if (!LobbyIce::peer_connected(remotes[i].userId))
            {
                CoreSetError("A rollback lobby ICE peer disconnected before emulation started.");
                write_gekko_log("start_lobby_session result=fail reason=ice_peer_not_connected");
                return false;
            }
        }
    }
#else
    useIce = false;
#endif

    const int clampedLocalDelay = std::clamp(localDelay, 0, 10);
    const int clampedPredictionWindow = std::clamp(predictionWindow, 1, kGekkoMaxPredictionWindow);
    lag_meter_reset(remotes, numRemotes);

#ifdef NETPLAY
    if (joinEpoch >= 0)
    {
        // A late joiner has no session to start yet: it boots, then holds
        // until the host's state at the cut arrives (run_join_hold).
        if (!useIce)
        {
            write_gekko_log("start_lobby_session result=fail reason=join_needs_ice");
            return false;
        }
        g_GekkoPlayers = players;
        g_GekkoInputSize = inputSize;
        g_GekkoLatchedInput.assign(static_cast<size_t>(players * inputSize), 0);
        g_GekkoJoinRemotes.assign(remotes, remotes + numRemotes);
        g_GekkoJoinEpoch = joinEpoch;
        g_GekkoJoinDelay = clampedLocalDelay;
        g_GekkoJoinPredictionWindow = clampedPredictionWindow;
        g_GekkoJoinHoldPhase = JoinHoldPhase::BootFrame;
        reset_live_settings(clampedLocalDelay, clampedPredictionWindow);
        std::ostringstream stream;
        stream << "joiner start seats=" << players << " local_player=" << localPlayer
               << " locals=" << numLocals << " epoch=" << joinEpoch << " remotes=" << numRemotes;
        log_late_join(stream.str());
        if (!install_core_input_callback())
        {
            write_gekko_log("install_core_input_callback result=fail");
            close_session();
            return false;
        }
        report_match_started(false, true, numRemotes + numLocals, numLocals, count_remote_pcs(remotes, numRemotes),
            clampedLocalDelay, clampedPredictionWindow);
        return true;
    }
#endif

    if (!gekko_create(&g_GekkoSession, GekkoGameSession))
    {
        write_gekko_log("gekko_create result=fail");
        return false;
    }

    GekkoConfig config = {};
    // ACTOR count, not seat count. GekkoNet's frame advance
    // (SyncSystem::GetCurrentInputs) requires an input in every buffer
    // 0..num_players-1, and handles are handed out densely in add order — so
    // sizing the session by the highest occupied seat leaves the buffers above
    // the actor count owned by nobody, no frame ever advances, and a sparse
    // room (P1+P2+P4 with P3 empty) sits on a black screen. Seats stay sparse
    // at the PORT layer: g_GekkoPlayers keeps the seat count and
    // latch_gekko_input maps seat -> dense handle, zeroing the holes.
    config.num_players = static_cast<unsigned char>(numRemotes + numLocals);
    config.max_spectators = 0;
    config.input_prediction_window = static_cast<unsigned char>(clampedPredictionWindow);
    config.input_size = static_cast<unsigned int>(inputSize);
    configure_gekko_state_storage(config);
    config.limited_saving = false;
    config.desync_detection = true;
    config.check_distance = 10;
    gekko_start(g_GekkoSession, &config);
    reset_live_settings(clampedLocalDelay, clampedPredictionWindow);
    set_left_player_input();

    g_GekkoUsingIceAdapter = useIce;
    g_GekkoUsingExternalSocket = !useIce && (g_GekkoExternalSocket.load() != kExtSocketNone);
#ifdef NETPLAY
    if (g_GekkoUsingIceAdapter)
    {
        LobbyIce::take_packets(LobbyIceChannel::Gekko);
        gekko_net_adapter_set(g_GekkoSession, &g_GekkoIceAdapter);
        write_gekko_log("start_lobby_session transport=libjuice_ice");
    }
    else
#endif
    if (g_GekkoUsingExternalSocket)
    {
        gekko_net_adapter_set(g_GekkoSession, &g_GekkoExternalAdapter);
        if (g_GekkoLogEnabled)
        {
            std::ostringstream stream;
            stream << "start_lobby_session transport=shared_anchor_socket local_port=" << localPort;
            write_gekko_log(stream.str());
        }
    }
    else
    {
        try
        {
            gekko_net_adapter_set(g_GekkoSession, gekko_default_adapter(localPort));
        }
        catch (const std::exception& e)
        {
            std::ostringstream stream;
            stream << "start_lobby_session result=fail reason=adapter local_port=" << localPort
                   << " error=" << e.what();
            write_gekko_log(stream.str());
            CoreSetError("GekkoNet adapter initialization failed: " + std::string(e.what()));
            close_session();
            return false;
        }
    }

    gekko_set_runahead(g_GekkoSession, 0);

    // The lobby server decides when a player has left (MATCH_PEER_LEFT, applied
    // through request_disconnect_player), and every seat hears it. GekkoNet's own
    // silence timeout runs separately on each peer, and a player dropped by one
    // is dropped by all, so a ~5 s hitch on one client could end the match for
    // it. Leave drops to the lobby and keep only a long fallback (see
    // kGekkoLobbyPeerTimeoutMs).
    gekko_set_disconnect_timeout(g_GekkoSession, kGekkoLobbyPeerTimeoutMs);

    g_GekkoPlayers = players;
    g_GekkoActors = numRemotes + numLocals;
    g_GekkoInputSize = inputSize;
    g_GekkoLocalHandle = -1;
    g_GekkoRemoteHandle = -1;
    g_GekkoPlayerHandles.assign(static_cast<size_t>(players), -1);
    g_GekkoSeatPeers.assign(static_cast<size_t>(players), 0);
    g_GekkoLocalHandles.assign(static_cast<size_t>(players), -1);
    g_GekkoLatchedInput.assign(static_cast<size_t>(players * inputSize), 0);
    g_GekkoHasLatchedInput = false;
    g_GekkoPendingSaves.clear();
    g_GekkoRanFrames = {};
    g_GekkoLastLoadFrame = -1;
    g_GekkoShownFrame = -1;

    if (g_GekkoLogEnabled)
    {
        std::ostringstream stream;
        stream << "start_lobby_session game=" << gameName
               << " locals=" << numLocals
               << " seats=" << players
               << " actors=" << g_GekkoActors
               << " input_size=" << inputSize
               << " local_player=" << localPlayer
               << " local_port=" << localPort
               << " local_delay=" << localDelay
               << " clamped_local_delay=" << clampedLocalDelay
               << " prediction_window=" << predictionWindow
               << " clamped_prediction_window=" << clampedPredictionWindow
               << " transport=" << (useIce ? "libjuice_ice" :
                    (g_GekkoUsingExternalSocket ? "shared_anchor_socket" : "gekko_default_udp"))
               << " present_lead_ms=" << g_LobbyTiming.presentLead.count()
               << " remote_decision_shift_ms=" << g_LobbyTiming.remoteDecisionShift.count()
               << " num_remotes=" << numRemotes
               << " peer_timeout_ms=" << kGekkoLobbyPeerTimeoutMs;
        for (int i = 0; i < numRemotes; i++)
        {
            stream << " remote[" << i << "]=slot" << remotes[i].slot;
            if (remotes[i].userId != 0)
                stream << "@ice:" << remotes[i].userId;
            else
                stream << "@" << remotes[i].ip << ":" << remotes[i].port;
        }
        write_gekko_log(stream.str());
    }

    if (!add_lobby_actors(remotes, numRemotes, clampedLocalDelay))
    {
        write_gekko_log("start_lobby_session result=fail reason=actors");
        close_session();
        return false;
    }
    g_GekkoSessionEpoch.store(0);
    g_GekkoLobbySession = true;

    if (!install_core_input_callback())
    {
        write_gekko_log("install_core_input_callback result=fail");
        close_session();
        return false;
    }
    write_gekko_log("install_core_input_callback result=ok");
    report_match_started(false, false, numRemotes + numLocals, numLocals, count_remote_pcs(remotes, numRemotes),
        clampedLocalDelay, clampedPredictionWindow);
    return true;
#endif
}

CORE_EXPORT bool rmgk_gekko::start_local_session(const char* gameName, int players, int inputSize, int localDelay)
{
#ifndef RMGK_HAVE_GEKKONET
    (void)gameName;
    (void)players;
    (void)inputSize;
    (void)localDelay;
    return false;
#else
    close_session();

    g_GekkoLocalPlayer = 1;
    g_GekkoStopRequested.store(false, std::memory_order_relaxed);
    reset_gekko_log();

    if (gameName == nullptr || players < 1 || players > 4 || inputSize != static_cast<int>(sizeof(uint32_t)))
    {
        write_gekko_log("start_local_session result=fail reason=invalid_params");
        return false;
    }
    configure_lobby_timing();

    if (!gekko_create(&g_GekkoSession, GekkoGameSession))
    {
        write_gekko_log("gekko_create result=fail");
        return false;
    }

    const int clampedLocalDelay = std::clamp(localDelay, 0, 10);
    const int predictionWindow = 7;

    g_GekkoSessionLocalDelay = clampedLocalDelay;
    g_GekkoSessionPredictionWindow = predictionWindow;

    GekkoConfig config = {};
    config.num_players = static_cast<unsigned char>(players);
    config.max_spectators = 0;
    config.input_prediction_window = static_cast<unsigned char>(predictionWindow);
    config.input_size = static_cast<unsigned int>(inputSize);
    configure_gekko_state_storage(config);
    config.limited_saving = false;
    config.desync_detection = true;
    config.check_distance = 10;
    gekko_start(g_GekkoSession, &config);
    reset_live_settings(clampedLocalDelay, predictionWindow);
    gekko_set_runahead(g_GekkoSession, 0);

    g_GekkoPlayers = players;
    g_GekkoActors = players; // local/stress seats are always contiguous 1..players
    g_GekkoInputSize = inputSize;
    g_GekkoLocalHandle = -1;
    g_GekkoRemoteHandle = -1;
    g_GekkoPlayerHandles.assign(static_cast<size_t>(players), -1);
    g_GekkoLocalHandles.assign(static_cast<size_t>(players), -1);
    g_GekkoLatchedInput.assign(static_cast<size_t>(players * inputSize), 0);
    g_GekkoHasLatchedInput = false;
    g_GekkoLatchedFrame = -1;
    g_GekkoLatchedRunningAhead = false;
    g_GekkoFrameInputBuffer.clear();
    rmgk::replay::OnRollbackSessionReset(false);
    g_GekkoMaxObservedFrame = -1;
    g_GekkoLastRecordedFrame = -1;
    g_GekkoFramesSinceInput = 0;
    g_GekkoPendingSaves.clear();
    g_GekkoRanFrames = {};
    g_GekkoLastLoadFrame = -1;
    g_GekkoShownFrame = -1;

    for (int player = 1; player <= players; player++)
    {
        const int handle = gekko_add_actor(g_GekkoSession, GekkoLocalPlayer, nullptr);
        if (handle < 0)
        {
            write_gekko_log("gekko_add_actor result=fail type=local");
            close_session();
            return false;
        }
        if (player == 1)
        {
            g_GekkoLocalHandle = handle;
        }
        g_GekkoPlayerHandles[static_cast<size_t>(player - 1)] = handle;
        g_GekkoLocalHandles[static_cast<size_t>(player - 1)] = handle;
        gekko_set_local_delay(g_GekkoSession, handle, static_cast<unsigned char>(clampedLocalDelay));
        if (g_GekkoLogEnabled)
        {
            std::ostringstream stream;
            stream << "gekko_add_actor result=ok player=" << player << " type=local handle=" << handle;
            write_gekko_log(stream.str());
        }
    }

    if (g_GekkoLocalHandle < 0)
    {
        write_gekko_log("start_local_session result=fail reason=no_local_handle");
        close_session();
        return false;
    }

    if (!install_core_input_callback())
    {
        write_gekko_log("install_core_input_callback result=fail");
        close_session();
        return false;
    }
    write_gekko_log("start_local_session result=ok");
    return true;
#endif
}

CORE_EXPORT void rmgk_gekko::set_external_socket(uintptr_t socketDescriptor)
{
#ifdef RMGK_HAVE_GEKKONET
    g_GekkoExternalSocket.store(static_cast<ExtSocket>(socketDescriptor));
#else
    (void)socketDescriptor;
#endif
}

CORE_EXPORT void rmgk_gekko::clear_external_socket()
{
#ifdef RMGK_HAVE_GEKKONET
    g_GekkoExternalSocket.store(kExtSocketNone);
#endif
}

CORE_EXPORT void rmgk_gekko::close_session()
{
#ifdef RMGK_HAVE_GEKKONET
    rmgk_pacing_trace_flush();
    log_pad_wait_summary();
    log_local_freeze_summary();
    log_desync_summary();
    report_match_ended();
    stop_session_rumble();
    g_PadWait = PadWait{};
    g_GekkoStopRequested.store(false, std::memory_order_relaxed);
    clear_core_input_callback();
    CoreRollbackStopDeltaSaves();
    g_GekkoDeltaSaves = false;
    g_GekkoStateCapacity = kGekkoFullStateCapacity;
    if (g_GekkoSession != nullptr)
    {
        gekko_destroy(&g_GekkoSession);
        // The adopted anchor socket is borrowed — the lobby client owns and
        // keeps it; only the default adapter's own socket is ours to destroy.
        if (!g_GekkoUsingExternalSocket && !g_GekkoUsingIceAdapter)
        {
            gekko_default_adapter_destroy();
        }
    }
    g_GekkoUsingExternalSocket = false;
    g_GekkoUsingIceAdapter = false;
    g_GekkoExternalSocket.store(kExtSocketNone);
    g_GekkoExtResults.clear();
#ifdef NETPLAY
    if (g_LobbyMatchId)
    {
        for (const std::string& line : LobbyButtonHints::summary())
            write_gekko_stall_log(line);
    }
    LobbyButtonHints::reset(0, 0, 0, {});
    g_LobbyMatchId = 0;
    g_GekkoIceResults.clear();
    LobbyIce::take_packets(g_GekkoIceChannel);
    LobbyIce::take_packets(g_GekkoIceStaleChannel);
    g_GekkoIceChannel = LobbyIceChannel::Gekko;
    g_GekkoIceStaleChannel = LobbyIceChannel::Gekko;
#endif
    g_GekkoSession = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
        g_GekkoAdmitPhase = AdmitCutPhase::None;
        g_GekkoAdmitFrame = -1;
        g_GekkoAdmitCaptureState = false;
        g_GekkoAdmitRelease = false;
        g_GekkoAdmitCancel = false;
        g_GekkoAdmitRemotes.clear();
        g_GekkoAdmitHasLayout = false;
        g_GekkoAdmitLayout = {};
        g_GekkoAdmitState.clear();
        g_GekkoJoinStateReady = false;
        g_GekkoJoinState.clear();
    }
    g_GekkoJoinHoldPhase = JoinHoldPhase::None;
    g_GekkoJoinHolding.store(false, std::memory_order_relaxed);
    g_GekkoJoinRemotes.clear();
    g_GekkoCurrentFrame.store(-1);
    g_GekkoSessionEpoch.store(-1);
    g_GekkoLobbySession = false;
    g_GekkoPlayers = 0;
    g_GekkoActors = 0;
    g_GekkoInputSize = 0;
    g_GekkoLocalPlayer = 0;
    g_GekkoLocalHandle = -1;
    g_GekkoRemoteHandle = -1;
    g_GekkoPlayerHandles.clear();
    g_GekkoLocalHandles.clear();
    g_GekkoSeatControllers.clear();
    g_GekkoUnplugsPorts = false;
    g_GekkoSeatPeers.clear();
    g_GekkoCutDepartedPeers.clear();
    {
        std::lock_guard<std::mutex> lock(g_GekkoDisconnectMutex);
        g_GekkoPendingDisconnectSlots.clear();
        g_GekkoPendingDisconnectPeers.clear();
    }
    g_GekkoLatchedInput.clear();
    g_GekkoHasLatchedInput = false;
    g_GekkoLatchedFrame = -1;
    g_GekkoLatchedRunningAhead = false;
    CorePluginsSetGfxSessionFrame(-1);
    fblock::reset();
#ifdef RMGK_HAVE_P2P_TRANSPORT
    // Flush any remaining frames still inside the rollback window at teardown.
    for (auto& entry : g_GekkoFrameInputBuffer)
    {
        n02::recordingWriteInputs(entry.second.data(), static_cast<int>(entry.second.size()));
    }
#endif
    g_GekkoFrameInputBuffer.clear();
    rmgk::replay::OnRollbackSessionReset(false);
    g_GekkoMaxObservedFrame = -1;
    g_GekkoLastRecordedFrame = -1;
    g_GekkoFramesSinceInput = 0;
    g_GekkoExecuting.store(false, std::memory_order_relaxed);
    g_GekkoPendingSaves.clear();
    g_GekkoRanFrames = {};
    g_GekkoLastLoadFrame = -1;
    g_GekkoShownFrame = -1;
    // Reset spectate keyframe capture state for the next session.
    g_GekkoKeyframeRequested.store(false, std::memory_order_relaxed);
    g_GekkoKeyframePending = false;
    g_GekkoKeyframePendingLiveFrame = -1;
    g_GekkoKeyframePendingBuf.clear();
    g_GekkoSpectateProbeStartFrame = -1;
    {
        std::lock_guard<std::mutex> lock(g_GekkoKeyframeReadyMutex);
        g_GekkoKeyframeReady = false;
        g_GekkoKeyframeReadyFrame = -1;
        g_GekkoKeyframeReadyBuf.clear();
    }
    g_GekkoDebugInputProvider = nullptr;
    g_GekkoDebugBeginFrame = nullptr;
    g_GekkoDebugEndFrame = nullptr;
    g_GekkoDebugUserData = nullptr;
    g_GekkoDebugFrameOutput = -1;
    {
        std::lock_guard<std::mutex> lock(g_GekkoClientReplayMutex);
        g_GekkoClientReplayMode = ClientInputReplayMode::Off;
        g_GekkoClientReplayInputs.clear();
        g_GekkoClientReplayIndex = 0;
    }
    g_GekkoSpeedScale = 1.0;
    g_GekkoTimesyncSampleCounter = 0;
    g_GekkoTimesyncTargetScale = 1.0;
    CoreRollbackSetTimesyncScale(1.0);
    // The next session's first samples only say where its controllers are.
    g_InputActivityRestart.store(true, std::memory_order_relaxed);
#ifdef RMGK_HAVE_P2P_TRANSPORT
    g_GekkoP2PRemoteAddress.clear();
#endif
    {
        // The last match's numbers stay readable until the next one starts.
        std::lock_guard<std::mutex> lock(g_LagStatsMutex);
        g_LagStats.active = false;
        g_LagStats.stalledMs = 0;
        g_LagStats.stalledOnSlot = 0;
        g_LagStats.stalledDropMs = -1;
    }
    // A save state the match ended before: give its buffer back. Last, under
    // the request lock, so one asked for from now on finds no match running
    // (request_user_save) instead of waiting for a frame that never comes.
    if (g_UserSavePhase != UserSavePhase::Idle)
    {
        user_save_finish(-1);
    }
    {
        std::unique_lock<std::mutex> lock(g_UserSaveMutex);
        if (g_UserSaveRequested.load(std::memory_order_relaxed))
        {
            g_UserSaveBuf.swap(g_UserSaveIncoming);
            g_UserSaveTaken = g_UserSaveIncomingTaken;
            g_UserSaveIncomingTaken = nullptr;
            g_UserSaveRequested.store(false, std::memory_order_relaxed);
            lock.unlock();
            user_save_finish(-1);
        }
    }
    close_gekko_log();
#endif
}

CORE_EXPORT void rmgk_gekko::request_stop()
{
#ifdef RMGK_HAVE_GEKKONET
    if (g_GekkoExecuting.load(std::memory_order_relaxed))
    {
        g_GekkoStopRequested.store(true, std::memory_order_relaxed);
    }
#endif
}

CORE_EXPORT void rmgk_gekko::request_disconnect_player(int slot)
{
#ifdef RMGK_HAVE_GEKKONET
    if (slot < 1 || slot > 4)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(g_GekkoDisconnectMutex);
    for (int queued : g_GekkoPendingDisconnectSlots)
    {
        if (queued == slot)
        {
            return; // already queued — de-dup
        }
    }
    g_GekkoPendingDisconnectSlots.push_back(slot);
#else
    (void)slot;
#endif
}

CORE_EXPORT void rmgk_gekko::request_disconnect_peer(std::uint64_t peerId)
{
#ifdef RMGK_HAVE_GEKKONET
    if (peerId == 0)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(g_GekkoDisconnectMutex);
    if (std::find(g_GekkoPendingDisconnectPeers.begin(), g_GekkoPendingDisconnectPeers.end(), peerId) ==
        g_GekkoPendingDisconnectPeers.end())
    {
        g_GekkoPendingDisconnectPeers.push_back(peerId);
    }
#else
    (void)peerId;
#endif
}

CORE_EXPORT void rmgk_gekko::set_live_local_delay(int delay)
{
#ifdef RMGK_HAVE_GEKKONET
    g_GekkoLiveLocalDelay.store(delay < 0 ? -1 : delay, std::memory_order_relaxed);
#else
    (void)delay;
#endif
}

// Offline play and replay playback with RMGK_FBLOCK=1 (no GekkoNet session): the
// core's frame callback, emulation thread, shown frames only.
CORE_EXPORT void rmgk_gekko::fblock_offline_frame(unsigned int frameIndex)
{
    fblock::offline_frame(frameIndex);
}

// Emulation ended (offline): lockstep state goes.
CORE_EXPORT void rmgk_gekko::fblock_offline_end()
{
    fblock::offline_end();
}

CORE_EXPORT void rmgk_gekko::set_live_prediction_window(int predictionWindow)
{
#ifdef RMGK_HAVE_GEKKONET
    g_GekkoLivePredictionWindow.store(predictionWindow < 0 ? -1 : predictionWindow,
        std::memory_order_relaxed);
#else
    (void)predictionWindow;
#endif
}

CORE_EXPORT bool rmgk_gekko::is_netplay_session_active()
{
#ifdef RMGK_HAVE_GEKKONET
    return (g_GekkoSession != nullptr && (g_GekkoRemoteHandle >= 0 || g_GekkoLobbySession)) ||
        g_GekkoJoinHoldPhase != JoinHoldPhase::None;
#else
    return false;
#endif
}

CORE_EXPORT void rmgk_gekko::lag_stats(RollbackLagStats& out)
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_LagStatsMutex);
    out = g_LagStats;
#else
    out = RollbackLagStats{};
#endif
}

CORE_EXPORT std::uint64_t rmgk_gekko::local_input_changes()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_InputActivityChanges.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

CORE_EXPORT int rmgk_gekko::current_frame()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoCurrentFrame.load();
#else
    return -1;
#endif
}

CORE_EXPORT int rmgk_gekko::session_epoch()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoSessionEpoch.load();
#else
    return -1;
#endif
}

CORE_EXPORT void rmgk_gekko::arm_admit_cut(int frame, bool captureState)
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
    g_GekkoAdmitPhase = AdmitCutPhase::Requested;
    g_GekkoAdmitFrame = frame;
    g_GekkoAdmitCaptureState = captureState;
    g_GekkoAdmitRelease = false;
    g_GekkoAdmitHasLayout = false;
    g_GekkoAdmitCancel = false;
    g_GekkoAdmitState.clear();
#else
    (void)frame;
    (void)captureState;
#endif
}

CORE_EXPORT AdmitCutStatus rmgk_gekko::admit_cut_status()
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
    switch (g_GekkoAdmitPhase)
    {
    case AdmitCutPhase::Requested:
    case AdmitCutPhase::Armed:
        return AdmitCutStatus::Armed;
    case AdmitCutPhase::Reached:
        return AdmitCutStatus::Reached;
    case AdmitCutPhase::Passed:
        return AdmitCutStatus::Passed;
    default:
        return AdmitCutStatus::None;
    }
#else
    return AdmitCutStatus::None;
#endif
}

CORE_EXPORT bool rmgk_gekko::take_admit_state(std::vector<unsigned char>& out)
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
    if (g_GekkoAdmitPhase != AdmitCutPhase::Reached || g_GekkoAdmitState.empty())
    {
        return false;
    }
    out = std::move(g_GekkoAdmitState);
    g_GekkoAdmitState.clear();
    return true;
#else
    (void)out;
    return false;
#endif
}

CORE_EXPORT void rmgk_gekko::release_admit_cut(const std::vector<LobbyRemotePeer>& remotes, int epoch,
    const LobbySeatLayout* layout)
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
    g_GekkoAdmitRemotes = remotes;
    g_GekkoAdmitEpoch = epoch;
    g_GekkoAdmitHasLayout = layout != nullptr;
    g_GekkoAdmitLayout = layout != nullptr ? *layout : LobbySeatLayout{};
    g_GekkoAdmitRelease = true;
#else
    (void)remotes;
    (void)epoch;
    (void)layout;
#endif
}

CORE_EXPORT void rmgk_gekko::cancel_admit_cut()
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
    if (g_GekkoAdmitPhase != AdmitCutPhase::None)
    {
        g_GekkoAdmitCancel = true;
    }
#endif
}

CORE_EXPORT bool rmgk_gekko::join_holding()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoJoinHolding.load(std::memory_order_relaxed);
#else
    return false;
#endif
}

CORE_EXPORT void rmgk_gekko::provide_join_state(std::vector<unsigned char> state)
{
#ifdef RMGK_HAVE_GEKKONET
    std::lock_guard<std::mutex> lock(g_GekkoAdmitMutex);
    g_GekkoJoinState = std::move(state);
    g_GekkoJoinStateReady = true;
#else
    (void)state;
#endif
}


CORE_EXPORT void rmgk_gekko::pace_before_present()
{
#ifdef RMGK_HAVE_GEKKONET
    if (!g_RollbackPresentPacerEnabled ||
        g_GekkoSession == nullptr ||
        !g_GekkoExecuting.load(std::memory_order_relaxed))
    {
        return;
    }
    g_LagMeter.pacerRan = true;

    /*
     * The core publishes the exact nominal VI rate once, right after the
     * first paced frame, so the first frame can still see an earlier
     * session's rate; the rate a later frame reads is kept. An explicit
     * environment override wins.
     */
    if (!g_RollbackPresentBaseHzOverridden && !g_RollbackPresentBaseHzRead)
    {
        const char* effectiveHzEnv =
            std::getenv(
                "RMGK_ROLLBACK_PRESENT_HZ_EFFECTIVE");

        if (effectiveHzEnv != nullptr &&
            effectiveHzEnv[0] != '\0')
        {
            char* end = nullptr;
            const double value =
                std::strtod(effectiveHzEnv, &end);

            if (end != effectiveHzEnv &&
                value >= 30.0 &&
                value <= 240.0)
            {
                g_RollbackPresentBaseHz = value;
                g_RollbackPresentBaseHzRead = g_RollbackPresentPacerInitialized;
            }
        }
    }

    const double scale =
        std::clamp(g_GekkoSpeedScale, 0.99, 1.01);

    const double periodUs =
        1000000.0 /
        (g_RollbackPresentBaseHz * scale);

    auto now = std::chrono::steady_clock::now();
    if (g_LagMeter.haveLastFrame)
    {
        // The visible frame's emulation, from its begin phase's end to here.
        g_LagMeter.visibleUs = std::chrono::duration_cast<std::chrono::microseconds>(now - g_LagMeter.lastFrame).count();
    }

    if (g_LobbyTiming.decisionStart != std::chrono::steady_clock::time_point{})
    {
        const auto work = now - g_LobbyTiming.decisionStart;
        g_LobbyTiming.recentWork[g_LobbyTiming.nextWork] = work;
        g_LobbyTiming.nextWork = (g_LobbyTiming.nextWork + 1) % g_LobbyTiming.recentWork.size();
        g_LobbyTiming.decisionStart = {};
        if (g_LobbyTiming.frameDepth >= 0)
        {
            const std::size_t bucket = static_cast<std::size_t>(std::min(g_LobbyTiming.frameDepth, 7));
            std::uint8_t& next = g_LobbyTiming.workByDepthNext[bucket];
            g_LobbyTiming.workByDepth[bucket][next] = work;
            next = static_cast<std::uint8_t>((next + 1) % g_LobbyTiming.workByDepth[bucket].size());
            std::uint8_t& count = g_LobbyTiming.workByDepthCount[bucket];
            count = static_cast<std::uint8_t>(std::min<int>(count + 1, static_cast<int>(g_LobbyTiming.workByDepth[bucket].size())));
            g_LobbyTiming.frameDepth = -1;
        }
    }

    step_present_lead();
    const auto period = rollback_period();
    const auto lead = present_lead(period);
    if (!g_RollbackPresentPacerInitialized)
    {
        g_RollbackPresentPacerInitialized = true;
        g_RollbackPresentLastSwapTime = now;
        // Anchor the first swap where it actually occurs. Its unshifted
        // frame boundary is one lead later, as it is on succeeding frames.
        g_RollbackPresentTargetTime = now + lead;
        if (lead.count() != 0)
            g_AfterPresentDeadline = g_RollbackPresentTargetTime;

        record_rollback_present_pacing(
            1,
            1,
            0,
            scale,
            periodUs,
            0,
            0,
            0,
            0,
            0);
        return;
    }

    auto frameDeadline = g_RollbackPresentTargetTime + period;
    const auto deadline = frameDeadline - lead;

    const long long intervalBeforeWaitUs =
        std::chrono::duration_cast<
            std::chrono::microseconds>(
                now -
                g_RollbackPresentLastSwapTime).count();

    long long waitRequestedUs = 0;
    long long waitActualUs = 0;
    long long lateUs = 0;
    int deadlineMiss = 0;

    if (now < deadline)
    {
        const auto remainingNs =
            std::chrono::duration_cast<
                std::chrono::nanoseconds>(
                    deadline - now).count();

        /*
         * Round upward so microsecond conversion never intentionally
         * shortens the requested deadline.
         */
        waitRequestedUs =
            (remainingNs + 999) / 1000;

        const auto waitBegin = g_RmgkPacingTraceEnabled
            ? std::chrono::steady_clock::now()
            : std::chrono::steady_clock::time_point{};
        const auto sleepBegin = now;

        rmgk::timing::PreciseWaitFor(
            std::chrono::microseconds{
                waitRequestedUs},
            std::chrono::microseconds{
                std::min<long long>(
                    waitRequestedUs,
                    100)});

        now = std::chrono::steady_clock::now();
        const long long pacerSleptUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                now - sleepBegin).count();
        g_LagMeter.pacerSleepUs += pacerSleptUs;
        g_FrameTime.total.sleepUs += pacerSleptUs;

        if (g_RmgkPacingTraceEnabled)
        {
            waitActualUs =
                std::chrono::duration_cast<
                    std::chrono::microseconds>(
                        now - waitBegin).count();
        }
    }
    else
    {
        deadlineMiss = 1;
        lateUs =
            std::chrono::duration_cast<
                std::chrono::microseconds>(
                    now - deadline).count();
    }

    const long long intervalAfterWaitUs =
        std::chrono::duration_cast<
            std::chrono::microseconds>(
                now -
                g_RollbackPresentLastSwapTime).count();

    pad_wait_presented(deadlineMiss != 0);

    /*
     * Advance from the scheduled deadline rather than the actual late wake.
     * Normal wait overshoot is therefore removed from the next wait instead
     * of being permanently added to every frame interval.
     *
     * A stall which leaves us at least one complete period behind is rebased
     * to the current time. This prevents a long pause from causing a burst of
     * immediate catch-up swaps while still preserving phase across ordinary
     * sub-frame scheduler jitter. Behind means behind the frame boundary, not
     * the lead-shifted picture deadline: counting from the deadline would
     * restart frames that run only 25.3 ms with an 8 ms lead (33.3 ms without),
     * and restarting a lead after now would throw another lead of game time away.
     *
     * A catch-up frame moved the boundary a period earlier. If the work didn't
     * fit, give that period back before judging a stall: a restart could lose
     * more time than the catch-up frame gained.
     */
    if (deadlineMiss == 0)
    {
        g_GekkoCatchUpOwed = 0;
    }
    for (; g_GekkoCatchUpOwed > 0 && now >= frameDeadline + period; g_GekkoCatchUpOwed--)
    {
        frameDeadline += period;
    }
    if (now >= frameDeadline + period)
    {
        g_RollbackPresentTargetTime = now;
    }
    else
    {
        g_RollbackPresentTargetTime = frameDeadline;
    }
    if (lead.count() != 0)
        g_AfterPresentDeadline = g_RollbackPresentTargetTime;

    g_RollbackPresentLastSwapTime = now;

    record_rollback_present_pacing(
        1,
        0,
        deadlineMiss,
        scale,
        periodUs,
        intervalBeforeWaitUs,
        waitRequestedUs,
        waitActualUs,
        lateUs,
        intervalAfterWaitUs);
#else
    return;
#endif
}

#ifdef RMGK_HAVE_GEKKONET
// One present's swap and the wait after it, into SwapBlock's current window.
static void swap_block_present(long long afterUs)
{
    using namespace std::chrono;
    SwapBlock& block = g_SwapBlock;
    const long long swapUs = block.lastSwapUs;
    block.lastSwapUs = -1;
    if (swapUs < 0 || !g_RollbackPresentPacerInitialized || g_GekkoSession == nullptr ||
        !g_GekkoExecuting.load(std::memory_order_relaxed))
        return;
    if (block.blocked)
        ++block.blockedFrames;
    block.swapUs[static_cast<std::size_t>(block.filled)] = static_cast<std::int32_t>(std::clamp<long long>(swapUs, 0, 1'000'000));
    block.afterUs[static_cast<std::size_t>(block.filled)] = static_cast<std::int32_t>(std::clamp<long long>(afterUs, 0, 1'000'000));
    if (++block.filled < SwapBlock::Window)
        return;
    block.filled = 0;

    auto swaps = block.swapUs;
    auto afters = block.afterUs;
    const auto middle = static_cast<std::ptrdiff_t>(SwapBlock::Window / 2);
    const auto ninetieth = static_cast<std::ptrdiff_t>(SwapBlock::Window * 9 / 10);
    std::nth_element(swaps.begin(), swaps.begin() + middle, swaps.end());
    const int swapMedianUs = swaps[static_cast<std::size_t>(middle)];
    std::nth_element(swaps.begin(), swaps.begin() + ninetieth, swaps.end());
    const int swapP90Us = swaps[static_cast<std::size_t>(ninetieth)];
    std::nth_element(afters.begin(), afters.begin() + middle, afters.end());
    const int afterMedianUs = afters[static_cast<std::size_t>(middle)];

    if (!block.blocked)
    {
        block.badWindows = swapMedianUs >= 3000 && afterMedianUs <= 1000 ? block.badWindows + 1 : 0;
        if (block.badWindows >= 2)
        {
            block.blocked = true;
            block.cleanWindows = 0;
            if (++block.entries > 1)
                block.cleanNeeded = std::min(block.cleanNeeded * 2, 80);
            block.since = steady_clock::now();
            std::ostringstream stream;
            stream << "swap_blocked start swap_median_us=" << swapMedianUs << " after_present_median_us=" << afterMedianUs
                   << " lead_ms=0 warning=the graphics driver holds each swap until the display is ready"
                   << " (vsync or a frame rate cap forced in the driver settings?): pictures can't be shown early,"
                   << " so the present lead is off while it lasts";
            write_gekko_stall_log(stream.str());
        }
    }
    else
    {
        block.cleanWindows = swapP90Us < 1000 ? block.cleanWindows + 1 : 0;
        if (block.cleanWindows >= block.cleanNeeded)
        {
            block.blocked = false;
            block.badWindows = 0;
            std::ostringstream stream;
            stream << "swap_blocked end after_s=" << duration_cast<seconds>(steady_clock::now() - block.since).count()
                   << " swap_p90_us=" << swapP90Us << " lead_ms=" << g_LobbyTiming.presentLead.count();
            write_gekko_stall_log(stream.str());
        }
    }
}
#endif

CORE_EXPORT void rmgk_gekko::pace_after_present()
{
#ifdef RMGK_HAVE_GEKKONET
    long long waited = 0;
    if (g_AfterPresentDeadline != std::chrono::steady_clock::time_point{} && fblock::wants_spare())
    {
        // Lockstep's frame-end work runs first; the wait follows it in
        // rollback_execute_end_frame, so the next controller read keeps its time.
        waited = std::max<long long>(0, std::chrono::duration_cast<std::chrono::microseconds>(
            g_AfterPresentDeadline - std::chrono::steady_clock::now()).count());
        fblock::g_SpareDeadline = g_AfterPresentDeadline;
        g_AfterPresentDeadline = {};
    }
    else if (g_AfterPresentDeadline != std::chrono::steady_clock::time_point{})
    {
        // The image has been submitted. Spend the rest of this frame's budget
        // here so the next official controller read stays on its original cadence.
        waited = wait_for_frame_phase(g_AfterPresentDeadline);
        g_AfterPresentDeadline = {};
        if (g_RmgkPacingTraceEnabled && g_RmgkPacingTraceActiveRow < g_RmgkPacingTraceRows.size())
            g_RmgkPacingTraceRows[g_RmgkPacingTraceActiveRow].afterPresentWaitUs = waited;
    }
    swap_block_present(waited);
#endif
}

CORE_EXPORT void rmgk_gekko::set_pictures_timed(bool timed)
{
#ifdef RMGK_HAVE_GEKKONET
    g_PicturesTimed = timed;
#endif
}

CORE_EXPORT void rmgk_gekko::trace_swap_duration(
    long long swapUs,
    long long makeCurrentUs,
    int path)
{
#ifdef RMGK_HAVE_GEKKONET
    // Always: SwapBlock judges the swaps even with the pacing trace off, and
    // the lag meter splits a local freeze with them.
    g_SwapBlock.lastSwapUs = swapUs;
    g_LagMeter.swapUs += swapUs;
    if (g_GekkoSession != nullptr)
        frametime_present(swapUs);
    if (!g_RmgkPacingTraceEnabled ||
        g_RmgkPacingTraceActiveRow ==
            kRmgkPacingTraceInvalidRow ||
        g_RmgkPacingTraceActiveRow >=
            g_RmgkPacingTraceRows.size())
    {
        return;
    }

    auto& row =
        g_RmgkPacingTraceRows[
            g_RmgkPacingTraceActiveRow];

    row.coreFrameSwap = CoreGetCurrentFrameCount();
    row.swapUs = swapUs;
    row.makeCurrentUs = makeCurrentUs;
    row.swapPath = path;
    if (row.sampleCompleteUs >= 0)
        row.sampleToSwapUs = rmgk_pacing_trace_now_us() - row.sampleCompleteUs - makeCurrentUs;

    if (g_RollbackPresentHookReturnValid)
    {
        const long long hookToSwapEndUs =
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() -
                g_RollbackPresentHookReturnTime).count();
        row.presentHookToSwapEndUs = hookToSwapEndUs;
        row.presentHookToSwapBeginUs =
            std::max<long long>(
                0,
                hookToSwapEndUs - swapUs - makeCurrentUs);
        g_RollbackPresentHookReturnValid = false;
    }
#else
    (void)swapUs;
    (void)makeCurrentUs;
    (void)path;
#endif
}

static void rollback_pace_before_present(void* userData)
{
    (void)userData;
    rmgk_gekko::pace_before_present();

    if (g_RmgkPacingTraceEnabled)
    {
        g_RollbackPresentHookReturnTime =
            std::chrono::steady_clock::now();
        g_RollbackPresentHookReturnValid = true;
    }
}

static void rollback_visible_frame_complete(
    void* userData,
    const m64p_rollback_run_frame_stats* stats)
{
    (void)userData;

    if (!g_RmgkPacingTraceEnabled || stats == nullptr ||
        g_RmgkPacingTraceActiveRow == kRmgkPacingTraceInvalidRow ||
        g_RmgkPacingTraceActiveRow >= g_RmgkPacingTraceRows.size())
    {
        return;
    }

    auto& row = g_RmgkPacingTraceRows[g_RmgkPacingTraceActiveRow];
    row.visibleTotalUs = static_cast<long long>(stats->total_us);
    row.visibleInterruptUs = static_cast<long long>(stats->interrupt_us);
    row.visibleInterruptMaxUs = static_cast<long long>(stats->interrupt_max_us);
    row.visibleInterruptMaxType = stats->interrupt_max_type;
    row.visibleViUs = static_cast<long long>(stats->interrupt_vi_us);
    row.visibleSiUs = static_cast<long long>(stats->interrupt_si_us);
    row.visiblePiUs = static_cast<long long>(stats->interrupt_pi_us);
    row.visibleAiUs = static_cast<long long>(stats->interrupt_ai_us);
    row.visibleSpUs = static_cast<long long>(stats->interrupt_sp_us);
    row.visibleDpUs = static_cast<long long>(stats->interrupt_dp_us);
    row.visibleRspDmaUs = static_cast<long long>(stats->interrupt_rsp_dma_us);
    row.visibleRspTaskUs = static_cast<long long>(stats->interrupt_rsp_task_us);
    row.visibleRspTaskCount = static_cast<long long>(stats->interrupt_rsp_task_count);
    row.visibleAiSetFrequencyUs = static_cast<long long>(stats->ai_set_frequency_us);
    row.visibleAiPushSamplesUs = static_cast<long long>(stats->ai_push_samples_us);
    row.visibleAiFifoPopUs = static_cast<long long>(stats->ai_fifo_pop_us);
    row.visibleDynarecRecompileCount = static_cast<long long>(stats->dynarec_recompile_count);
    row.visibleDynarecRecompileUs = static_cast<long long>(stats->dynarec_recompile_us);
    row.visibleDynarecInvalidateUs = static_cast<long long>(stats->dynarec_invalidate_us);
    row.visibleDynarecFullInvalidateCount = static_cast<long long>(stats->dynarec_full_invalidate_count);
    row.visibleDynarecRangeInvalidateCount = static_cast<long long>(stats->dynarec_range_invalidate_count);
    row.visibleDynarecBlockInvalidateCount = static_cast<long long>(stats->dynarec_block_invalidate_count);
    row.visibleDynarecVerifyDirtyCount = static_cast<long long>(stats->dynarec_verify_dirty_count);
    row.visibleDynarecVerifyDirtyUs = static_cast<long long>(stats->dynarec_verify_dirty_us);
    row.visibleDynarecGetAddrCount = static_cast<long long>(stats->dynarec_get_addr_count);
    row.visibleDynarecGetAddrHtCount = static_cast<long long>(stats->dynarec_get_addr_ht_count);
    row.visibleDynarecGetAddr32Count = static_cast<long long>(stats->dynarec_get_addr_32_count);
    row.visibleDynarecGetAddrUs = static_cast<long long>(stats->dynarec_get_addr_us);
    row.visibleDynarecDynamicLinkerCount = static_cast<long long>(stats->dynarec_dynamic_linker_count);
    row.visibleDynarecDynamicLinkerDsCount = static_cast<long long>(stats->dynarec_dynamic_linker_ds_count);
    row.visibleDynarecDynamicLinkerUs = static_cast<long long>(stats->dynarec_dynamic_linker_us);
    row.visibleCachedCodeFullInvalidateCount = static_cast<long long>(stats->cached_code_full_invalidate_count);
    row.visibleCachedCodeRangeInvalidateCount = static_cast<long long>(stats->cached_code_range_invalidate_count);
    row.visiblePifSyncCount = static_cast<long long>(stats->pif_sync_count);
    row.visiblePifSyncUs = static_cast<long long>(stats->pif_sync_us);
    row.visiblePifInputCallbackUs = static_cast<long long>(stats->pif_input_callback_us);
    row.visiblePifControllerReads = static_cast<long long>(stats->pif_controller_reads);
}

CORE_EXPORT bool rmgk_gekko::execute()
{
#ifndef RMGK_HAVE_GEKKONET
    return false;
#else
    // A late joiner runs without a session until its state arrives.
    if (g_GekkoSession == nullptr && g_GekkoJoinHoldPhase == JoinHoldPhase::None)
    {
        return false;
    }

    m64p_rollback_execute_callbacks callbacks = {};
    callbacks.begin_frame = rollback_execute_begin_frame;
    callbacks.end_frame = rollback_execute_end_frame;
    callbacks.pace_before_present = rollback_pace_before_present;
    callbacks.visible_frame_complete = rollback_visible_frame_complete;
    callbacks.pacing_trace_enabled =
        g_RmgkPacingTraceEnabled ? 1 : 0;
    rmgk::replay::OnRollbackSessionStart();
    g_GekkoExecuting.store(true, std::memory_order_relaxed);
    bool result = CoreRollbackExecute(callbacks);
    g_GekkoExecuting.store(false, std::memory_order_relaxed);
    rmgk_pacing_trace_flush();
    g_RollbackPresentPacerInitialized = false;
    return result;
#endif
}

CORE_EXPORT bool rmgk_gekko::is_executing()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoExecuting.load(std::memory_order_relaxed);
#else
    return false;
#endif
}

CORE_EXPORT bool rmgk_gekko::set_deterministic(bool enabled)
{
    return CoreRollbackSetDeterministic(enabled);
}

CORE_EXPORT bool rmgk_gekko::install_core_input_callback()
{
    return CoreRollbackSetInputPlayers(g_GekkoPlayers) &&
        CoreRollbackSetInputCallback(rmgk_gekko_core_input_callback);
}

CORE_EXPORT void rmgk_gekko::clear_core_input_callback()
{
    CoreRollbackSetInputCallback(nullptr);
}

CORE_EXPORT bool rmgk_gekko::synchronize_input(void* values, int size, int players)
{
#ifdef RMGK_HAVE_GEKKONET
    if (g_GekkoSession != nullptr)
    {
        const int expectedBytes = g_GekkoPlayers * g_GekkoInputSize;
        if (values == nullptr || size != g_GekkoInputSize || players < g_GekkoPlayers ||
            static_cast<int>(g_GekkoLatchedInput.size()) < expectedBytes)
        {
            write_gekko_log("pif_sync result=fail reason=shape");
            return false;
        }

        if (!g_GekkoHasLatchedInput)
        {
            write_gekko_log("pif_sync result=fail reason=no_latched_input");
            return false;
        }

        std::memset(values, 0, static_cast<size_t>(size) * static_cast<size_t>(players));
        std::memcpy(values, g_GekkoLatchedInput.data(), static_cast<size_t>(expectedBytes));

        // The core plugs ports in and unplugs them at this read, on every PC
        // and in every rerun of this frame alike. The replay's record below
        // keeps the inputs as they are, so it does the same there.
        if (g_GekkoUnplugsPorts)
        {
            CoreSetSessionPluggedPorts(CoreTakeNetplayPluggedPorts(static_cast<uint32_t*>(values), g_GekkoPlayers));
        }

        // Recording push happens here (not in latch_gekko_input) because this
        // callback only fires when the emulator actually issued a controller
        // read this frame — matching what playback consumes. Skipping the
        // push for frames the game didn't poll keeps the .krec consume/produce
        // cadences in lockstep and prevents the silent off-by-one drift that
        // would otherwise compound into a mid-session desync.
#ifdef RMGK_HAVE_P2P_TRANSPORT
        if (g_GekkoLatchedFrame >= 0 && !g_GekkoLatchedRunningAhead)
        {
            const int frame = g_GekkoLatchedFrame;
            g_GekkoFrameInputBuffer[frame] = g_GekkoLatchedInput;
            if (frame > g_GekkoMaxObservedFrame)
            {
                g_GekkoMaxObservedFrame = frame;
            }
            while (!g_GekkoFrameInputBuffer.empty())
            {
                auto it = g_GekkoFrameInputBuffer.begin();
                if (g_GekkoMaxObservedFrame - it->first <= kGekkoRecordingRollbackHorizon)
                {
                    break;
                }
                commit_oldest_recorded_frame();
            }
        }
#endif
        return true;
    }
#endif
    (void)values;
    (void)size;
    (void)players;
    return true;
}

CORE_EXPORT void rmgk_gekko::request_keyframe()
{
    // Just arm the request; the emulation thread snapshots at its next save and
    // commits once confirmed (see save_gekko_state + the recording flush).
    g_GekkoKeyframeRequested.store(true, std::memory_order_relaxed);
}

CORE_EXPORT bool rmgk_gekko::take_keyframe(std::vector<unsigned char>& out, int& frame)
{
    std::lock_guard<std::mutex> lock(g_GekkoKeyframeReadyMutex);
    if (!g_GekkoKeyframeReady)
    {
        return false;
    }
    out = std::move(g_GekkoKeyframeReadyBuf);
    g_GekkoKeyframeReadyBuf.clear();
    frame = g_GekkoKeyframeReadyFrame;
    g_GekkoKeyframeReady = false;
    return true;
}

CORE_EXPORT bool rmgk_gekko::request_user_save(std::vector<unsigned char>& buffer, UserSaveTaken taken)
{
#ifdef RMGK_HAVE_GEKKONET
    // Under the lock close_session flushes requests with, after its reset: a
    // request either finds no match or is flushed back by it.
    std::lock_guard<std::mutex> lock(g_UserSaveMutex);
    if (taken == nullptr || buffer.empty() || !is_netplay_session_active() ||
        g_UserSaveRequested.load(std::memory_order_relaxed))
    {
        return false;
    }
    g_UserSaveIncoming.swap(buffer);
    g_UserSaveIncomingTaken = taken;
    g_UserSaveRequested.store(true, std::memory_order_release);
    return true;
#else
    (void)buffer;
    (void)taken;
    return false;
#endif
}

CORE_EXPORT void rmgk_gekko::return_keyframe_buffer(std::vector<unsigned char>& buffer)
{
    std::lock_guard<std::mutex> lock(g_GekkoKeyframeReadyMutex);
    // Kept as room for the next keyframe, never in place of one that waits.
    if (!g_GekkoKeyframeReady && buffer.capacity() > g_GekkoKeyframeReadyBuf.capacity())
    {
        g_GekkoKeyframeReadyBuf.swap(buffer);
    }
}


CORE_EXPORT uint64_t rmgk_gekko::hash_bytes(const unsigned char* data, size_t len)
{
    uint64_t h = 1469598103934665603ull; // FNV-1a 64-bit offset basis
    if (data != nullptr)
    {
        for (size_t i = 0; i < len; i++)
        {
            h ^= static_cast<uint64_t>(data[i]);
            h *= 1099511628211ull; // FNV-1a 64-bit prime
        }
    }
    return h;
}

CORE_EXPORT void rmgk_gekko::write_spectate_probe(const std::string& message)
{
    std::lock_guard<std::mutex> lock(g_GekkoLogMutex);
    get_gekko_log_path(); // side effect: ensures g_GekkoLogPrefix / g_GekkoLogDirectory are set
    const std::string filename = g_GekkoLogPrefix + "_spectate.log";
    const std::filesystem::path path = g_GekkoLogDirectory.empty()
        ? std::filesystem::path(filename)
        : g_GekkoLogDirectory / filename;
    std::ofstream file(path, std::ios::out | std::ios::app);
    file << message << "\n";
}

CORE_EXPORT void rmgk_gekko::set_debug_hooks(InputProvider inputProvider, FrameCallback beginFrame, FrameCallback endFrame, void* userData)
{
#ifdef RMGK_HAVE_GEKKONET
    g_GekkoDebugInputProvider = inputProvider;
    g_GekkoDebugBeginFrame = beginFrame;
    g_GekkoDebugEndFrame = endFrame;
    g_GekkoDebugUserData = userData;
#else
    (void)inputProvider;
    (void)beginFrame;
    (void)endFrame;
    (void)userData;
#endif
}

CORE_EXPORT void rmgk_gekko::set_debug_frame_output(int flags)
{
#ifdef RMGK_HAVE_GEKKONET
    g_GekkoDebugFrameOutput = flags;
#else
    (void)flags;
#endif
}

CORE_EXPORT bool rmgk_gekko::debug_run_frame_with_inputs(const uint32_t* inputs, int players, int flags)
{
#ifdef RMGK_HAVE_GEKKONET
    if (inputs == nullptr || g_GekkoSession == nullptr || players < g_GekkoPlayers ||
        g_GekkoInputSize != static_cast<int>(sizeof(uint32_t)))
    {
        write_gekko_log("debug_run_frame_with_inputs result=fail reason=shape");
        return false;
    }

    const int expectedBytes = g_GekkoPlayers * g_GekkoInputSize;
    if (static_cast<int>(g_GekkoLatchedInput.size()) != expectedBytes)
    {
        g_GekkoLatchedInput.resize(static_cast<size_t>(expectedBytes));
    }

    std::memset(g_GekkoLatchedInput.data(), 0, static_cast<size_t>(expectedBytes));
    for (int player = 0; player < g_GekkoPlayers; player++)
    {
        std::memcpy(g_GekkoLatchedInput.data() + (player * g_GekkoInputSize),
            &inputs[player], sizeof(uint32_t));
    }
    g_GekkoHasLatchedInput = true;

    const auto runFrameBeginTime = g_GekkoLogEnabled
        ? std::chrono::steady_clock::now()
        : std::chrono::steady_clock::time_point{};
    const bool result = CoreRollbackRunFrame(flags);
    g_GekkoLastRunFrameUs = g_GekkoLogEnabled
        ? std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - runFrameBeginTime).count()
        : 0;
    g_GekkoHasLatchedInput = false;

    if (g_GekkoLogEnabled)
    {
        CoreRollbackRunFrameStats runFrameStats;
        const bool hasRunFrameStats = CoreRollbackGetRunFrameStats(runFrameStats);
        std::ostringstream stream;
        stream << "debug_run_frame_with_inputs result=" << (result ? "ok" : "fail")
               << " elapsed_us=" << g_GekkoLastRunFrameUs
               << " flags=" << flags;
        if (hasRunFrameStats)
        {
            stream << " core_total_us=" << runFrameStats.totalUs
                   << " r4300_us=" << runFrameStats.r4300Us
                   << " vi_us=" << runFrameStats.viUs
                   << " new_frame_us=" << runFrameStats.newFrameUs
                   << " cheats_us=" << runFrameStats.cheatsUs
                   << " pacing_us=" << runFrameStats.pacingUs
                   << " input_us=" << runFrameStats.inputUs
                   << " pause_us=" << runFrameStats.pauseUs
                   << " netplay_us=" << runFrameStats.netplayUs
                   << " dynarec_recompiles=" << runFrameStats.dynarecRecompileCount
                   << " dynarec_recompile_us=" << runFrameStats.dynarecRecompileUs
                   << " dynarec_invalidate_us=" << runFrameStats.dynarecInvalidateUs
                   << " dynarec_full_invalidates=" << runFrameStats.dynarecFullInvalidateCount
                   << " dynarec_range_invalidates=" << runFrameStats.dynarecRangeInvalidateCount
                   << " dynarec_block_invalidates=" << runFrameStats.dynarecBlockInvalidateCount
                   << " dynarec_verify_dirty_count=" << runFrameStats.dynarecVerifyDirtyCount
                   << " dynarec_verify_dirty_us=" << runFrameStats.dynarecVerifyDirtyUs
                   << " dynarec_get_addr_count=" << runFrameStats.dynarecGetAddrCount
                   << " dynarec_get_addr_us=" << runFrameStats.dynarecGetAddrUs
                   << " dynarec_get_addr_ht_count=" << runFrameStats.dynarecGetAddrHtCount
                   << " dynarec_get_addr_32_count=" << runFrameStats.dynarecGetAddr32Count
                   << " dynarec_dynamic_linker_count=" << runFrameStats.dynarecDynamicLinkerCount
                   << " dynarec_dynamic_linker_us=" << runFrameStats.dynarecDynamicLinkerUs
                   << " dynarec_dynamic_linker_ds_count=" << runFrameStats.dynarecDynamicLinkerDsCount
                   << " dynarec_dynamic_linker_ds_us=" << runFrameStats.dynarecDynamicLinkerDsUs
                   << " cached_code_full_invalidates=" << runFrameStats.cachedCodeFullInvalidateCount
                   << " cached_code_range_invalidates=" << runFrameStats.cachedCodeRangeInvalidateCount
                   << " emumode=" << runFrameStats.emumode
                   << " cp0_count_before=" << runFrameStats.cp0CountBefore
                   << " cp0_count_after=" << runFrameStats.cp0CountAfter
                   << " cp0_count_delta=" << (runFrameStats.cp0CountAfter - runFrameStats.cp0CountBefore)
                   << " pc_before=0x" << std::hex << runFrameStats.pcBefore
                   << " pc_after=0x" << runFrameStats.pcAfter << std::dec
                   << " current_frame_before=" << runFrameStats.currentFrameBefore
                   << " current_frame_after=" << runFrameStats.currentFrameAfter
                   << " output_flags=" << runFrameStats.outputFlags;
        }
        for (int player = 0; player < g_GekkoPlayers; player++)
        {
            stream << " p" << (player + 1) << "=" << hex_input(inputs[player]);
        }
        write_gekko_log(stream.str());
    }
    return result;
#else
    (void)inputs;
    (void)players;
    (void)flags;
    return false;
#endif
}

CORE_EXPORT bool rmgk_gekko::toggle_client_input_replay()
{
#ifdef RMGK_HAVE_GEKKONET
    if (g_GekkoSession == nullptr || g_GekkoLocalPlayer <= 1)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_GekkoClientReplayMutex);
    if (g_GekkoClientReplayMode == ClientInputReplayMode::Off)
    {
        g_GekkoClientReplayInputs.clear();
        g_GekkoClientReplayInputs.reserve(kGekkoClientReplayFrames);
        g_GekkoClientReplayIndex = 0;
        g_GekkoClientReplayMode = ClientInputReplayMode::Recording;
        write_gekko_log("client_input_replay mode=recording target_frames=600");
        return true;
    }

    g_GekkoClientReplayMode = ClientInputReplayMode::Off;
    g_GekkoClientReplayInputs.clear();
    g_GekkoClientReplayIndex = 0;
    write_gekko_log("client_input_replay mode=off");
    return true;
#else
    return false;
#endif
}

CORE_EXPORT int rmgk_gekko::get_local_player()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoLocalPlayer;
#else
    return 0;
#endif
}

CORE_EXPORT int rmgk_gekko::get_num_players()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoPlayers;
#else
    return 0;
#endif
}

CORE_EXPORT int rmgk_gekko::get_local_delay()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoSessionLocalDelay;
#else
    return 0;
#endif
}

CORE_EXPORT int rmgk_gekko::get_prediction_window()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoSessionPredictionWindow;
#else
    return 0;
#endif
}

CORE_EXPORT bool rmgk_gekko::is_rolling_back()
{
#ifdef RMGK_HAVE_GEKKONET
    return g_GekkoLatchedRunningAhead;
#else
    return false;
#endif
}

CORE_EXPORT float rmgk_gekko::get_frames_ahead()
{
#ifdef RMGK_HAVE_GEKKONET
    if (g_GekkoSession == nullptr)
        return 0.0f;
    return static_cast<float>(gekko_frames_ahead(g_GekkoSession));
#else
    return 0.0f;
#endif
}

CORE_EXPORT int rmgk_gekko::get_transport_ping()
{
#ifdef RMGK_HAVE_P2P_TRANSPORT
    return p2p_get_last_ping();
#else
    return 0;
#endif
}

CORE_EXPORT bool rmgk_gekko::get_network_stats(float& avgPing, float& jitter)
{
#ifdef RMGK_HAVE_GEKKONET
    if (g_GekkoSession == nullptr || g_GekkoRemoteHandle < 0)
        return false;
    GekkoNetworkStats stats = {};
    gekko_network_stats(g_GekkoSession, g_GekkoRemoteHandle, &stats);
    avgPing = stats.avg_ping;
    jitter  = stats.jitter;
    return true;
#else
    (void)avgPing; (void)jitter;
    return false;
#endif
}
