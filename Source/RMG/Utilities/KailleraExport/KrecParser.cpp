#include "KrecParser.hpp"

#include "n02_client.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

namespace KailleraExport
{

static std::string readCStringField(const uint8_t* source, size_t length)
{
    size_t end = 0;
    while (end < length && source[end] != 0)
    {
        ++end;
    }

    return std::string(reinterpret_cast<const char*>(source), end);
}

static bool fail(std::string* errorMessage, const std::string& message)
{
    if (errorMessage != nullptr)
    {
        *errorMessage = message;
    }
    return false;
}

static constexpr char kMetaBegin[] = "RMGKMETA";
static constexpr char kMetaEnd[]    = "RMGKEND1";
static constexpr size_t kMarkerSize = 8;
static constexpr size_t kDropRecordSize = 6; // 0x14, empty nick, int32 player

bool FindKrecMetadata(const std::string& krec, size_t& trailerStart, std::string* json)
{
    const size_t footer = 4 + kMarkerSize;
    if (krec.size() < 400 + kDropRecordSize + kMarkerSize + footer ||
        std::memcmp(krec.data() + krec.size() - kMarkerSize, kMetaEnd, kMarkerSize) != 0)
    {
        return false;
    }
    uint32_t length = 0;
    std::memcpy(&length, krec.data() + krec.size() - footer, sizeof(length));
    if (length > krec.size() - 400 - kDropRecordSize - kMarkerSize - footer)
    {
        return false;
    }
    const size_t jsonStart = krec.size() - footer - length;
    trailerStart = jsonStart - kMarkerSize - kDropRecordSize;
    if (static_cast<uint8_t>(krec[trailerStart]) != 0x14 || krec[trailerStart + 1] != 0 ||
        std::memcmp(krec.data() + jsonStart - kMarkerSize, kMetaBegin, kMarkerSize) != 0)
    {
        return false;
    }
    if (json != nullptr)
    {
        json->assign(krec, jsonStart, length);
    }
    return true;
}

static bool readWholeFile(const std::filesystem::path& path, std::string& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open())
    {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

bool ReadKrecMetadata(const std::filesystem::path& path, std::string& json)
{
    std::string krec;
    size_t trailerStart = 0;
    return readWholeFile(path, krec) && FindKrecMetadata(krec, trailerStart, &json);
}

bool WriteKrecMetadata(const std::filesystem::path& path, const std::string& json, std::string* errorMessage)
{
    std::string krec;
    if (!readWholeFile(path, krec))
    {
        return fail(errorMessage, "Cannot read the recording");
    }
    if (krec.size() < 400 || krec.compare(0, 4, "KRC1") != 0)
    {
        return fail(errorMessage, "Only KRC1 recordings can hold bookmarks");
    }

    // Only the trailer changes: cut the old one off and append the new one,
    // so an interrupted write can't damage the recorded inputs.
    size_t trailerStart = krec.size();
    if (FindKrecMetadata(krec, trailerStart, nullptr))
    {
        std::error_code errorCode;
        std::filesystem::resize_file(path, trailerStart, errorCode);
        if (errorCode)
        {
            return fail(errorMessage, "Cannot write the recording");
        }
    }

    std::string trailer;
    trailer.push_back(static_cast<char>(0x14));
    trailer.push_back('\0');
    trailer.append(krec, 264, 4); // the recording's local player
    trailer.append(kMetaBegin, kMarkerSize);
    trailer.append(json);
    const uint32_t length = static_cast<uint32_t>(json.size());
    trailer.append(reinterpret_cast<const char*>(&length), sizeof(length));
    trailer.append(kMetaEnd, kMarkerSize);

    std::ofstream file(path, std::ios::binary | std::ios::app);
    if (!file.is_open() || !file.write(trailer.data(), static_cast<std::streamsize>(trailer.size())))
    {
        return fail(errorMessage, "Cannot write the recording");
    }
    return true;
}

bool ReadKrecGameOptions(const std::filesystem::path& path, std::string& section)
{
    section.clear();
    std::ifstream file(path, std::ios::binary);
    char magic[4] = {};
    if (!file.is_open() || !file.read(magic, sizeof(magic)))
    {
        return false;
    }
    const bool isKrc1 = std::memcmp(magic, "KRC1", 4) == 0;
    if (!isKrc1 && std::memcmp(magic, "KRC0", 4) != 0)
    {
        return false;
    }

    // The save record (0x16), if any, comes first, then the game options (0x17).
    file.seekg(isKrc1 ? 400 : 272);
    for (int record = 0; record < 2; record++)
    {
        char type = 0;
        uint32_t length = 0;
        if (!file.read(&type, 1))
        {
            return true;
        }
        if ((static_cast<uint8_t>(type) != 0x16 && static_cast<uint8_t>(type) != 0x17) ||
            !file.read(reinterpret_cast<char*>(&length), sizeof(length)))
        {
            return true;
        }
        if (static_cast<uint8_t>(type) == 0x16)
        {
            file.seekg(length, std::ios::cur);
            continue;
        }
        // far more than any game options section can hold
        if (length > 1024 * 1024)
        {
            return true;
        }
        section.resize(length);
        if (!file.read(section.data(), static_cast<std::streamsize>(length)))
        {
            section.clear();
        }
        return true;
    }
    return true;
}

bool ParseKrecFile(const std::filesystem::path& path, KrecData& outData, std::string* errorMessage)
{
    // opened by its wide path: player names in file names can be in any script
    std::string contents;
    if (!readWholeFile(path, contents))
    {
        return fail(errorMessage, "Cannot open recording file");
    }
    if (contents.size() < 272)
    {
        return fail(errorMessage, "Recording file is too short");
    }

    const std::vector<uint8_t> buffer(contents.begin(), contents.end());

    const std::string magic = readCStringField(buffer.data(), 4);
    const bool isKrc1 = (magic == "KRC1");
    const bool isKrc0 = (magic == "KRC0");
    if (!isKrc0 && !isKrc1)
    {
        return fail(errorMessage, "Recording file is not a supported KRC0/KRC1 file");
    }

    const size_t headerSize = isKrc1 ? 400 : 272;
    if (buffer.size() < headerSize)
    {
        return fail(errorMessage, "Recording file header is incomplete");
    }

    outData = {};
    outData.header.magic = magic;
    outData.header.appName = readCStringField(buffer.data() + 4, 128);
    outData.header.gameName = readCStringField(buffer.data() + 132, 128);
    memcpy(&outData.header.timestamp, buffer.data() + 260, sizeof(uint32_t));
    memcpy(&outData.header.playerNumber, buffer.data() + 264, sizeof(int32_t));
    memcpy(&outData.header.numPlayers, buffer.data() + 268, sizeof(int32_t));

    if (isKrc1)
    {
        for (int i = 0; i < 4; ++i)
        {
            outData.header.playerNames[static_cast<size_t>(i)] =
                readCStringField(buffer.data() + 272 + i * 32, 32);
        }
        // the flags byte, the last of the appName field (n02_client.h)
        outData.sessionControllers = (buffer[131] & 0x02) != 0;
    }

    int numPlayers = outData.header.numPlayers;
    if (numPlayers < 1)
    {
        numPlayers = 1;
    }
    if (numPlayers > 4)
    {
        numPlayers = 4;
    }

    const int bytesPerFrame = numPlayers * 4;
    bool inDelayPeriod = true;

    const uint8_t* scan = buffer.data() + headerSize;
    const uint8_t* end = buffer.data() + buffer.size();
    // Still ahead of the first input, chat line, port change and late
    // joiner's state: the only place the app's playback reads that state.
    bool leadRecords = true;

    while (scan + 1 < end)
    {
        const uint8_t type = *scan++;
        if (type == 0x12 || type == 0x14 || type == 0x08)
        {
            leadRecords = false;
        }

        if (type == 0x12)
        {
            if (scan + 2 > end)
            {
                break;
            }

            uint16_t recordLength = 0;
            memcpy(&recordLength, scan, sizeof(uint16_t));
            scan += 2;

            if (recordLength > 0)
            {
                if (scan + recordLength > end)
                {
                    break;
                }

                inDelayPeriod = false;
                outData.inputData.insert(outData.inputData.end(), scan, scan + recordLength);
                scan += recordLength;
            }
            else
            {
                if (inDelayPeriod)
                {
                    outData.delayFrames++;
                }
                outData.inputData.insert(outData.inputData.end(), bytesPerFrame, 0);
            }

            outData.totalInputFrames++;
        }
        else if (type == 0x14)
        {
            const std::string nick = readCStringField(scan, static_cast<size_t>(end - scan));
            scan += std::min(nick.size() + 1, static_cast<size_t>(end - scan));
            if (end - scan < 4)
            {
                break;
            }
            int32_t playerNumber = 0;
            memcpy(&playerNumber, scan, sizeof(int32_t));
            scan += 4;

            // a late joiner's record sets n02::KREC_PORT_JOINED in the player number
            constexpr int32_t kPortJoined = 0x100;
            // and one that moves the paks n02::KREC_PAK_MAP
            constexpr int32_t kPakMap = 0x10000;
            if ((playerNumber & kPakMap) != 0)
            {
                outData.pakMaps.push_back({outData.totalInputFrames, (playerNumber >> 8) & 0xff, playerNumber & 0xff});
                continue;
            }
            KrecPortChange change;
            change.record = outData.totalInputFrames;
            change.slot = playerNumber & ~kPortJoined;
            if (change.slot >= 1 && change.slot <= 4)
            {
                if ((playerNumber & kPortJoined) != 0)
                {
                    change.name = nick;
                }
                outData.portChanges.push_back(std::move(change));
            }
        }
        else if (type == 0x08)
        {
            KrecChatLine line;
            line.record = outData.totalInputFrames;
            line.nick = readCStringField(scan, static_cast<size_t>(end - scan));
            scan += std::min(line.nick.size() + 1, static_cast<size_t>(end - scan));
            line.message = readCStringField(scan, static_cast<size_t>(end - scan));
            scan += std::min(line.message.size() + 1, static_cast<size_t>(end - scan));
            outData.chat.push_back(std::move(line));
        }
        else if (type == 0x16 || type == 0x17 || type == 0x18 || type == 0x19 || type == 0x1C)
        {
            uint32_t length = 0;
            if (scan + 4 > end)
            {
                break;
            }
            memcpy(&length, scan, sizeof(uint32_t));
            scan += 4;
            if (static_cast<size_t>(end - scan) < length)
            {
                return fail(errorMessage, "The recording file is damaged");
            }
            (type == 0x16 ? outData.saveData : type == 0x17 ? outData.gameOptions
                : type == 0x18 ? outData.romSettings : type == 0x19 ? outData.gameFixes : outData.cheats)
                .assign(reinterpret_cast<const char*>(scan), length);
            scan += length;
        }
        else if (type == n02::KREC_CONTROLLERS_RECORD)
        {
            // the match's controllers, after the records above
            uint32_t length = 0;
            if (scan + 4 > end)
            {
                break;
            }
            memcpy(&length, scan, sizeof(uint32_t));
            scan += 4;
            if (static_cast<size_t>(end - scan) < length)
            {
                break;
            }
            outData.controllers.assign(reinterpret_cast<const char*>(scan), length);
            outData.sessionControllers = true;
            scan += length;
        }
        else if (type == n02::KREC_JOIN_STATE_RECORD && leadRecords)
        {
            // Playing the inputs without the state they follow would replay a
            // different game, so a damaged one fails the whole file. One
            // anywhere else (a second one, or one after the inputs began)
            // ends the replay there, as it ends the app's playback.
            leadRecords = false;
            uint32_t length = 0;
            uint32_t stateSize = 0;
            if (scan + 4 > end)
            {
                return fail(errorMessage, "The replay's game state is damaged");
            }
            memcpy(&length, scan, sizeof(uint32_t));
            scan += 4;
            if (static_cast<size_t>(end - scan) < length)
            {
                return fail(errorMessage, "The replay's game state is damaged");
            }
            outData.joinState.assign(reinterpret_cast<const char*>(scan), length);
            scan += length;
            if (!n02::krecJoinStateSize(outData.joinState, stateSize))
            {
                return fail(errorMessage, "The replay's game state is damaged");
            }
        }
        else
        {
            break;
        }
    }

    // As n02::playbackKnowsRomSettings(): KREC_HEADER_FLAG_ROM_SETTINGS in the
    // header's flags byte.
    outData.lobbyMatch = !outData.romSettings.empty() ||
        (isKrc1 && (buffer[131] & 0x01) != 0);

    if (outData.totalInputFrames <= 0)
    {
        return fail(errorMessage, "Recording file does not contain any input frames");
    }

    return true;
}

} // namespace KailleraExport
