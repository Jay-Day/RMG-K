/*
 * n02 - Open Kaillera Client
 * Main client implementation
 * Refactored from kailleraclient.cpp:
 * - Removed DllMain, __declspec(dllexport), __stdcall
 * - Moved to n02 namespace
 * - Replaced __try/__except SEH with try/catch
 * - Replaced Win32 file I/O (CreateFile/WriteFile) with std::fstream
 * - Replaced PeekMessage/DispatchMessage with callback hook
 * - Stubbed out GUI function pointers (Qt UI in Phase 5)
 */

#include "kailleraclient.h"
#include "n02_client.h"

#include <algorithm>
#include <ctime>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdlib>
#include <climits>
#include <cstdint>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <fstream>
#include <filesystem>
#include <system_error>
#include <vector>
#include <utility>

#include "common/nThread.h"
#include "common/k_socket.h"
#include "common/nSettings.h"

#include "errr.h"

// Forward declarations for core protocol functions
// P2P mode
extern int p2p_modify_play_values(void *values, int size);
extern void p2p_send_chat(char * xxx);
extern void p2p_EndGame();

// Kaillera mode
extern int kaillera_modify_play_values(void * values, int size);
extern void kaillera_game_chat_send(char * text);
extern void kaillera_end_game();
extern unsigned short kaillera_get_user_id();
extern bool kaillera_SelectServerDlgStep();
extern bool p2p_SelectServerDlgStep();
extern int kaillera_get_delay();

///////////////////////////////////////////////////////////////////////////////
// Global state
///////////////////////////////////////////////////////////////////////////////

kailleraInfos infos;
kailleraInfos infos_copy;

char GAME[128];
char APP[128];
int playerno;
int numplayers;
char recording_player_names[4][32];

// Settings used by core protocol files
int kaillera_spoof_ping = 0;
int kaillera_30fps_mode = 0;
int p2p_30fps_mode = 0;

///////////////////////////////////////////////////////////////////////////////
// Module system
///////////////////////////////////////////////////////////////////////////////

typedef struct {
    bool (*SSDSTEP)();
    int  (*MPV)(void*, int);
    void (*ChatSend)(char*);
    void (*EndGame)();
    bool (*RecordingEnabled)();
} n02_MODULE;

static n02_MODULE active_mod;
static n02_MODULE mod_kaillera;
static n02_MODULE mod_p2p;
static n02_MODULE mod_playback;
static int mod_active_no = -1;
static int active_mod_index;
static bool mod_rerun;

///////////////////////////////////////////////////////////////////////////////
// KSSDFA State Machine
///////////////////////////////////////////////////////////////////////////////

int KSSDFAST[16] = {
    0, 0, 1, 1,
    1, 0, 1, 0,
    2, 0, 2, 0,
    3, 3, 3, 3
};

KSSDFA_ KSSDFA;

char * gamelist = 0;

///////////////////////////////////////////////////////////////////////////////
// Recording system (std::fstream replacement for Win32 file I/O)
///////////////////////////////////////////////////////////////////////////////

// The local replay file, empty when there is none. Its bytes go through the
// writer (setRecordingFileWriter), so the thread that runs the game never waits
// for the disk. The mutex covers the path, so nothing is queued after the close.
static std::filesystem::path recording_file_path;
static std::mutex recording_file_mutex;
static std::atomic<bool> recording_file_open{false};
static n02::RecordingFileWriter recording_file_writer;

static std::filesystem::path recording_directory_path = std::filesystem::path("records");

// Optional sink that receives replay bytes independently of local file saving
// (header + every flushed record). Used by the broadcast path to stream a live
// match to the lobby server. Set/cleared on the UI thread only while emulation
// is stopped; invoked on the emulation thread during play. Null when not
// broadcasting (the common case), so it costs a single null-check per flush.
static std::function<void(const void*, int)> recording_stream_sink;

// Optional second sink, for the match report's copy of the replay: everything
// the local file gets except chat. Same rules as recording_stream_sink.
static std::function<void(const void*, int)> recording_report_sink;
// The capture in progress is there for the report alone (recordingOpenReport).
static bool recording_report_only = false;

// Count of input (0x12) records written so far for the current recording — i.e.
// the broadcaster's live frame in the same units a spectator's playback counts.
// Bumped on the emulation thread per record, read on the UI thread by the
// broadcast drain to stamp BROADCAST_DATA so spectators know the live edge.
static std::atomic<int> recording_frame_count{0};

// Lobby room chat arrives on the UI thread, but RecordingBuffer is only safe to
// touch on the emulation thread. Queue chat here and drain it into the krec (as
// 0x08 records) on the emulation thread just before the next input frame, so the
// buffer always has a single writer. recording_active gates enqueues so the
// queue can't grow without bound while nothing is being recorded.
static std::atomic<bool> recording_active{false};
static std::mutex recording_chat_mutex;
static std::vector<std::pair<std::string, std::string>> recording_chat_queue;

// Port changes take the same route as chat, but are written to the stream as
// well as the file. Guarded by recording_chat_mutex.
struct RecordingPortChange {
    int slot;
    std::string name;
    bool joined;
};
static std::vector<RecordingPortChange> recording_port_queue;

// Emulation thread only: who held each port in the header, who holds it as of
// the last record written, and whether to repeat the difference after the
// next input (see recordingRepeatPortChanges).
static char recording_header_names[4][32];
static char recording_port_names[4][32];
static int recording_local_player = 0;
static bool recording_repeat_ports = false;
static int recording_pak_map = n02::KREC_PAK_MAP_START;

// Set while a rollback lobby match owns the capture (recordingOpen). The
// Kaillera state machine closes its recording whenever it sits idle, and an
// open Kaillera or Playback window steps it every tick, so without this a
// lobby match lost its replay and live stream when one of them was open.
static std::atomic<bool> recording_lobby_owned{false};

static std::filesystem::path pathFromUtf8String(const std::string& utf8) {
#if defined(__cpp_char8_t)
    std::u8string converted;
    converted.reserve(utf8.size());
    for (unsigned char ch : utf8) {
        converted.push_back(static_cast<char8_t>(ch));
    }
    return std::filesystem::path(converted);
#else
    return std::filesystem::u8path(utf8);
#endif
}

// The longest start of s, at most maxBytes long, that ends on a whole character.
static size_t utf8PrefixLength(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) {
        return s.size();
    }
    size_t length = maxBytes;
    while (length > 0 && (static_cast<unsigned char>(s[length]) & 0xC0) == 0x80) {
        length--;
    }
    return length;
}

// Copy of s with anything that isn't valid UTF-8 replaced. A path built from
// invalid bytes throws, and nothing above openRecordingFile catches that.
static std::string validUtf8Name(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char lead = static_cast<unsigned char>(s[i]);
        size_t length = 0;
        if (lead < 0x80) length = 1;
        else if (lead >= 0xC2 && lead <= 0xDF) length = 2;
        else if (lead >= 0xE0 && lead <= 0xEF) length = 3;
        else if (lead >= 0xF0 && lead <= 0xF4) length = 4;

        bool valid = length > 0 && i + length <= s.size();
        for (size_t j = 1; valid && j < length; j++) {
            valid = (static_cast<unsigned char>(s[i + j]) & 0xC0) == 0x80;
        }
        if (valid && length >= 3) {
            const unsigned char second = static_cast<unsigned char>(s[i + 1]);
            valid = !(lead == 0xE0 && second < 0xA0) && !(lead == 0xED && second > 0x9F) &&
                    !(lead == 0xF0 && second < 0x90) && !(lead == 0xF4 && second > 0x8F);
        }
        if (valid) {
            out.append(s, i, length);
            i += length;
        } else {
            out += '_';
            i++;
        }
    }
    return out;
}

static std::filesystem::path pathFromUtf8String(const char* utf8) {
    if (utf8 == nullptr) {
        return std::filesystem::path();
    }
    return pathFromUtf8String(std::string(utf8));
}

// The match's controllers (KREC_HEADER_FLAG_CONTROLLERS, 0x1A record), for
// the next lobby capture and from a loaded file.
static bool recording_session_controllers = false;
static std::string recording_controllers;
static bool playback_knows_controllers = false;
static std::string playback_controllers;

// The save the next lobby capture starts from (recordingSetSaveData), and the
// one a loaded file's match started from. Game options likewise.
static std::string recording_save_data;
static std::string playback_save_data;
static std::string recording_game_options;
static std::string playback_game_options;
// And the host's ROM settings, with whether the loaded file says which
// settings its match ran on at all (KREC_HEADER_FLAG_ROM_SETTINGS).
static std::string recording_rom_settings;
static std::string playback_rom_settings;
static bool playback_knows_rom_settings = false;
// And the match's game fixes.
static std::string recording_game_fixes;
static std::string playback_game_fixes;
// and its host's cheats
static std::string recording_cheats;
static std::string playback_cheats;

// A late joiner's capture while it waits for the state it starts from (see
// recordingOpen's fromJoinState): set on the UI thread, taken on the
// emulation thread once the state has loaded. Guarded by recording_join_mutex.
struct RecordingJoinCapture {
    bool waiting = false;
    std::string appName;
    std::string gameName;
    int localPlayer = 0;
    int numPlayers = 0;
    bool saveLocally = false; // else for the match report alone
    // The header's names as of the join. The shared table can change before
    // the state arrives (a replay playing in another window rewrites it).
    char names[4][32] = {};
    std::string joinState; // the 0x1B record's payload
};
static std::mutex recording_join_mutex;
static RecordingJoinCapture recording_join;
// Set while it waits: no input is recorded before the state it starts from.
static std::atomic<bool> recording_join_waiting{false};
// The open file is a late joiner's. One that never got an input past the
// state plays nothing, so it's removed when it closes.
static bool recording_file_from_join_state = false;
// A late joiner's capture goes to their file and match report only. A live
// stream starts at the match's start and viewers catch up from keyframes; one that began
// mid-game would have nothing to start from.
static bool recording_skip_stream = false;
// And the state a loaded file's playback starts from.
static std::string playback_join_state;

// Local saving and live streaming are independent destinations for the same
// replay bytes. A stream-only session never opens a file or creates a directory.
static void writeFileBytes(std::string bytes) {
    std::lock_guard<std::mutex> lk(recording_file_mutex);
    if (!recording_file_path.empty())
        recording_file_writer.append(recording_file_path, std::move(bytes));
}

static void writeRecordingBytes(const void* data, int size) {
    if (recording_file_open.load(std::memory_order_acquire))
        writeFileBytes(std::string(static_cast<const char*>(data), static_cast<size_t>(size)));
    if (recording_stream_sink && !recording_skip_stream)
        recording_stream_sink(data, size);
    if (recording_report_sink)
        recording_report_sink(data, size);
}

class RecordingBufferC {
public:
    char buffer[500];
    char* position;

    void reset() {
        position = buffer;
    }

    int len() {
        ptrdiff_t diff = position - buffer;
        if (diff < 0)
            return 0;
        if (diff > INT_MAX)
            return INT_MAX;
        return (int)diff;
    }

    void put_char(char x) {
        *position++ = x;
    }

    void put_short(short x) {
        *(short*)position = x;
        position += 2;
    }

    void put_bytes(char* x, int len) {
        for (int t = 0; t < len; t++) {
            *position++ = *x++;
        }
    }

    void write() {
        const int n = len();
        if (n > 0)
            writeRecordingBytes(buffer, n);
        reset();
    }
} RecordingBuffer;

static void close_recording() {
    const bool wasActive = recording_active.exchange(false, std::memory_order_acq_rel);
    recording_lobby_owned.store(false, std::memory_order_release);
    recording_report_only = false;
    // A late joiner's capture still waiting for its state never started:
    // the join ended first, and there's no file to keep.
    recording_join_waiting.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(recording_join_mutex);
        recording_join = RecordingJoinCapture{};
    }
    {
        std::lock_guard<std::mutex> lk(recording_chat_mutex);
        recording_chat_queue.clear();
        recording_port_queue.clear();
    }
    if (wasActive && RecordingBuffer.len() > 0)
        RecordingBuffer.write();
    if (recording_file_open.exchange(false, std::memory_order_acq_rel)) {
        std::filesystem::path closedPath;
        {
            std::lock_guard<std::mutex> lk(recording_file_mutex);
            recording_file_writer.close(recording_file_path);
            closedPath.swap(recording_file_path);
        }
        // The file is complete before anything lists, plays or deletes it.
        recording_file_writer.flush(closedPath);
        if (recording_file_from_join_state &&
            recording_frame_count.load(std::memory_order_relaxed) == 0) {
            std::error_code removeError;
            std::filesystem::remove(closedPath, removeError);
        }

        auto& callbacks = n02::getUICallbacks();
        if (callbacks.recordingFileClosedCallback) {
            callbacks.recordingFileClosedCallback();
        }
    }
    recording_file_from_join_state = false;
    recording_skip_stream = false;
}

// The Kaillera/P2P state machine's own close: it leaves a lobby match's
// capture alone.
static void close_kaillera_recording() {
    if (!recording_lobby_owned.load(std::memory_order_acquire))
        close_recording();
}

// Emulation thread: write one port change as a 0x14 record (nick\0, then the
// player number) to the stream and the local file.
static void write_port_change(int slot, const char* name, bool joined) {
    if (slot < 1 || slot > 4)
        return;
    // A drop of the recording's own port ends playback in every reader. After
    // a port swap someone else may play there; their drop only clears its name.
    if (!joined && slot == recording_local_player)
    {
        joined = true;
        name = "";
    }
    char nick[32] = {};
    if (name)
        strncpy(nick, name, sizeof(nick) - 1);
    const int playernb = slot | (joined ? n02::KREC_PORT_JOINED : 0);
    RecordingBuffer.put_char(0x14);
    RecordingBuffer.put_bytes(nick, (int)strlen(nick) + 1);
    RecordingBuffer.put_bytes((char*)&playernb, 4);
    RecordingBuffer.write();
    if (joined)
        memcpy(recording_port_names[slot - 1], nick, sizeof(nick));
    else
        memset(recording_port_names[slot - 1], 0, sizeof(nick));
}

// Emulation thread: the match's paks by port (see recordingWritePakMap).
static void write_pak_map(int map, int framesSinceInput) {
    const int wait = std::clamp(framesSinceInput, 0, n02::KREC_PAK_MAP_MAX_WAIT);
    const int value = n02::KREC_PAK_MAP | (wait << 8) | (map & 0xFF);
    RecordingBuffer.put_char(0x14);
    RecordingBuffer.put_char(0);
    RecordingBuffer.put_bytes((char*)&value, 4);
    RecordingBuffer.write();
}

static void drain_recording_ports() {
    std::vector<RecordingPortChange> pending;
    {
        std::lock_guard<std::mutex> lk(recording_chat_mutex);
        if (recording_port_queue.empty())
            return;
        pending.swap(recording_port_queue);
    }
    for (const auto& change : pending)
        write_port_change(change.slot, change.name.c_str(), change.joined);
}

// Drain queued chat into the open krec as 0x08 records (nick\0 msg\0). Called on
// the emulation thread before an input frame, so RecordingBuffer keeps a single
// writer. Each record is flushed on its own; lines are length-bounded at enqueue
// time so a record always fits RecordingBuffer's 500-byte buffer.
// Chat goes to the saved file only, never the live stream: the players' room
// chat isn't shared with spectators (they have their own lobby channel).
static void drain_recording_chat() {
    std::vector<std::pair<std::string, std::string>> pending;
    {
        std::lock_guard<std::mutex> lk(recording_chat_mutex);
        if (recording_chat_queue.empty())
            return;
        pending.swap(recording_chat_queue);
    }
    if (!recording_file_open.load(std::memory_order_acquire))
        return;
    for (auto& c : pending) {
        RecordingBuffer.put_char(8);
        RecordingBuffer.put_bytes(const_cast<char*>(c.first.c_str()),  (int)c.first.size()  + 1);
        RecordingBuffer.put_bytes(const_cast<char*>(c.second.c_str()), (int)c.second.size() + 1);
        writeFileBytes(std::string(RecordingBuffer.buffer, static_cast<size_t>(RecordingBuffer.len())));
        RecordingBuffer.reset();
    }
}

// A lobby match's record (u32 length + bytes) for the local file and the match
// report, not the live stream.
static void writeFileRecord(unsigned char type, const std::string& bytes) {
    const char typeByte = static_cast<char>(type);
    const uint32_t length = static_cast<uint32_t>(bytes.size());
    std::string record(1, typeByte);
    record.append(reinterpret_cast<const char*>(&length), 4);
    record += bytes;
    writeFileBytes(std::move(record));
    if (recording_report_sink) {
        recording_report_sink(&typeByte, 1);
        recording_report_sink(&length, 4);
        recording_report_sink(bytes.data(), static_cast<int>(length));
    }
}

// The 400-byte KRC1 header, zero-filled. Bounded strncpy avoids reading past
// appName/game (which may be shorter than their 128-byte fields).
static void buildRecordingHeader(char (&header)[400], const char* appName, const char* game, int player,
                                 int numplayers_arg, bool lobbyCapture,
                                 const char (*headerNames)[32] = recording_player_names) {
    memset(header, 0, sizeof(header));
    memcpy(header + 0, "KRC1", 4);
    if (appName) strncpy(header + 4, appName, 127);   // [4,132)  appName
    if (game)    strncpy(header + 132, game, 127);    // [132,260) gameName
    int32_t mytime = (int32_t)time(NULL);
    memcpy(header + 260, &mytime, 4);                 // [260,264) timestamp
    memcpy(header + 264, &player, 4);                 // [264,268) local player
    memcpy(header + 268, &numplayers_arg, 4);         // [268,272) num players
    memcpy(header + 272, headerNames, 128);           // [272,400) player names
    // A lobby capture says which ROM settings its match runs on: the
    // record after the header, or the ROM database's without one. And which
    // cheats: the record's, or none.
    if (lobbyCapture)
        header[n02::KREC_HEADER_FLAGS_OFFSET] =
            static_cast<char>(n02::KREC_HEADER_FLAG_ROM_SETTINGS | n02::KREC_HEADER_FLAG_CHEATS);
    // and whether it emulates its own controllers (the 0x1A record's, or
    // without paks)
    if (lobbyCapture && recording_session_controllers)
        header[n02::KREC_HEADER_FLAGS_OFFSET] |= static_cast<char>(n02::KREC_HEADER_FLAG_CONTROLLERS);
}

// Fresh capture: drop old chat and enable capture for any destination.
// keepQueued is for a late joiner's, which queues while it waits for its state.
static void beginCapture(int player, bool enabled,
                         const char (*headerNames)[32] = recording_player_names,
                         bool keepQueued = false) {
    if (!keepQueued) {
        std::lock_guard<std::mutex> lk(recording_chat_mutex);
        recording_chat_queue.clear();
        recording_port_queue.clear();
    }
    memcpy(recording_header_names, headerNames, sizeof(recording_header_names));
    memcpy(recording_port_names, headerNames, sizeof(recording_port_names));
    recording_local_player = player;
    recording_repeat_ports = false;
    recording_pak_map = n02::KREC_PAK_MAP_START;
    recording_active.store(enabled, std::memory_order_release);
}

// Begin a replay capture and write its KRC1 header to the selected destinations.
// The caller fills recording_player_names first (used for filename and header),
// or passes the names to use instead.
// Legacy n02 sessions save locally; rollback lobby sessions may stream only.
// Only a lobby capture writes the lobby match's save and game options: a
// Kaillera or P2P game never has them, whatever an earlier match left set.
// joinState is a late joiner's 0x1B payload; their capture began when they
// launched, so what was queued since stays queued.
static void openRecordingFile(const char* appName, const char* game, int player,
                              int numplayers_arg, bool saveLocally = true,
                              bool lobbyCapture = false,
                              const char (*headerNames)[32] = recording_player_names,
                              const std::string* joinState = nullptr) {
    RecordingBuffer.reset();
    recording_frame_count.store(0, std::memory_order_relaxed);
    recording_file_from_join_state = false;
    recording_skip_stream = joinState != nullptr;

    if (saveLocally) {
        // A local filesystem error must not prevent an otherwise valid stream.
        std::error_code directoryError;
        std::filesystem::create_directories(recording_directory_path, directoryError);

        // Build filename: YYMMDDHHMMSS-Player1-Player2.krec
        // Player names are truncated to fit within MAX_PATH (260) on Windows.
        time_t t = time(0);
        tm * lt = localtime(&t);
        char datePart[16];
        strftime(datePart, sizeof(datePart), "%y%m%d%H%M%S", lt);

        std::string filename = datePart;

        // Collect non-empty player names
        std::vector<std::string> names;
        for (int i = 0; i < numplayers_arg && i < 4; i++)
        {
            if (headerNames[i][0] != 0)
            {
                std::string name = validUtf8Name(std::string(headerNames[i], strnlen(headerNames[i], 32)));
                // Replace characters unsafe for filenames
                for (char& c : name)
                {
                    if (c == '/' || c == '\\' || c == ':' || c == '*' ||
                        c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
                        c = '_';
                }
                names.push_back(name);
            }
        }

        if (!names.empty())
        {
            // Calculate path budget:
            // MAX_PATH(260) - directory - separator(1) - timestamp(12) - ".krec"(5)
            std::string dirStr = recording_directory_path.string();
            int dirLen = (int)dirStr.size();
            int budget = 260 - dirLen - 1 - 12 - 5;

            // Budget for player names: subtract "-" separator before each name
            int nameBudget = budget - (int)names.size();

            if (nameBudget >= 3 * (int)names.size())
            {
                // Truncate each name to fit. Two passes: first pass uses equal
                // share, second pass redistributes leftover from short names.
                int numNames = (int)names.size();
                std::vector<int> lengths(numNames);
                int maxPerName = nameBudget / numNames;

                // First pass: clamp each name, track leftover
                int leftover = 0;
                int needMore = 0;
                for (int i = 0; i < numNames; i++)
                {
                    if ((int)names[i].size() <= maxPerName)
                    {
                        lengths[i] = (int)names[i].size();
                        leftover += maxPerName - lengths[i];
                    }
                    else
                    {
                        lengths[i] = maxPerName;
                        needMore++;
                    }
                }

                // Second pass: distribute leftover to truncated names
                if (leftover > 0 && needMore > 0)
                {
                    int extra = leftover / needMore;
                    for (int i = 0; i < numNames; i++)
                    {
                        if (lengths[i] == maxPerName && (int)names[i].size() > maxPerName)
                        {
                            int newLen = maxPerName + extra;
                            if (newLen > (int)names[i].size())
                                newLen = (int)names[i].size();
                            lengths[i] = newLen;
                        }
                    }
                }

                for (int i = 0; i < numNames; i++)
                {
                    filename += "-";
                    filename += names[i].substr(0, utf8PrefixLength(names[i], lengths[i]));
                }
            }
        }

        filename += ".krec";

        std::filesystem::path recordingPath = recording_directory_path / pathFromUtf8String(filename);
        // Created here, so a folder that can't be written is reported now.
        if (recording_file_writer.append &&
            std::ofstream(recordingPath, std::ios::binary | std::ios::trunc).is_open()) {
            std::lock_guard<std::mutex> lk(recording_file_mutex);
            recording_file_path = recordingPath;
            recording_file_from_join_state = joinState != nullptr;
            recording_file_open.store(true, std::memory_order_release);
        }
        else {
            std::string pathString = recordingPath.string();
            kprintf("recording %s failed", pathString.c_str());
        }
    }

    const bool captureEnabled = recording_file_open.load(std::memory_order_acquire) || (recording_stream_sink && !recording_skip_stream) ||
                                recording_report_sink;
    if (captureEnabled) {
        // Writing the header in one shot lets the other destinations capture
        // it too.
        char header[400];
        buildRecordingHeader(header, appName, game, player, numplayers_arg, lobbyCapture, headerNames);
        writeRecordingBytes(header, static_cast<int>(sizeof(header)));

        // The match's starting save, then its game options, then its host's
        // ROM settings, then its game fixes, then its controllers' paks, then
        // its host's cheats, not for the stream (see recordingSetSaveData,
        // recordingSetGameOptions, recordingSetRomSettings,
        // recordingSetGameFixes, recordingSetControllers and
        // recordingSetCheats). Then, for a late joiner, the state they joined
        // from (KREC_JOIN_STATE_RECORD), always the last one.
        if (lobbyCapture) {
            if (!recording_save_data.empty())
                writeFileRecord(n02::KREC_SAVE_DATA_RECORD, recording_save_data);
            if (!recording_game_options.empty())
                writeFileRecord(n02::KREC_GAME_OPTIONS_RECORD, recording_game_options);
            if (!recording_rom_settings.empty())
                writeFileRecord(n02::KREC_ROM_SETTINGS_RECORD, recording_rom_settings);
            if (!recording_game_fixes.empty())
                writeFileRecord(n02::KREC_GAME_FIXES_RECORD, recording_game_fixes);
            if (recording_session_controllers && !recording_controllers.empty())
                writeFileRecord(n02::KREC_CONTROLLERS_RECORD, recording_controllers);
            if (!recording_cheats.empty())
                writeFileRecord(n02::KREC_CHEATS_RECORD, recording_cheats);
            if (joinState != nullptr)
                writeFileRecord(n02::KREC_JOIN_STATE_RECORD, *joinState);
        }
    }

    beginCapture(player, captureEnabled, headerNames, joinState != nullptr);
}

static int gameCallbackWrapper(char *game, int player, int numplayers_arg) {
    close_recording();

    if (active_mod.RecordingEnabled && active_mod.RecordingEnabled()) {
        n02_TRACE();
        openRecordingFile(infos_copy.appName, game, player, numplayers_arg);
        n02_TRACE();
    }

    if (infos_copy.gameCallback)
    {
        const int result = infos_copy.gameCallback(game, player, numplayers_arg);
        return result;
    }
    return 0;
}

static void chatReceivedCallbackWrapper(char *nick, char *text) {
    const bool toFile = recording_file_open.load(std::memory_order_acquire) && !recording_lobby_owned.load(std::memory_order_acquire);
    if (toFile && recording_report_sink) {
        // Through the queue, which writes to the file alone.
        n02::recordingQueueChat(nick, text);
    }
    else if (toFile) {
        RecordingBuffer.put_char(8);
        {
            size_t nickLen = strlen(nick) + 1;
            size_t textLen = strlen(text) + 1;
            int nickLenI = (nickLen > (size_t)INT_MAX) ? INT_MAX : (int)nickLen;
            int textLenI = (textLen > (size_t)INT_MAX) ? INT_MAX : (int)textLen;
            RecordingBuffer.put_bytes(nick, nickLenI);
            RecordingBuffer.put_bytes(text, textLenI);
        }
    }
    if (infos_copy.chatReceivedCallback)
        infos_copy.chatReceivedCallback(nick, text);
}

static void clientDroppedCallbackWrapper(char *nick, int playernb) {
    if (recording_file_open.load(std::memory_order_acquire) && !recording_lobby_owned.load(std::memory_order_acquire)) {
        RecordingBuffer.put_char(20);
        {
            size_t nickLen = strlen(nick) + 1;
            int nickLenI = (nickLen > (size_t)INT_MAX) ? INT_MAX : (int)nickLen;
            RecordingBuffer.put_bytes(nick, nickLenI);
        }
        RecordingBuffer.put_bytes((char*)&playernb, 4);
    }
    if (infos_copy.clientDroppedCallback)
        infos_copy.clientDroppedCallback(nick, playernb);
}

///////////////////////////////////////////////////////////////////////////////
// Stub functions for UI modes (replaced by Qt dialogs in Phase 5)
///////////////////////////////////////////////////////////////////////////////

// Kaillera server mode stubs
static bool kaillera_SelectServerDlgStep_stub() {
    extern void kaillera_step();
    extern bool kaillera_core_initialized;
    if (kaillera_core_initialized)
        kaillera_step();
    return true;
}

bool n02_kaillera_recording_enabled = false;

static bool kaillera_RecordingEnabled_stub() {
    return n02_kaillera_recording_enabled;
}

// P2P mode stubs
static bool p2p_SelectServerDlgStep_stub() {
    extern void p2p_step();
    extern bool p2p_core_initialized;
    if (p2p_core_initialized)
        p2p_step();
    return true;
}

static void p2p_EndGame_stub() {
    extern void p2p_drop_game();
    p2p_drop_game();
}

static bool p2p_RecordingEnabled_stub() {
    return n02_kaillera_recording_enabled;
}

///////////////////////////////////////////////////////////////////////////////
// Playback system
///////////////////////////////////////////////////////////////////////////////

static bool player_playing = false;
static bool player_was_dropped[16] = {};

// Playback buffer. Holds the krec bytes in a growable vector and tracks the
// read / scan cursors as OFFSETS (not raw pointers) so the buffer can grow
// under a live spectate stream without invalidating any cursor. File playback
// fills `data` once; streaming appends to it via playbackAppendBytes().
class PlayBackBufferC {
public:
    std::vector<char> data;          // krec bytes (grows while streaming)
    size_t pos = 0;                  // read cursor
    size_t headerSize = 0;
    size_t scanPos = 0;              // incremental frame-index scan cursor
    bool   streaming = false;        // live: wait at the live edge, don't end
    bool   headerParsed = false;
    bool   streamBufferPrimed = false;
    bool   streamBuffering = false;
    bool   malformed = false;        // a record no recorder writes was seen

    std::vector<size_t> frameIndex;  // offsets of 0x12 (input) records
    int currentFrameIdx = 0;
    int framesSinceInput = 0;        // frames that ended since the one that read it

    // 0x14 records by the number of input records before them, so a seek can
    // tell who holds each port where it lands.
    struct PortEvent {
        int frame;
        int playernb;
        char name[32];
    };
    std::vector<PortEvent> portEvents;
    // Likewise the records that move the paks (KREC_PAK_MAP).
    struct PakMapEvent {
        int frame;
        int wait; // frames without a read before it
        int map;
    };
    std::vector<PakMapEvent> pakMapEvents;
    char headerNames[4][32] = {};

    void reset_all() {
        data.clear();
        pos = 0; headerSize = 0; scanPos = 0;
        streaming = false; headerParsed = false;
        streamBufferPrimed = false; streamBuffering = false;
        malformed = false;
        frameIndex.clear(); currentFrameIdx = 0; framesSinceInput = 0;
        portEvents.clear();
        pakMapEvents.clear();
        memset(headerNames, 0, sizeof(headerNames));
    }

    size_t size() const { return data.size(); }

    void load_bytes(void* dest, unsigned int len) {
        if (pos >= data.size()) return;
        size_t avail = data.size() - pos;
        size_t n = (len < avail) ? len : avail;
        memcpy(dest, data.data() + pos, n);
        pos += n;
    }
    void load_str(char* dest, unsigned int maxlen) {
        if (maxlen == 0) return;
        if (pos >= data.size()) { dest[0] = 0; return; }
        size_t avail = data.size() - pos;
        size_t slen = strnlen(data.data() + pos, avail) + 1; // include NUL
        if (slen > maxlen) slen = maxlen;
        if (slen > avail) slen = avail;
        load_bytes(dest, (unsigned int)slen);
        dest[(slen > 0) ? (slen - 1) : 0] = 0;
    }
    int load_int() { int x = 0; load_bytes(&x, 4); return x; }
    unsigned char load_char() { unsigned char x = 0; load_bytes(&x, 1); return x; }
    unsigned short load_short() { unsigned short x = 0; load_bytes(&x, 2); return x; }
} PlayBackBuffer;

// Guards all PlayBackBuffer access. During a live spectate stream the buffer is
// fed by playbackAppendBytes() on the UI thread while player_MPV() consumes it
// on the emulation thread; without this lock a vector realloc on one thread races
// the other's read (use-after-free → corrupted inputs → desync).
static std::recursive_mutex playbackMutex;
static std::condition_variable_any playbackCondition;
static std::function<void(const char (*)[32])> playback_port_names_callback;

// Apply one 0x14 record to a port name table: a join names the port, a drop
// empties it. Returns true when the table changed.
static bool apply_port_event(char (*names)[32], int playernb, const char* name) {
    const int slot = playernb & ~n02::KREC_PORT_JOINED;
    if (slot < 1 || slot > 4)
        return false;
    char next[32] = {};
    if (playernb & n02::KREC_PORT_JOINED)
        strncpy(next, name, sizeof(next) - 1);
    if (memcmp(names[slot - 1], next, sizeof(next)) == 0)
        return false;
    memcpy(names[slot - 1], next, sizeof(next));
    return true;
}

static void notify_playback_port_names() {
    if (playback_port_names_callback)
        playback_port_names_callback(recording_player_names);
}

// The most a live stream may hold. The lobby ends a broadcast at the same
// size; hours of 4-player input are a few MB.
constexpr size_t MAX_STREAM_BYTES = 64u * 1024 * 1024;

// The longest name and chat line a record's reader takes (see player_MPV),
// terminator included. Recorders write far shorter ones.
constexpr size_t MAX_RECORD_NICK_BYTES = 100;
constexpr size_t MAX_RECORD_CHAT_BYTES = 500;

// Finds the NUL that ends the string at d[from]. Returns n while it hasn't
// arrived yet. A string with no NUL inside maxBytes is malformed: without the
// limit every new chunk would search the whole unterminated tail again.
static size_t find_record_str_end(const char* d, size_t from, size_t n, size_t maxBytes, bool& malformed) {
    const size_t limit = (n - from < maxBytes) ? n : from + maxBytes;
    size_t z = from;
    while (z < limit && d[z] != 0) z++;
    if (z < limit)
        return z;
    if (limit < n || n - from >= maxBytes)
        malformed = true;
    return n;
}

static int streamBufferedFrames(const PlayBackBufferC& pb) {
    const int buffered = static_cast<int>(pb.frameIndex.size()) - pb.currentFrameIdx;
    return buffered > 0 ? buffered : 0;
}

// Streaming: is a complete next record present at pb.pos? Guards against
// consuming a record that has only partially arrived at the live edge.
static bool streamRecordComplete(PlayBackBufferC& pb) {
    const size_t n = pb.size();
    size_t p = pb.pos;
    if (p >= n) return false;
    unsigned char t = (unsigned char)pb.data[p];
    if (t == 0x12) {
        if (p + 3 > n) return false;
        unsigned short rlen;
        memcpy(&rlen, pb.data.data() + p + 1, 2);
        return p + 3 + (size_t)rlen <= n;
    } else if (t == 0x14) {
        bool malformed = false;
        size_t z = find_record_str_end(pb.data.data(), p + 1, n, MAX_RECORD_NICK_BYTES, malformed);
        if (z >= n) return false;     // nick NUL not yet present
        z++;
        return z + 4 <= n;
    } else if (t == 0x08) {
        bool malformed = false;
        size_t z = find_record_str_end(pb.data.data(), p + 1, n, MAX_RECORD_NICK_BYTES, malformed);
        if (z >= n) return false;
        z++;
        const size_t z2 = find_record_str_end(pb.data.data(), z, n, MAX_RECORD_CHAT_BYTES, malformed);
        return z2 < n;                // both strings terminated
    }
    return false;
}

// Parse the KRC1/KRC0 header (game name, player number/count). Returns false
// until enough bytes are present.
static bool parsePlaybackHeader() {
    PlayBackBufferC& pb = PlayBackBuffer;
    if (pb.size() < 272) return false;
    bool isKRC1 = (memcmp(pb.data.data(), "KRC1", 4) == 0);
    size_t hs = isKRC1 ? 400 : 272;
    if (pb.size() < hs) return false;

    pb.pos = 132;
    pb.load_str(GAME, 128);
    pb.pos = 264;
    playerno = pb.load_int();
    numplayers = pb.load_int();

    // Player names live at [272,400) on KRC1. Copy them into the shared global so
    // a spectator can label the OSD ports from the stream, just like a live match
    // does (KRC0 has no names — leave them blank).
    memset(recording_player_names, 0, sizeof(recording_player_names));
    if (isKRC1)
    {
        memcpy(recording_player_names, pb.data.data() + 272, sizeof(recording_player_names));
        for (int i = 0; i < 4; i++)
            recording_player_names[i][31] = '\0';
    }
    memcpy(pb.headerNames, recording_player_names, sizeof(pb.headerNames));

    pb.headerSize = hs;
    pb.pos = hs;
    pb.scanPos = hs;
    pb.headerParsed = true;
    return true;
}

// Extend frameIndex with any newly-complete records from scanPos forward. Stops
// at the first partial record, so it's safe to call repeatedly as a live stream
// grows.
static void scanFrames() {
    PlayBackBufferC& pb = PlayBackBuffer;
    const size_t n = pb.size();
    const char* d = pb.data.data();
    size_t scan = pb.scanPos;
    while (scan < n) {
        unsigned char t = (unsigned char)d[scan];
        if (t == 0x12) {
            if (scan + 3 > n) break;
            unsigned short rlen;
            memcpy(&rlen, d + scan + 1, 2);
            if (scan + 3 + (size_t)rlen > n) break;
            pb.frameIndex.push_back(scan);
            scan += 3 + (size_t)rlen;
        } else if (t == 0x14) {
            size_t z = find_record_str_end(d, scan + 1, n, MAX_RECORD_NICK_BYTES, pb.malformed);
            if (z >= n) break;
            z++;
            if (z + 4 > n) break;
            PlayBackBufferC::PortEvent event = {};
            event.frame = static_cast<int>(pb.frameIndex.size());
            memcpy(&event.playernb, d + z, 4);
            strncpy(event.name, d + scan + 1, sizeof(event.name) - 1);
            if (event.playernb & n02::KREC_PAK_MAP)
                pb.pakMapEvents.push_back({event.frame,
                    (event.playernb >> 8) & n02::KREC_PAK_MAP_MAX_WAIT, event.playernb & 0xFF});
            else
                pb.portEvents.push_back(event);
            scan = z + 4;
        } else if (t == 0x08) {
            size_t z = find_record_str_end(d, scan + 1, n, MAX_RECORD_NICK_BYTES, pb.malformed);
            if (z >= n) break;
            z++;
            const size_t z2 = find_record_str_end(d, z, n, MAX_RECORD_CHAT_BYTES, pb.malformed);
            if (z2 >= n) break;
            scan = z2 + 1;
        } else {
            break;
        }
    }
    pb.scanPos = scan;
}

static void player_EndGame();

// A streamed replay must never advance without a fresh input record. Prime two
// seconds before the first frame, and rebuild the full cushion after any
// starvation event. The condition wait releases playbackMutex so incoming
// network bytes and a user-requested stop can wake the emulation thread.
// Returns false when the replay ended meanwhile.
static bool wait_for_stream_input(std::unique_lock<std::recursive_mutex>& lock) {
    PlayBackBufferC& pb = PlayBackBuffer;
    if (!pb.streaming || (pb.streamBufferPrimed && streamBufferedFrames(pb) > 0))
        return true;
    pb.streamBufferPrimed = false;
    pb.streamBuffering = true;
    playbackCondition.wait(lock, [&pb]() {
        return !player_playing || !pb.streaming ||
               streamBufferedFrames(pb) >= n02::LIVE_REPLAY_BUFFER_FRAMES;
    });
    if (!player_playing || !pb.streaming)
        return false;
    pb.streamBufferPrimed = true;
    pb.streamBuffering = false;
    return true;
}

static int player_MPV(void* values, int size) {
    std::unique_lock<std::recursive_mutex> lock(playbackMutex);
    if (!player_playing)
        return -1;

    PlayBackBufferC& pb = PlayBackBuffer;

    // Process metadata records in a loop rather than recursively. Besides being
    // simpler, this ensures a condition-variable wait owns the recursive mutex
    // only once, so appending bytes can always wake it.
    for (;;) {
        if (!wait_for_stream_input(lock))
            return -1;

        // File playback uses the historical "more than 10 bytes left" guard; a live
        // stream instead checks whether the full next record has actually arrived.
        bool canRead = pb.streaming ? streamRecordComplete(pb)
                                    : (pb.pos + 10 < pb.size());
        if (!canRead) {
            // A complete indexed input implies that every record before it is also
            // complete. Reaching this branch in streaming mode therefore means the
            // stream ended or was reset while the waiter was waking.
            if (pb.streaming)
                return -1;
            player_EndGame();
            return -1;
        }

        unsigned char b = pb.load_char();
        if (b == 0x12) {
            int l = pb.load_short();
            if (l < 0) {
                player_EndGame();
                return -1;
            }
            if (l > 0)
                pb.load_bytes((char*)values, l);
            pb.currentFrameIdx++;
            pb.framesSinceInput = 0;
            return l;
        }
        if (b == 20) {
            char playernick[100];
            pb.load_str(playernick, 100);
            int pn = pb.load_int();
            if (pn & n02::KREC_PAK_MAP)
                continue; // see playbackPakMapAtFrameEnd
            if (pn & n02::KREC_PORT_JOINED) {
                // A late joiner took the port (see recordingQueuePortChange).
                const int slot = pn & ~n02::KREC_PORT_JOINED;
                if (slot >= 1 && slot <= 16)
                    player_was_dropped[slot - 1] = false;
                if (apply_port_event(recording_player_names, pn, playernick))
                    notify_playback_port_names();
                continue;
            }
            if (pn >= 1 && pn <= 16)
                player_was_dropped[pn - 1] = true;
            if (pn == playerno) {
                player_EndGame();
                return -1;
            }
            if (apply_port_event(recording_player_names, pn, playernick))
                notify_playback_port_names();
            continue;
        }
        if (b == 8) {
            char nick[100];
            char msg[500];
            pb.load_str(nick, 100);
            pb.load_str(msg, 500);
            // Spectators of a live stream don't see the players' chat. Newer
            // broadcasters leave it out; this drops it from older ones.
            if (!pb.streaming && infos.chatReceivedCallback)
                infos.chatReceivedCallback(nick, msg);
            continue;
        }
        return -1;
    }
}

static void player_EndGame() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    player_playing = false;
    for (int i = numplayers; i >= 1; i--) {
        if (i <= 16 && player_was_dropped[i - 1])
            continue;
        if (infos.clientDroppedCallback) {
            char dropname[32];
            snprintf(dropname, sizeof(dropname), "Player %d", i);
            infos.clientDroppedCallback(dropname, i);
        }
    }
    KSSDFA.input = KSSDFA_END_GAME;
    KSSDFA.state = 0;
    PlayBackBuffer.reset_all();
    playbackCondition.notify_all();
}

static bool player_SSDSTEP() {
    return false;
}

static void player_ChatSend(char*) {
    // Can't send chat during playback
}

static bool player_RecordingEnabled() {
    return false;
}

static bool player_play(const char* fn) {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    if (fn == nullptr)
        return false;

    std::filesystem::path playbackPath = pathFromUtf8String(fn);
    std::ifstream file(playbackPath, std::ios::binary | std::ios::ate);
    if (!file.is_open())
        return false;

    std::streamsize len = file.tellg();
    file.seekg(0, std::ios::beg);

    if (len < 272) {
        file.close();
        return false;
    }

    PlayBackBufferC& pb = PlayBackBuffer;
    pb.reset_all();
    pb.data.resize((size_t)len);
    file.read(pb.data.data(), len);
    file.close();

    if (!parsePlaybackHeader()) {
        pb.reset_all();
        return false;
    }
    // A lobby match's starting save, then its game options, then its host's
    // ROM settings, then its game fixes, then its controllers' paks, then its
    // host's cheats, when it had them, come right after the header, and then
    // the state a late joiner's replay starts from.
    playback_save_data.clear();
    playback_game_options.clear();
    playback_rom_settings.clear();
    playback_game_fixes.clear();
    playback_cheats.clear();
    playback_join_state.clear();
    playback_knows_rom_settings = pb.headerSize == 400 &&
        (static_cast<unsigned char>(pb.data[n02::KREC_HEADER_FLAGS_OFFSET]) & n02::KREC_HEADER_FLAG_ROM_SETTINGS) != 0;
    playback_controllers.clear();
    playback_knows_controllers = pb.headerSize == 400 &&
        (static_cast<unsigned char>(pb.data[n02::KREC_HEADER_FLAGS_OFFSET]) & n02::KREC_HEADER_FLAG_CONTROLLERS) != 0;
    const std::pair<unsigned char, std::string*> leadRecords[] = {
        { n02::KREC_SAVE_DATA_RECORD, &playback_save_data },
        { n02::KREC_GAME_OPTIONS_RECORD, &playback_game_options },
        { n02::KREC_ROM_SETTINGS_RECORD, &playback_rom_settings },
        { n02::KREC_GAME_FIXES_RECORD, &playback_game_fixes },
        { n02::KREC_CONTROLLERS_RECORD, &playback_controllers },
        { n02::KREC_CHEATS_RECORD, &playback_cheats },
        { n02::KREC_JOIN_STATE_RECORD, &playback_join_state },
    };
    for (const auto& [type, contents] : leadRecords) {
        if (pb.pos + 5 > pb.size() || static_cast<unsigned char>(pb.data[pb.pos]) != type)
            continue;
        uint32_t length = 0;
        memcpy(&length, pb.data.data() + pb.pos + 1, 4);
        if (length > pb.size() - pb.pos - 5) {
            pb.reset_all();
            return false;
        }
        contents->assign(pb.data.data() + pb.pos + 5, length);
        pb.pos += 5 + length;
        pb.scanPos = pb.pos;
    }
    // A state that can't be what a recorder wrote fails the load here rather
    // than once the game has started.
    uint32_t joinStateSize = 0;
    if (!playback_join_state.empty() && !n02::krecJoinStateSize(playback_join_state, joinStateSize)) {
        playback_join_state.clear();
        pb.reset_all();
        return false;
    }
    scanFrames(); // whole file present → indexes every frame

    pb.streaming = false;
    player_playing = true;
    memset(player_was_dropped, 0, sizeof(player_was_dropped));

    KSSDFA.input = KSSDFA_START_GAME;

    return true;
}

static bool player_seekToFrame(int frameIdx) {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    if (!player_playing) return false;
    if (frameIdx < 0 || frameIdx >= (int)PlayBackBuffer.frameIndex.size()) return false;
    PlayBackBuffer.pos = PlayBackBuffer.frameIndex[frameIdx];
    PlayBackBuffer.currentFrameIdx = frameIdx;
    PlayBackBuffer.framesSinceInput = 0;

    // The seek skips the port changes in between; take the ports as they
    // stand just before input frameIdx.
    char names[4][32];
    memcpy(names, PlayBackBuffer.headerNames, sizeof(names));
    for (const auto& event : PlayBackBuffer.portEvents) {
        if (event.frame > frameIdx)
            break;
        apply_port_event(names, event.playernb, event.name);
    }
    if (memcmp(names, recording_player_names, sizeof(names)) != 0) {
        memcpy(recording_player_names, names, sizeof(names));
        notify_playback_port_names();
    }
    return true;
}

// Live spectate: begin a stream fed incrementally by player_appendStream().
static bool player_beginStream() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    PlayBackBufferC& pb = PlayBackBuffer;
    pb.reset_all();
    pb.streaming = true;
    player_playing = false; // becomes true once the header has been received
    memset(player_was_dropped, 0, sizeof(player_was_dropped));
    return true;
}

// Returns false once the stream can't be played any further: it outgrew
// MAX_STREAM_BYTES or holds a malformed record. The caller ends the stream.
static bool player_appendStream(const void* data, int len) {
    if (data == nullptr || len <= 0)
        return true;
    {
        std::lock_guard<std::recursive_mutex> lock(playbackMutex);
        PlayBackBufferC& pb = PlayBackBuffer;
        if (!pb.streaming)
            return true;
        if (pb.malformed || pb.data.size() + static_cast<size_t>(len) > MAX_STREAM_BYTES)
            return false;
        const char* p = (const char*)data;
        pb.data.insert(pb.data.end(), p, p + len);
        if (!pb.headerParsed) {
            if (parsePlaybackHeader()) {
                // Header complete — start the game (state machine fires gameCallback).
                player_playing = true;
                KSSDFA.input = KSSDFA_START_GAME;
            }
        }
        if (pb.headerParsed)
            scanFrames();
        if (pb.malformed)
            return false;
    }
    playbackCondition.notify_all();
    return true;
}

static void player_stopStream() {
    {
        std::lock_guard<std::recursive_mutex> lock(playbackMutex);
        if (PlayBackBuffer.streaming && player_playing) {
            player_EndGame();
        } else {
            PlayBackBuffer.reset_all();
            player_playing = false;
        }
    }
    playbackCondition.notify_all();
}

///////////////////////////////////////////////////////////////////////////////
// Mode management
///////////////////////////////////////////////////////////////////////////////

bool activate_mode(int mode) {
    if (mode != mod_active_no) {
        mod_active_no = mode;
        active_mod_index = mode;
        mod_rerun = true;

        if (mode == 0)
            active_mod = mod_p2p;
        else if (mode == 1)
            active_mod = mod_kaillera;
        else
            active_mod = mod_playback;

        return true;
    }
    return false;
}

int get_active_mode_index() {
    return active_mod_index;
}

static void loadSettings() {
    nSettings::Initialize("okai");
    active_mod_index = nSettings::get_int("AM", 1);
    nSettings::Terminate();
}

static void saveSettings() {
    nSettings::Initialize("okai");
    nSettings::set_int("AM", active_mod_index);
    nSettings::Terminate();
}

///////////////////////////////////////////////////////////////////////////////
// UI Callbacks (stub implementations, wired up in Phase 4)
///////////////////////////////////////////////////////////////////////////////

static n02::UICallbacks s_uiCallbacks;

///////////////////////////////////////////////////////////////////////////////
// n02 namespace - Public API
///////////////////////////////////////////////////////////////////////////////

namespace n02 {

void getVersion(char *version) {
    memcpy(version, "0.9", 4);
}

int init() {
    k_socket::Initialize();
    loadSettings();

    // Setup playback module
    mod_playback.MPV = player_MPV;
    mod_playback.EndGame = player_EndGame;
    mod_playback.SSDSTEP = player_SSDSTEP;
    mod_playback.ChatSend = player_ChatSend;
    mod_playback.RecordingEnabled = player_RecordingEnabled;

    // Setup kaillera server module
    mod_kaillera.SSDSTEP = kaillera_SelectServerDlgStep_stub;
    mod_kaillera.MPV = kaillera_modify_play_values;
    mod_kaillera.ChatSend = kaillera_game_chat_send;
    mod_kaillera.EndGame = kaillera_end_game;
    mod_kaillera.RecordingEnabled = kaillera_RecordingEnabled_stub;

    // Setup P2P module
    mod_p2p.SSDSTEP = p2p_SelectServerDlgStep_stub;
    mod_p2p.MPV = p2p_modify_play_values;
    mod_p2p.ChatSend = p2p_send_chat;
    mod_p2p.EndGame = p2p_EndGame_stub;
    mod_p2p.RecordingEnabled = p2p_RecordingEnabled_stub;

    activate_mode(active_mod_index);

    return 0;
}

void shutdown() {
    k_socket::Cleanup();
    saveSettings();
    if (gamelist != 0)
        free(gamelist);
    gamelist = 0;
    close_kaillera_recording();
}

void setInfos(kailleraInfos *infos_) {
    infos = *infos_;
    strncpy(APP, (infos.appName != NULL) ? infos.appName : "", 127);
    APP[127] = 0;

    if (gamelist != 0)
        free(gamelist);
    gamelist = 0;

    char * xx = infos.gameList;
    size_t l = 0;
    if (xx != 0) {
        size_t p;
        while ((p = strlen(xx)) != 0) {
            l += p + 1;
            xx += p + 1;
        }
        l++;
        gamelist = (char*)malloc(l);
        memcpy(gamelist, infos.gameList, l);
    }
    infos.gameList = gamelist;
    infos_copy = infos;

    // Wrap callbacks for recording support
    infos.chatReceivedCallback = chatReceivedCallbackWrapper;
    infos.clientDroppedCallback = clientDroppedCallbackWrapper;
    infos.gameCallback = gameCallbackWrapper;
}

void selectServerDialog(void* parent) {
    (void)parent;

    KSSDFA.state = 0;
    KSSDFA.input = 0;

    // In Phase 6, the Qt dialog will drive the state machine via QTimer.
    // For now, run a blocking loop similar to the original but without
    // Win32 message pump - the host app must integrate via processStateMachineStep().

    // Note: In the final Qt integration, this function will NOT block.
    // Instead, the Qt dialog will call processStateMachineStep() from a QTimer.
    // This blocking version is provided as a fallback for Phase 1 testing.

    while (KSSDFA.state != 3) {
        processStateMachineStep();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

bool processStateMachineStep() {
    if (KSSDFA.state == 3)
        return false;

    int prev_state = KSSDFA.state;
    KSSDFA.state = KSSDFAST[((KSSDFA.state) << 2) | KSSDFA.input];
    KSSDFA.input = 0;

    if (prev_state == 2 && KSSDFA.state != 2) {
        close_kaillera_recording();
    }

    if (KSSDFA.state == 2) {
        // Game running - nothing to do here, emulation thread handles MPV
    }
    else if (KSSDFA.state == 1) {
        // Game callback pending
        KSSDFA.state = 2;
        if (infos.gameCallback)
            infos.gameCallback(GAME, playerno, numplayers);
    }
    else if (KSSDFA.state == 0) {
        close_kaillera_recording();
        // Poll network
        try {
            if (active_mod.SSDSTEP) {
                active_mod.SSDSTEP();
            }
        } catch (...) {
            // Swallow exceptions from network polling
        }
    }

    return (KSSDFA.state != 3);
}

int modifyPlayValues(void *values, int size, int capacity) {
    if (KSSDFA.state == 2) {
        // The modules copy as many bytes as a recording, live stream or server
        // says a record holds (up to 64 KB), so they write into a scratch buffer
        // and only data that fits the caller's buffer is copied back.
        static thread_local std::vector<char> scratch(0x10000 + 16);
        if (size < 0 || size > capacity)
            return -1;
        memcpy(scratch.data(), values, size);
        int siz = active_mod.MPV(scratch.data(), size);
        if (siz > capacity) {
            n02_TRACE();
            return -1;
        }
        if (siz > 0)
            memcpy(values, scratch.data(), siz);

        if (recording_file_open.load(std::memory_order_acquire)) {
            RecordingBuffer.put_char(0x12);
            RecordingBuffer.put_short(siz);
            RecordingBuffer.put_bytes((char*)values, siz);
            RecordingBuffer.write();
            recording_frame_count.fetch_add(1, std::memory_order_relaxed);
        }
        return siz;
    }
    return -1;
}

void recordingQueueChat(const char* nick, const char* msg) {
    if (!recording_active.load(std::memory_order_acquire))
        return;
    std::string n(nick ? nick : "");
    std::string m(msg ? msg : "");
    // Bound so a 0x08 record always fits RecordingBuffer (500 bytes) and the
    // playback reader (nick[100] / msg[500]).
    if (n.size() > 31)  n.resize(31);
    if (m.size() > 255) m.resize(255);
    std::lock_guard<std::mutex> lk(recording_chat_mutex);
    if (recording_chat_queue.size() < 256) // backstop against runaway growth
        recording_chat_queue.emplace_back(std::move(n), std::move(m));
}

void recordingQueuePortChange(int slot, const char* name, bool joined) {
    if (!recording_active.load(std::memory_order_acquire) || slot < 1 || slot > 4)
        return;
    std::string n(name ? name : "");
    if (n.size() > 31) n.resize(31);
    std::lock_guard<std::mutex> lk(recording_chat_mutex);
    if (recording_port_queue.size() < 64)
        recording_port_queue.push_back({slot, std::move(n), joined});
}

void recordingRepeatPortChanges() {
    if (recording_active.load(std::memory_order_acquire))
        recording_repeat_ports = true;
}

void recordingWritePakMap(int map, int framesSinceInput) {
    if (!recording_active.load(std::memory_order_acquire) ||
        recording_join_waiting.load(std::memory_order_acquire))
        return;
    recording_pak_map = map & 0xFF;
    write_pak_map(recording_pak_map, framesSinceInput);
}

void recordingWriteInputs(const void* values, int size) {
    if (!recording_active.load(std::memory_order_acquire) || values == nullptr || size <= 0 ||
        recording_join_waiting.load(std::memory_order_acquire)) {
        return;
    }
    drain_recording_chat(); // flush any queued chat just ahead of this frame
    drain_recording_ports();
    const short siz = (size > 0x7FFF) ? 0x7FFF : (short)size;
    RecordingBuffer.put_char(0x12);
    RecordingBuffer.put_short(siz);
    RecordingBuffer.put_bytes((char*)values, siz);
    RecordingBuffer.write();
    recording_frame_count.fetch_add(1, std::memory_order_relaxed);

    // A viewer starting from a keyframe gets the stream from this input on.
    if (recording_repeat_ports) {
        recording_repeat_ports = false;
        char ports[4][32];
        memcpy(ports, recording_port_names, sizeof(ports));
        for (int i = 0; i < 4; i++) {
            if (memcmp(ports[i], recording_header_names[i], sizeof(ports[i])) != 0)
                write_port_change(i + 1, ports[i], ports[i][0] != 0);
        }
        if (recording_pak_map != n02::KREC_PAK_MAP_START)
            write_pak_map(recording_pak_map, 0);
    }
}

int recordingFrameCount() {
    return recording_frame_count.load(std::memory_order_relaxed);
}

void recordingSetPlayerName(int index, const char* utf8Name) {
    if (index < 0 || index >= 4) {
        return;
    }
    const std::string name = utf8Name != nullptr ? utf8Name : "";
    const size_t length = utf8PrefixLength(name, sizeof(recording_player_names[index]) - 1);
    // Clear the rest too: port change records compare whole names.
    memset(recording_player_names[index], 0, sizeof(recording_player_names[index]));
    memcpy(recording_player_names[index], name.data(), length);
}

void recordingOpen(const char* appName, const char* gameName, int localPlayer, int numPlayers,
                   bool fromJoinState) {
    // Close any recording left open from a previous match, then start a fresh
    // one when local saving, streaming or a match report is enabled. The local flag only
    // controls disk output; a live replay can capture without creating a file.
    // The caller fills recording_player_names first.
    close_recording();
    if (!n02_kaillera_recording_enabled && !recording_stream_sink && !recording_report_sink) {
        return;
    }
    if (fromJoinState) {
        // A late joiner's replay isn't for the stream (recording_skip_stream).
        if (!n02_kaillera_recording_enabled && !recording_report_sink)
            return;
        // Everything but the state is known now; the replay is written once the
        // state has loaded (recordingJoinStateLoaded).
        {
            std::lock_guard<std::mutex> lk(recording_join_mutex);
            recording_join = RecordingJoinCapture{};
            recording_join.waiting = true;
            recording_join.appName = appName != nullptr ? appName : "";
            recording_join.gameName = gameName != nullptr ? gameName : "";
            recording_join.localPlayer = localPlayer;
            recording_join.numPlayers = numPlayers;
            recording_join.saveLocally = n02_kaillera_recording_enabled;
            memcpy(recording_join.names, recording_player_names, sizeof(recording_join.names));
        }
        recording_join_waiting.store(true, std::memory_order_release);
        recording_lobby_owned.store(true, std::memory_order_release);
        // Chat and port changes from here on go in after the state.
        recording_active.store(true, std::memory_order_release);
        return;
    }
    openRecordingFile(appName, gameName, localPlayer, numPlayers,
                      n02_kaillera_recording_enabled, true);
    recording_lobby_owned.store(true, std::memory_order_release);
}

void recordingSetJoinState(const void* zlibStream, size_t size, uint32_t stateSize) {
    std::lock_guard<std::mutex> lk(recording_join_mutex);
    if (!recording_join.waiting)
        return;
    recording_join.joinState.clear();
    if (zlibStream == nullptr || size == 0 || size > KREC_JOIN_STATE_MAX_ZLIB_BYTES ||
        stateSize == 0 || stateSize > KREC_JOIN_STATE_MAX_BYTES)
        return;
    std::string payload;
    payload.reserve(4 + size);
    for (int shift = 0; shift < 32; shift += 8)
        payload.push_back(static_cast<char>((stateSize >> shift) & 0xFF));
    payload.append(static_cast<const char*>(zlibStream), size);
    recording_join.joinState = std::move(payload);
}

void recordingJoinStateLoaded() {
    RecordingJoinCapture join;
    {
        std::lock_guard<std::mutex> lk(recording_join_mutex);
        if (!recording_join.waiting)
            return;
        join = std::move(recording_join);
        recording_join = RecordingJoinCapture{};
    }
    if (join.joinState.empty()) {
        // A replay of the inputs alone would start nowhere: capture nothing.
        recording_join_waiting.store(false, std::memory_order_release);
        recording_active.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lk(recording_chat_mutex);
        recording_chat_queue.clear();
        recording_port_queue.clear();
        return;
    }
    openRecordingFile(join.appName.c_str(), join.gameName.c_str(), join.localPlayer, join.numPlayers,
                      join.saveLocally, true, join.names, &join.joinState);
    recording_join_waiting.store(false, std::memory_order_release);
}

void recordingClose() {
    close_recording();
}

void recordingSetSaveData(const std::string& saveData) {
    recording_save_data = saveData;
}

void recordingSetGameOptions(const std::string& gameOptions) {
    recording_game_options = gameOptions;
}

void recordingSetRomSettings(const std::string& romSettings) {
    recording_rom_settings = romSettings;
}

void recordingSetGameFixes(const std::string& gameFixes) {
    recording_game_fixes = gameFixes;
}

void recordingSetCheats(const std::string& cheats) {
    recording_cheats = cheats;
}

void setRecordingStreamSink(std::function<void(const void*, int)> sink) {
    recording_stream_sink = std::move(sink);
}

void setRecordingReportSink(std::function<void(const void*, int)> sink) {
    recording_report_sink = std::move(sink);
}

void recordingOpenReport(const char* appName, const char* gameName, int localPlayer, int numPlayers) {
    if (!recording_report_sink || recording_join_waiting.load(std::memory_order_acquire)) {
        return;
    }
    char header[400];
    buildRecordingHeader(header, appName, gameName, localPlayer, numPlayers, false);
    recording_report_sink(header, static_cast<int>(sizeof(header)));
    if (!recording_active.load(std::memory_order_acquire)) {
        RecordingBuffer.reset();
        recording_frame_count.store(0, std::memory_order_relaxed);
        beginCapture(localPlayer, true);
        recording_report_only = true;
        recording_lobby_owned.store(true, std::memory_order_release);
    }
}

void recordingCloseReport() {
    if (recording_report_only) {
        close_recording();
    }
    else if (recording_active.load(std::memory_order_acquire) &&
             !recording_join_waiting.load(std::memory_order_acquire)) {
        // The last inputs. The local file closes later and has them too.
        RecordingBuffer.write();
    }
    recording_report_sink = nullptr;
}

void recordingSetControllers(bool sessionControllers, const std::string& controllers) {
    recording_session_controllers = sessionControllers;
    recording_controllers = sessionControllers ? controllers : std::string();
}

void chatSend(char *text) {
    if (active_mod.ChatSend)
        active_mod.ChatSend(text);
}

void endGame() {
    close_kaillera_recording();
    if (active_mod.EndGame)
        active_mod.EndGame();
}

int getFrameDelay() {
    if (active_mod_index == 1) {
        // Kaillera server mode
        return kaillera_get_delay();
    }
    // P2P mode doesn't expose delay this way
    return 0;
}

unsigned short getUserId() {
    if (active_mod_index == 1) {
        return kaillera_get_user_id();
    }
    return 0;
}

int getActiveMode() {
    return active_mod_index;
}

bool activateMode(int mode) {
    return activate_mode(mode);
}

void setRecordingFileWriter(const RecordingFileWriter& writer) {
    recording_file_writer = writer;
}

void setRecordsDirectory(const std::string& recordsDirectory) {
    if (recordsDirectory.empty()) {
        recording_directory_path = std::filesystem::path("records");
    } else {
        recording_directory_path = pathFromUtf8String(recordsDirectory);
    }
}

bool isGameRunning() {
    return KSSDFA.state == 2;
}

int getState() {
    return KSSDFA.state;
}

void setStateInput(int input) {
    KSSDFA.input = input;
}

void resetStateMachine() {
    close_kaillera_recording();
    KSSDFA.state = 0;
    KSSDFA.input = 0;
}

void setUICallbacks(const UICallbacks& callbacks) {
    s_uiCallbacks = callbacks;
}

UICallbacks& getUICallbacks() {
    return s_uiCallbacks;
}

bool playbackLoad(const char* filename) {
    return player_play(filename);
}

bool playbackBeginStream() {
    return player_beginStream();
}

bool playbackAppendBytes(const void* data, int len) {
    return player_appendStream(data, len);
}

void playbackStopStream() {
    player_stopStream();
}

bool isPlaybackActive() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return player_playing;
}

bool playbackSeekToFrame(int frameIdx) {
    return player_seekToFrame(frameIdx);
}

int playbackGetCurrentFrame() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.currentFrameIdx;
}

int playbackGetTotalFrames() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return (int)PlayBackBuffer.frameIndex.size();
}

bool playbackIsBuffering() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming && PlayBackBuffer.streamBuffering;
}

int playbackGetBufferedFrames() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return streamBufferedFrames(PlayBackBuffer);
}

bool playbackHeaderReady() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.headerParsed;
}

int playbackNumPlayers() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return numplayers;
}

// The pak map before a playback's first record of one: a live stream's and a
// late joiner's replay start from a state that has its own, so -1 leaves it.
static int playbackFirstPakMap() {
    return PlayBackBuffer.streaming || !playback_join_state.empty() ? -1 : KREC_PAK_MAP_START;
}

int playbackPakMapAtFrameEnd() {
    std::unique_lock<std::recursive_mutex> lock(playbackMutex);
    if (!player_playing)
        return -1;
    PlayBackBufferC& pb = PlayBackBuffer;
    // (before the first input, player_MPV does the waiting)
    if (pb.streamBufferPrimed && !wait_for_stream_input(lock))
        return -1;
    const int waited = pb.framesSinceInput++;
    int map = playbackFirstPakMap();
    bool movedHere = false;
    for (const auto& event : pb.pakMapEvents) {
        if (event.frame > pb.currentFrameIdx)
            break;
        // Not yet. The paks may be further along than the records before this
        // one say, if a state was loaded, so those don't move them back.
        if (event.frame == pb.currentFrameIdx && event.wait > waited)
            return movedHere ? map : -1;
        map = event.map;
        movedHere = event.frame == pb.currentFrameIdx;
    }
    return map;
}

int playbackPakMapAtInput() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    if (!player_playing)
        return -1;
    const PlayBackBufferC& pb = PlayBackBuffer;
    int map = playbackFirstPakMap();
    for (const auto& event : pb.pakMapEvents) {
        if (event.frame >= pb.currentFrameIdx)
            break;
        map = event.map;
    }
    return map;
}

std::string playbackSaveData() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_save_data;
}

std::string playbackGameOptions() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_game_options;
}

bool playbackKnowsRomSettings() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return !PlayBackBuffer.streaming && (playback_knows_rom_settings || !playback_rom_settings.empty());
}

std::string playbackRomSettings() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_rom_settings;
}

std::string playbackGameFixes() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_game_fixes;
}

std::string playbackCheats() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_cheats;
}

std::string playbackJoinState() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_join_state;
}

bool playbackIsStream() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming;
}

bool playbackKnowsControllers() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return !PlayBackBuffer.streaming && (playback_knows_controllers || !playback_controllers.empty());
}

std::string playbackControllers() {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    return PlayBackBuffer.streaming ? std::string() : playback_controllers;
}

void setPlaybackPortNamesCallback(std::function<void(const char (*names)[32])> callback) {
    std::lock_guard<std::recursive_mutex> lock(playbackMutex);
    playback_port_names_callback = std::move(callback);
}

} // namespace n02
