#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace KailleraExport
{

struct KrecHeader
{
    std::string magic;
    std::string appName;
    std::string gameName;
    uint32_t timestamp = 0;
    int32_t playerNumber = 0;
    int32_t numPlayers = 0;
    std::array<std::string, 4> playerNames;
};

// A chat line (0x08 record): playback shows it as the game reads input
// record `record`, the number of input records before it.
struct KrecChatLine
{
    int record = 0;
    std::string nick;
    std::string message;
};

// A port change (0x14 record), in effect from input record `record` on: a
// player who drops leaves the port empty, and a late joiner taking it names it.
struct KrecPortChange
{
    int record = 0;
    int slot = 0; // 1-4
    std::string name; // empty when the port was left
};

// A port swap moved the match's paks (n02::KREC_PAK_MAP), in effect from
// input record `record` on: `wait` frames after the one that read the record
// before it ended.
struct KrecPakMap
{
    int record = 0;
    int wait = 0;
    int map = 0;
};

struct KrecData
{
    KrecHeader header;
    std::vector<uint8_t> inputData;
    int totalInputFrames = 0;
    int delayFrames = 0;
    // Whether a lobby match was recorded, going by its header's flag for ROM
    // settings, which only those have.
    bool lobbyMatch = false;
    // The save the match started from (its 0x16 record), empty when blank.
    std::string saveData;
    // The game options it was played with (its 0x17 record, RMG-Core's
    // serialized section), empty when none.
    std::string gameOptions;
    // The host's per-game ROM settings it ran on (its 0x18 record, RMG-Core's
    // serialized section), empty for the ROM database's.
    std::string romSettings;
    // The game fixes it was played with (its 0x19 record, RMG-Core's
    // serialized section), empty when none.
    std::string gameFixes;
    // The host's cheats it was played with (its 0x1C record, RMG-Core's
    // serialized section), empty when none.
    std::string cheats;
    // A late joiner's replay: the state it starts from (its 0x1B record's
    // payload, see n02::KREC_JOIN_STATE_RECORD), empty for any other.
    std::string joinState;
    std::vector<KrecChatLine> chat;
    std::vector<KrecPortChange> portChanges;
    std::vector<KrecPakMap> pakMaps;
    // Whether the match emulated the same controllers on every PC (its
    // header's flag or a 0x1A record), and then those (its 0x1A record,
    // RMG-Core's serialized CoreNetplayControllers), empty when no port had
    // a pak.
    bool sessionControllers = false;
    std::string controllers;
};

bool ParseKrecFile(const std::filesystem::path& path, KrecData& outData, std::string* errorMessage);

// A .krec's game options section (see KrecData::gameOptions) without reading
// past the records ahead of its inputs. False when the file isn't a krec;
// section is empty when the match had no game options.
bool ReadKrecGameOptions(const std::filesystem::path& path, std::string& section);

// Replay metadata (JSON: bookmarks, and for ranked replays the module and
// its write journal) appended to a finished .krec:
//
//   0x14 "" int32 localPlayer   drop record of the recording's own player,
//                               which ends playback in every krec player
//   "RMGKMETA" json uint32 jsonLength "RMGKEND1"
//
// Readers stop at the drop record, so the file stays a valid .krec.

// finds the metadata in a whole .krec; trailerStart = where the drop record
// begins (the end of the input records). False when there is none.
bool FindKrecMetadata(const std::string& krec, size_t& trailerStart, std::string* json);

// reads a .krec file's metadata, false when it has none
bool ReadKrecMetadata(const std::filesystem::path& path, std::string& json);

// sets a KRC1 .krec file's metadata, replacing any it has
bool WriteKrecMetadata(const std::filesystem::path& path, const std::string& json, std::string* errorMessage);

} // namespace KailleraExport
