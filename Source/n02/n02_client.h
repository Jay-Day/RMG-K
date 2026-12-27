/*
 * n02 - Open Kaillera Client
 * Public API header for static library integration
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <filesystem>
#include <string>

// Forward declaration - internal struct defined in kailleraclient.h
struct kailleraInfos;

namespace n02 {

// Initialize n02 subsystem (sockets, settings, modules)
// Returns 0 on success
int init();

// Shutdown n02 subsystem
void shutdown();

// Get version string
void getVersion(char *version);

// Set emulator callback info (app name, game list, callbacks)
void setInfos(kailleraInfos *infos);

// Main server dialog / state machine entry point (blocking)
// parent: unused in Qt mode, kept for API compatibility
void selectServerDialog(void* parent);

// Per-frame input synchronization
// values: input buffer (modified in place with synced data from all players)
// size: size of local input in bytes
// capacity: size of the values buffer in bytes
// Returns: number of bytes of synced data, 0 during delay frames, -1 on error
// (including synced data that doesn't fit in capacity)
int modifyPlayValues(void *values, int size, int capacity);

// Append synchronized inputs (0x12 marker + size + bytes) to the active replay
// capture. The GekkoNet rollback path calls this outside n02's frame loop.
// No-op unless local saving or live streaming was enabled at recordingOpen().
void recordingWriteInputs(const void* values, int size);

// Number of input records captured in the most recent session. Thread-safe;
// used to stamp the live edge so spectators can fast-forward to it.
int recordingFrameCount();

// Queue chat for the active replay capture. Safe from any thread; the chat is
// written before the next input frame, to the stream and/or local file.
// No-op without an active capture. nick/msg are length-bounded.
void recordingQueueChat(const char* nick, const char* msg);

// Sets a player's name for the next capture, cut at a character boundary to fit
// the replay header. index is 0-based.
void recordingSetPlayerName(int index, const char* utf8Name);

// Queue a port change for the active replay capture: `name` took controller
// `slot` (1-based), or left it when `joined` is false. Safe from any thread;
// written before the next input frame, to the stream and the local file, as
// a 0x14 record. A leave is the drop record players already understand. A
// join sets KREC_PORT_JOINED in the player number, which older readers skip.
// No-op without an active capture.
constexpr int KREC_PORT_JOINED = 0x100;
void recordingQueuePortChange(int slot, const char* name, bool joined);

// Emulation thread: after the next input frame, write every port whose
// player differs from the header's. A live replay viewer who starts from a
// keyframe only gets the stream from that frame on, so it learns the current
// ports from these. Call it when a keyframe is confirmed.
void recordingRepeatPortChanges();

// Begin replay capture for the GekkoNet rollback lobby, closing any previous
// capture first. Writes a KRC1 header if local saving or streaming is enabled.
// n02_kaillera_recording_enabled controls local saving independently of the
// stream sink. Populate recording_player_names first. localPlayer is 1-based.
//
// fromJoinState is for a late joiner: their replay starts at the frame they
// join, from the game state the host sends them, so nothing is written until
// that state has loaded (recordingSetJoinState, recordingJoinStateLoaded).
// Chat and port changes queue meanwhile. A join that ends before the state
// loads leaves no file. Such a capture is a local file only, never the live
// stream (which starts with the match), so nothing is captured with local
// saving off.
void recordingOpen(const char* appName, const char* gameName, int localPlayer, int numPlayers,
                   bool fromJoinState = false);

// Flush and end replay capture, closing the local file if one was opened.
void recordingClose();

// The save data the next lobby capture's match starts from (RMG-Core's
// serialized form), or empty for a blank save. recordingOpen() writes it
// right after the header as a 0x16 record, in the local file only: a live
// replay viewer gets the save from the match's manifest instead. Readers
// before save data stop at that record, which beats replaying the match
// from a blank save and drifting.
constexpr unsigned char KREC_SAVE_DATA_RECORD = 0x16;
void recordingSetSaveData(const std::string& saveData);

// The game options the next lobby capture's match is played with (RMG-Core's
// serialized "RMGKGOP2" section: option ids, not patches), or empty for
// none. recordingOpen() writes them as a 0x17 record (u32 length + section)
// after the header and any 0x16 record, in the local file only: a live
// replay viewer gets them from the match's manifest. Readers before game options stop at that record, which
// beats replaying the match on the unpatched game.
constexpr unsigned char KREC_GAME_OPTIONS_RECORD = 0x17;
void recordingSetGameOptions(const std::string& gameOptions);

// The ROM settings the next lobby capture's match runs on, its host's or the
// ROM database's (RMG-Core's serialized "RMGKROM1" section), or empty when
// they aren't known. recordingOpen() writes them as a 0x18 record (u32 length
// + section) after the header and any 0x16 and 0x17 records, in the local
// file only: a live replay viewer gets them from the match's manifest.
// Readers before ROM settings stop at that record. Files from before the
// database's were written have a record only for a host's own settings.
//
// A lobby capture also sets KREC_HEADER_FLAG_ROM_SETTINGS in the header's
// flags byte, the last byte of the appName field, which was always 0 before.
// It says the file follows this rule, so no record means the database's
// settings; without the flag the file doesn't say what the match ran on.
constexpr unsigned char KREC_ROM_SETTINGS_RECORD = 0x18;
constexpr int KREC_HEADER_FLAGS_OFFSET = 131;
constexpr unsigned char KREC_HEADER_FLAG_ROM_SETTINGS = 0x01;
void recordingSetRomSettings(const std::string& romSettings);

// The game fixes the next lobby capture's match is played with (RMG-Core's
// serialized "RMGKFIX1" section), or empty for none. recordingOpen() writes
// them as a 0x19 record (u32 length + section) after the header and any
// 0x16, 0x17 and 0x18 records, in the local file only: a live replay viewer
// gets them from the match's manifest. Readers before game fixes stop at that
// record; a match without fixes gets none, so it reads as it always did.
constexpr unsigned char KREC_GAME_FIXES_RECORD = 0x19;
void recordingSetGameFixes(const std::string& gameFixes);

// The host's cheats the next lobby capture's match is played with (RMG-Core's
// serialized "RMGKCHT1" section), or empty for none. recordingOpen() writes
// them as a 0x1C record (u32 length + section) after the header and any 0x16
// to 0x1A records, in the local file only: a live replay viewer gets them
// from the match's manifest. Readers before cheats stop at that record; a
// match without cheats gets none, so it reads as it always did.
//
// A lobby capture also sets KREC_HEADER_FLAG_CHEATS in the header's flags
// byte: with it, no record means the match had no cheats; without it, the
// file doesn't say.
constexpr unsigned char KREC_CHEATS_RECORD = 0x1C;
constexpr unsigned char KREC_HEADER_FLAG_CHEATS = 0x04;
void recordingSetCheats(const std::string& cheats);

// A late joiner's replay starts at the frame they joined, from the game state
// they joined from: a full state (CoreRollbackSaveFullStateInto) taken at the
// start of that frame. The local file carries it as a 0x1B record (u32
// length, then the payload: the state's size as a little-endian u32 and the
// state as a zlib stream), the last record before the inputs, after any
// 0x16 to 0x1A and 0x1C records. Its first input record is the first input
// after the state. Only a late joiner's file has one; the live stream never
// does (a viewer starts from a keyframe). Readers before it stop at that
// record, which beats replaying the inputs from boot.
constexpr unsigned char KREC_JOIN_STATE_RECORD = 0x1B;
// The largest state a replay may restore, the lobby's limit for keyframes,
// and the largest zlib stream that holds one (zlib's worst case is a little
// over the input).
constexpr uint32_t KREC_JOIN_STATE_MAX_BYTES = 24u * 1024 * 1024;
constexpr uint32_t KREC_JOIN_STATE_MAX_ZLIB_BYTES = KREC_JOIN_STATE_MAX_BYTES + 64u * 1024;

// The state's size in a 0x1B record's payload; its zlib stream is the rest,
// from byte 4. False when the payload isn't one within the limits above.
inline bool krecJoinStateSize(const std::string& payload, uint32_t& stateSize)
{
    stateSize = 0;
    if (payload.size() <= 4 || payload.size() - 4 > KREC_JOIN_STATE_MAX_ZLIB_BYTES)
        return false;
    const unsigned char* bytes = reinterpret_cast<const unsigned char*>(payload.data());
    stateSize = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) | (uint32_t(bytes[2]) << 16) |
                (uint32_t(bytes[3]) << 24);
    return stateSize > 0 && stateSize <= KREC_JOIN_STATE_MAX_BYTES;
}

// UI thread: the state a late joiner's capture (recordingOpen with
// fromJoinState) starts from, as the zlib stream it came in and the size it
// inflates to. Call it before the state is handed to the game. No-op without
// such a capture waiting.
void recordingSetJoinState(const void* zlibStream, size_t size, uint32_t stateSize);

// Emulation thread: the late joiner's game has loaded that state. Writes the
// waiting capture's header, its 0x16-0x1C records, and starts it; the next
// input recorded is the first after the state. Drops the capture when no state
// was set. No-op without a capture waiting.
void recordingJoinStateLoaded();

// Register a sink for replay bytes (header + every flushed record), independent
// of local file saving. Pass nullptr to clear. Set/clear only while emulation
// is stopped; the sink is invoked on the emulation thread during play.
void setRecordingStreamSink(std::function<void(const void*, int)> sink);

// Whether the next lobby capture's match emulates the same controllers on
// every PC (RMG-Core's CoreNetplayControllers) rather than each PC's input
// plugin's, and when any of its ports has a pak, those controllers
// (serialized, 8 bytes; empty when none has). With them, recordingOpen() sets
// KREC_HEADER_FLAG_CONTROLLERS in the header's flags byte, and writes the
// controllers as a 0x1A record (u32 length + section) after the header and
// the other records that go there (0x16 to 0x19, in that order), in the
// local file only: a live replay viewer gets them from the match's manifest.
// Readers before the record stop at it, which beats replaying a match with
// paks without them; a match without paks gets the flag alone, so they read
// it as they always did.
constexpr unsigned char KREC_CONTROLLERS_RECORD = 0x1A;
constexpr unsigned char KREC_HEADER_FLAG_CONTROLLERS = 0x02;
void recordingSetControllers(bool sessionControllers, const std::string& controllers);

// The same for the match report's copy of the replay. It gets everything the
// local file gets except chat, whether or not there is a local file.
void setRecordingReportSink(std::function<void(const void*, int)> sink);

// A direct connection's capture for the report. Local saving, if it is on, has
// already opened its own; this adds the report's header or starts a capture
// that writes nowhere else. No-op without a report sink.
void recordingOpenReport(const char* appName, const char* gameName, int localPlayer, int numPlayers);

// Ends the report's copy. A local file stays open.
void recordingCloseReport();

// Send chat message to other players
void chatSend(char *text);

// End current game session
void endGame();

// Get the current frame delay (for Kaillera server mode)
int getFrameDelay();

// Get the current Kaillera user ID (server mode)
unsigned short getUserId();

// Get the current active mode index (0=P2P, 1=Server, 2=Playback)
int getActiveMode();

// Activate a specific mode
// mode: 0=P2P, 1=Server, 2=Playback
// Returns true if mode changed
bool activateMode(int mode);

// Set the records directory path used for .krec writes
void setRecordsDirectory(const std::string& recordsDirectory);

// How the local replay file is written. append and close only queue the work;
// flush returns once everything queued for path is in the file. Set once, before any
// capture; without it no replay is saved.
struct RecordingFileWriter {
    void (*append)(const std::filesystem::path& path, std::string bytes) = nullptr;
    void (*close)(const std::filesystem::path& path) = nullptr;
    void (*flush)(const std::filesystem::path& path) = nullptr;
};
void setRecordingFileWriter(const RecordingFileWriter& writer);

// Check if a game is currently in the "running" state (KSSDFA state 2)
bool isGameRunning();

// Get the last measured P2P transport-layer ping in milliseconds (0 if unavailable)
int getLastP2PPing();

// Get KSSDFA state (0=polling, 1=game callback pending, 2=game running, 3=shutdown)
int getState();

// Set KSSDFA input to trigger state transition
void setStateInput(int input);

// Reset the n02 state machine to lobby/polling state without emitting game lifecycle callbacks.
void resetStateMachine();

// Process one step of the state machine (non-blocking)
// Returns true if state machine is still active (state != 3)
bool processStateMachineStep();

// UI Callback interface - set by Qt UI layer
struct UICallbacks {
    // P2P callbacks
    std::function<void(char* nick, char* msg)> p2pChatCallback;
    std::function<void(char* game, int playerno, int maxplayers)> p2pGameCallback;
    std::function<void()> p2pEndGameCallback;
    std::function<void(char* nick, int playerno)> p2pClientDroppedCallback;
    std::function<void(char* msg)> p2pDebugCallback;
    std::function<void(char* game)> p2pHostedGameCallback;
    std::function<void(int ping)> p2pPingCallback;
    std::function<void()> p2pPeerLeftCallback;
    std::function<void()> p2pPeerJoinedCallback;
    std::function<void(char* name, char* app)> p2pPeerInfoCallback;
    std::function<int()> p2pGetSelectedDelayCallback;
    std::function<void(char* cmd, int len, void* sadr)> p2pSsrvPacketRecvCallback;
    std::function<void(char* host)> p2pFodippCallback;

    // Kaillera callbacks
    std::function<void(char* name, int ping, int status, unsigned short id, char conn)> kailleraUserAddCallback;
    std::function<void(char* gname, unsigned int id, char* emulator, char* owner, char* users, char status)> kailleraGameAddCallback;
    std::function<void(char* name, char* msg)> kailleraChatCallback;
    std::function<void(char* name, char* msg)> kailleraGameChatCallback;
    std::function<void(char* name, char* msg)> kailleraMotdCallback;
    std::function<void(char* name, int ping, unsigned short id, char conn)> kailleraUserJoinCallback;
    std::function<void(char* name, char* quitmsg, unsigned short id)> kailleraUserLeaveCallback;
    std::function<void(char* gname, unsigned int id, char* emulator, char* owner)> kailleraGameCreateCallback;
    std::function<void(unsigned int id)> kailleraGameCloseCallback;
    std::function<void(unsigned int id, char status, int players, int maxplayers)> kailleraGameStatusChangeCallback;
    std::function<void()> kailleraUserGameCreateCallback;
    std::function<void()> kailleraUserGameJoinedCallback;
    std::function<void()> kailleraUserGameClosedCallback;
    std::function<void(char* name, int ping, unsigned short id, char conn)> kailleraPlayerAddCallback;
    std::function<void(char* username, int ping, unsigned short uid, char connset)> kailleraPlayerJoinedCallback;
    std::function<void(char* user, unsigned short id)> kailleraPlayerLeftCallback;
    std::function<void()> kailleraUserKickedCallback;
    std::function<void(char* lsmsg)> kailleraLoginStatCallback;
    std::function<void(char* user, int gdpl)> kailleraPlayerDroppedCallback;
    std::function<void(char* game, char player, char players)> kailleraGameStartCallback;
    std::function<void(int tx)> kailleraGameNetsyncWaitCallback;
    std::function<void()> kailleraEndGameCallback;
    std::function<void(char* msg)> kailleraDebugCallback;
    std::function<void(char* msg)> kailleraErrorCallback;
    std::function<void()> recordingFileClosedCallback;
};

// Register UI callbacks (called by Qt UI layer)
void setUICallbacks(const UICallbacks& callbacks);

// Get current UI callbacks
UICallbacks& getUICallbacks();

// Load and play a .krec recording file
// Returns true on success
bool playbackLoad(const char* filename);

// Live spectate: play a .krec that is still being received over the network.
// playbackBeginStream() arms an empty growing buffer; playbackAppendBytes()
// feeds krec bytes as they arrive (the game auto-starts once the header is in);
// playbackStopStream() ends it. playbackAppendBytes() returns false when the
// stream is too large or malformed to keep playing. Playback starts once this
// many input frames are buffered and, if starved, stalls until the same
// cushion has been rebuilt.
constexpr int LIVE_REPLAY_BUFFER_FRAMES = 120; // approximately 2 seconds at 60 Hz
bool playbackBeginStream();
bool playbackAppendBytes(const void* data, int len);
void playbackStopStream();

// Emulation thread, between frames: a port swap moved the controller paks of
// the match (RMG-Core's CoreSetSessionPakMap: 2 bits per port, the port its
// pak began in). Written to the stream and the local file ahead of the next
// input, as a 0x14 record with an empty name and KREC_PAK_MAP | map for its
// player number: readers and lobby servers that don't know it skip it like
// any port they don't have. It holds every port, so reading it twice is
// harmless. recordingRepeatPortChanges() repeats it too.
//
// Games don't read the controllers on every frame, and frames without a read
// aren't in a replay. framesSinceInput is how many of those ran between the
// last input and the swap (bits 8-15, KREC_PAK_MAP_MAX_WAIT at most), so a
// replay moves the paks at the match's own frame and not at the first of them.
constexpr int KREC_PAK_MAP = 0x10000;
constexpr int KREC_PAK_MAP_START = 0xE4; // every pak where it began
constexpr int KREC_PAK_MAP_MAX_WAIT = 0xFF;
void recordingWritePakMap(int map, int framesSinceInput);

// Emulation thread, once at the end of every replayed frame: the pak map the
// next frame starts with, or -1 to leave the paks as they are: nothing is
// playing, a swap's own frame hasn't come yet, or a live stream or a late
// joiner's replay hasn't had a record (the state it started from has the map).
// A live stream that ran dry waits here for its next input, which a swap's
// record comes ahead of.
int playbackPakMapAtFrameEnd();

// The pak map at the input just read, or -1 as above.
int playbackPakMapAtInput();

// Check if playback is currently active
bool isPlaybackActive();

// Seek playback to a specific frame index (0-based). Only safe while paused.
bool playbackSeekToFrame(int frameIdx);

// Get the current playback frame index
int playbackGetCurrentFrame();

// Get the total number of frames in the loaded recording
int playbackGetTotalFrames();

// Live-stream buffering state and the number of complete, unplayed input frames.
bool playbackIsBuffering();
int playbackGetBufferedFrames();

// True once a streamed recording's header has been parsed — at which point the
// game name, player count, and player names (in the recording_player_names
// global) are available. Lets a live spectator know when it can label the OSD
// ports from the krec header.
bool playbackHeaderReady();

// Player count from the parsed playback header (0 until playbackHeaderReady()).
int playbackNumPlayers();

// The save data a loaded .krec's match started from (its 0x16 record), empty
// when it started blank. Valid from playbackLoad() until playback ends.
std::string playbackSaveData();

// The game options a loaded .krec's match was played with (its 0x17
// record), empty when it had none. Valid from playbackLoad() until playback ends.
std::string playbackGameOptions();

// Whether a loaded .krec says which ROM settings its match ran on (its
// header's KREC_HEADER_FLAG_ROM_SETTINGS), and then the host's settings (its
// 0x18 record), empty for the ROM database's. Both are false/empty for a
// stream, whose viewer gets them from the match's manifest.
bool playbackKnowsRomSettings();
std::string playbackRomSettings();

// The game fixes a loaded .krec's match was played with (its 0x19 record),
// empty when it had none. Empty for a stream too.
std::string playbackGameFixes();

// The host's cheats a loaded .krec's match was played with (its 0x1C record),
// empty when it had none. Empty for a stream too.
std::string playbackCheats();

// A late joiner's replay: the payload of its 0x1B record (see
// KREC_JOIN_STATE_RECORD), the state its playback starts from. Empty for any
// other file and for a stream. Valid from playbackLoad() until playback ends.
std::string playbackJoinState();

// True while the playback is a live stream rather than a file.
bool playbackIsStream();

// Whether a loaded .krec's match emulated the same controllers on every PC
// (its header's KREC_HEADER_FLAG_CONTROLLERS, or a 0x1A record), and then
// those controllers (its 0x1A record), empty when no port had a pak. Both are
// false/empty for a stream, whose viewer gets them from the match's manifest.
bool playbackKnowsControllers();
std::string playbackControllers();

// Called on the playback's thread with the slot-ordered player names whenever
// a port change record (see recordingQueuePortChange) or a seek changes them.
// The names are also copied into recording_player_names.
void setPlaybackPortNamesCallback(std::function<void(const char (*names)[32])> callback);

} // namespace n02

// Global recording flag — set by Qt UI, read by recording stub
extern bool n02_kaillera_recording_enabled;
