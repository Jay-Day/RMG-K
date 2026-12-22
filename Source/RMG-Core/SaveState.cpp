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
#ifndef NOMINMAX
#define NOMINMAX
#endif // NOMINMAX
#include "Directories.hpp"
#include "GameOptions.hpp"
#include "RomSettings.hpp"
#include "RomHeader.hpp"
#include "SaveState.hpp"
#include "Emulation.hpp"
#include "Settings.hpp"
#include "Library.hpp"
#include "Error.hpp"
#include "rmgk_gekko.hpp"

#include "m64p/Api.hpp"

#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#include <zlib.h>

//
// Local Variables
//

static bool l_HasRollbackState = false;

static thread_local bool l_NetplayRefused = false;

// A save state asked for during a rollback match must not hold the game up
// for anyone. The emulation thread only copies the state of a frame into a
// buffer made here beforehand, the way a live replay keyframe is taken, once
// every player's input through that frame has arrived (see
// rmgk_gekko::request_user_save). Making the buffer, compressing and writing
// all happen on a thread of their own. One save at a time.
static constexpr auto kMatchSaveStateCooldown = std::chrono::seconds(10);

// rmgk_gekko hands over a full state behind a rollback header (savestates.c:
// 6 ints, magic 'RLBK'). A state file is the normal mupen64plus state that
// follows it: the 44-byte header, 16788244 bytes of machine state, the
// 1024-byte event queue, 4 bytes of TLB flags and the 4096-byte extra block.
// What the full state has past that (AI FIFO addresses, cartridge saves) a
// file doesn't carry.
static constexpr size_t kRollbackHeaderSize = 6 * sizeof(int);
static constexpr int kRollbackHeaderMagic = ('R' << 24) | ('L' << 16) | ('B' << 8) | 'K';
static constexpr int kRollbackFlagOmitTlbLut = 1 << 0;
static constexpr int kRollbackFlagRdramDelta = 1 << 6;
static constexpr int kRollbackFlagHasExtraRam = 1 << 7;
static constexpr size_t kStateFileSize = 44 + 16788244 + 1024 + 4 + 4096;
// Room for a full state with every kind of cartridge save, as for keyframes.
static constexpr size_t kMatchSaveCapacity = 17u * 1024u * 1024u;

struct l_MatchSaveState
{
    std::mutex mutex;
    std::condition_variable wake;
    bool writerStarted = false;
    // from the request until its file is written
    bool inFlight = false;
    bool haveLastRequest = false;
    std::chrono::steady_clock::time_point lastRequest;
    // where it goes: a file, or else a slot the writer finds the file of
    // before the state is taken
    std::filesystem::path path;
    int slot = -1;
    // the request waits for the writer to make the buffer and pass it on
    bool armPending = false;
    // the buffer between saves, kept so the next one needn't make it again
    std::vector<unsigned char> buffer;
    // handed over by the emulation thread
    bool taken = false;
    std::vector<unsigned char> state;
    int stateLen = 0;
    int frame = -1;
};

// never destroyed: its writer thread waits on it until the program ends
static l_MatchSaveState& l_MatchSave = *new l_MatchSaveState();

//
// Local Functions
//

// replaces all occurences of any chars in replace with c inside str
static void str_replace_chars(std::string& str, const std::string replace, const char c)
{
    for (size_t i = 0; i < str.size(); i++)
    {
        char str_char = str.at(i);
        if (replace.find(str_char) != std::string::npos)
        {
            str.at(i) = c;
        }
    }
}

// Writes the state behind the rollback header at data as a state file: gzip,
// like the core's own, into a file beside path that then replaces it, so a
// reader never sees half a file.
static bool write_match_state_file(const unsigned char* data, size_t len, const std::filesystem::path& path)
{
    if (data == nullptr || len < kRollbackHeaderSize + kStateFileSize)
    {
        return false;
    }

    int header[6];
    std::memcpy(header, data, sizeof(header));
    const unsigned char* state = data + kRollbackHeaderSize;
    if (header[0] != kRollbackHeaderMagic || header[1] != static_cast<int>(kRollbackHeaderSize) ||
        (header[4] & (kRollbackFlagOmitTlbLut | kRollbackFlagRdramDelta | kRollbackFlagHasExtraRam)) != 0 ||
        std::memcmp(state, "M64+SAVE", 8) != 0)
    {
        return false;
    }

    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);

    std::filesystem::path tempPath = path;
    tempPath += ".tmp";

    bool written = false;
    {
        std::ofstream file(tempPath, std::ios::binary | std::ios::trunc);
        z_stream stream = {};
        if (file.is_open() &&
            deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK)
        {
            std::vector<unsigned char> chunk(256 * 1024);
            stream.next_in = const_cast<Bytef*>(state);
            stream.avail_in = static_cast<uInt>(kStateFileSize);
            int ret = Z_OK;
            while (ret == Z_OK && file.good())
            {
                stream.next_out = chunk.data();
                stream.avail_out = static_cast<uInt>(chunk.size());
                ret = deflate(&stream, Z_FINISH);
                file.write(reinterpret_cast<const char*>(chunk.data()),
                           static_cast<std::streamsize>(chunk.size() - stream.avail_out));
            }
            deflateEnd(&stream);
            file.close();
            written = ret == Z_STREAM_END && !file.fail();
        }
    }

    if (written)
    {
#ifdef _WIN32
        written = MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
        std::filesystem::rename(tempPath, path, error);
        written = !error;
#endif // _WIN32
    }

    if (!written)
    {
        std::filesystem::remove(tempPath, error);
    }
    return written;
}

// On the emulation thread: the confirmed state of a match save, or (frame -1)
// the buffer back because the match ended first. Takes the bytes and returns.
static void match_save_taken(std::vector<unsigned char>& state, int len, int frame)
{
    {
        std::lock_guard<std::mutex> lock(l_MatchSave.mutex);
        l_MatchSave.state.swap(state);
        l_MatchSave.stateLen = len;
        l_MatchSave.frame = frame;
        l_MatchSave.taken = true;
    }
    l_MatchSave.wake.notify_one();
}

// The thread that makes the buffer for a match save, passes it to the
// emulation thread, and writes the state it gets back.
static void match_save_writer(void)
{
    std::unique_lock<std::mutex> lock(l_MatchSave.mutex);
    for (;;)
    {
        l_MatchSave.wake.wait(lock, [] { return l_MatchSave.armPending || l_MatchSave.taken; });

        if (l_MatchSave.armPending)
        {
            l_MatchSave.armPending = false;
            std::vector<unsigned char> buffer;
            buffer.swap(l_MatchSave.buffer);
            std::filesystem::path path = l_MatchSave.path;
            const int slot = l_MatchSave.slot;
            lock.unlock();

            // the slot's file now, while the ROM is surely still open
            const bool havePath = !path.empty() || CoreGetSaveStatePath(slot, path);
            // made and touched here, so the emulation thread writes into
            // memory that's already there
            if (havePath && buffer.size() < kMatchSaveCapacity)
            {
                buffer.assign(kMatchSaveCapacity, 0);
            }
            const bool armed = havePath && rmgk_gekko::request_user_save(buffer, match_save_taken);

            lock.lock();
            l_MatchSave.path = path;
            if (!armed)
            {
                // the match ended meanwhile
                l_MatchSave.buffer.swap(buffer);
                l_MatchSave.inFlight = false;
                lock.unlock();
                CoreSendStateCallback(CoreStateCallbackType::SaveStateSaved, 0);
                lock.lock();
            }
            continue;
        }

        l_MatchSave.taken = false;
        std::vector<unsigned char> state;
        state.swap(l_MatchSave.state);
        const int len = l_MatchSave.stateLen;
        const int frame = l_MatchSave.frame;
        const std::filesystem::path path = l_MatchSave.path;
        lock.unlock();

        const bool saved = frame >= 0 && len > 0 && static_cast<size_t>(len) <= state.size() &&
            write_match_state_file(state.data(), static_cast<size_t>(len), path);

        lock.lock();
        l_MatchSave.buffer.swap(state);
        l_MatchSave.inFlight = false;
        lock.unlock();
        CoreSendStateCallback(CoreStateCallbackType::SaveStateSaved, saved ? 1 : 0);
        lock.lock();
    }
}

// Seconds left until `last + cooldown`, rounded up, at least 1.
static int seconds_left(std::chrono::steady_clock::time_point last,
                        std::chrono::steady_clock::duration cooldown,
                        std::chrono::steady_clock::time_point now)
{
    const auto left = std::chrono::ceil<std::chrono::seconds>(last + cooldown - now).count();
    return left < 1 ? 1 : static_cast<int>(left);
}

// A state file has no room for the extra RAM a match's game options can use, so
// in such a match, or its replay, there are no save states.
static bool refuse_for_extra_ram(void)
{
    if (CoreGetNetplayExtraRam() == 0)
    {
        return false;
    }
    CoreSetError("save states can't be used with this match's game options");
    CoreRefuseNetplayRequest(CoreStateCallbackType::SaveStateRefused, -1);
    return true;
}

// A save state during a rollback match (see CoreSaveState), to a file or else
// to a slot. Only bookkeeping here: this can run on the emulation thread, from
// a controller hotkey.
static bool match_save_state(const std::filesystem::path& path, int slot)
{
    std::unique_lock<std::mutex> lock(l_MatchSave.mutex);
    const auto now = std::chrono::steady_clock::now();
    if (l_MatchSave.inFlight ||
        (l_MatchSave.haveLastRequest && now - l_MatchSave.lastRequest < kMatchSaveStateCooldown))
    {
        const int secondsLeft = l_MatchSave.inFlight ? 0 :
            seconds_left(l_MatchSave.lastRequest, kMatchSaveStateCooldown, now);
        lock.unlock();
        CoreRefuseNetplayRequest(CoreStateCallbackType::SaveStateRefused, secondsLeft);
        return false;
    }

    l_MatchSave.inFlight = true;
    l_MatchSave.haveLastRequest = true;
    l_MatchSave.lastRequest = now;
    l_MatchSave.path = path;
    l_MatchSave.slot = slot;
    l_MatchSave.armPending = true;
    if (!l_MatchSave.writerStarted)
    {
        // it lives as long as the program, mostly asleep
        std::thread(match_save_writer).detach();
        l_MatchSave.writerStarted = true;
    }
    l_MatchSave.wake.notify_one();
    return true;
}

//
// Exported Functions
//

CORE_EXPORT bool CoreSetSaveStateSlot(int slot)
{
    std::string error;
    m64p_error ret;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_CORE_STATE_SET, M64CORE_SAVESTATE_SLOT, &slot);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSetSaveStateSlot m64p::Core.DoCommand(M64CMD_CORE_STATE_SET, M64CORE_SAVESTATE_SLOT) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT int CoreGetSaveStateSlot(void)
{
    std::string error;
    m64p_error ret;
    int slot = -1;

    if (!m64p::Core.IsHooked())
    {
        return -1;
    }

    ret = m64p::Core.DoCommand(M64CMD_CORE_STATE_QUERY, M64CORE_SAVESTATE_SLOT, &slot);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreGetSaveStateSlot m64p::Core.DoCommand(M64CMD_CORE_STATE_QUERY, M64CORE_SAVESTATE_SLOT) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return slot;
}

CORE_EXPORT bool CoreIncreaseSaveStateSlot(void)
{
    std::string error;
    int slot;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    slot = CoreGetSaveStateSlot();
    if (slot >= 9)
    {
        error = "CoreIncreaseSaveStateSlot Failed: cannot increase save state slot!";
        CoreSetError(error);
        return false;
    }

    return CoreSetSaveStateSlot(slot + 1);
}

CORE_EXPORT bool CoreDecreaseSaveStateSlot(void)
{
    std::string error;
    int slot;

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    slot = CoreGetSaveStateSlot();
    if (slot <= 0)
    {
        error = "CoreDecreaseSaveStateSlot Failed: cannot decrease save state slot!";
        CoreSetError(error);
        return false;
    }

    return CoreSetSaveStateSlot(slot - 1);
}

CORE_EXPORT bool CoreGetSaveStatePath(CoreRomHeader header, CoreRomSettings settings, int slot, std::filesystem::path& path)
{
    // TODO: this should probably be an API function
    // in mupen64plus-core instead
    std::filesystem::path saveStatePath;
    std::filesystem::path oldSaveStatePath;
    std::string saveStateFileName;
    std::filesystem::path saveStateExtension;

    // retrieve save state directory
    saveStatePath = CoreGetSaveStateDirectory();
    saveStatePath += CORE_DIR_SEPERATOR_STR;

    // construct extension
    saveStateExtension = ".st";
    saveStateExtension += std::to_string(slot);

    // construct old save state path
    oldSaveStatePath = saveStatePath;
    oldSaveStatePath += settings.GoodName;
    oldSaveStatePath += saveStateExtension;

    // use old filename if it exists
    if (std::filesystem::is_regular_file(oldSaveStatePath))
    {
        path = oldSaveStatePath;
        return true;
    }

    // else use new filename
    int format = CoreSettingsGetIntValue(SettingsID::Core_SaveFileNameFormat);
    if (format == 0)
    {
        saveStatePath += header.Name;
        saveStatePath += saveStateExtension;
    }
    else
    {
        if (settings.GoodName.find("(unknown rom)") == std::string::npos)
        {
            if (settings.GoodName.size() < 32)
            {
                saveStatePath += settings.GoodName;
            }
            else
            {
                saveStatePath += settings.GoodName.substr(0, 32);
            }
        }
        else if (!header.Name.empty())
        {
            saveStatePath += header.Name;
        }
        else
        {
            saveStatePath += "unknown";
        }
        saveStatePath += "-";
        saveStatePath += settings.MD5.substr(0, 8);
        saveStatePath += saveStateExtension;
    }

    // retrieve filename from path
    saveStateFileName = saveStatePath.filename().string();

    // sanitize filename
    str_replace_chars(saveStateFileName, ":<>\"/\\|?*", '_');

    // replace filename in path
    saveStatePath.replace_filename(saveStateFileName);

    path = saveStatePath;
    return true;
}

CORE_EXPORT bool CoreGetSaveStatePath(int slot, std::filesystem::path& path)
{
    CoreRomHeader romHeader;
    CoreRomSettings romSettings;

    // attempt to retrieve the current
    // rom header and settings
    if (!CoreGetCurrentRomHeader(romHeader) ||
        !CoreGetCurrentRomSettings(romSettings))
    {
        return false;
    }

    return CoreGetSaveStatePath(romHeader, romSettings, slot, path);
}

CORE_EXPORT bool CoreSaveState(void)
{
    std::string error;
    m64p_error ret;

    CoreClearNetplayRefusal();

    if (!m64p::Core.IsHooked() || refuse_for_extra_ram())
    {
        return false;
    }

    if (rmgk_gekko::is_netplay_session_active())
    {
        const int slot = CoreGetSaveStateSlot();
        if (slot < 0)
        {
            return false;
        }
        return match_save_state({}, slot);
    }

    ret = m64p::Core.DoCommand(M64CMD_STATE_SAVE, 0, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSaveState: m64p::Core.DoCommand(M64CMD_STATE_SAVE) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreSaveState(std::filesystem::path file, CoreSaveStateType type)
{
    std::string error;
    m64p_error ret;

    CoreClearNetplayRefusal();

    if (!m64p::Core.IsHooked() || refuse_for_extra_ram())
    {
        return false;
    }

    if (rmgk_gekko::is_netplay_session_active())
    {
        if (type != CoreSaveStateType::Mupen64Plus)
        {
            // the core writes those on the emulation thread
            CoreSetError("CoreSaveState: Project64 save states can't be made during a match");
            return false;
        }
        return match_save_state(file, -1);
    }

    ret = m64p::Core.DoCommand(M64CMD_STATE_SAVE, static_cast<int>(type), const_cast<char*>(file.string().c_str()));
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSaveState: m64p::Core.DoCommand(M64CMD_STATE_SAVE) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreLoadSaveState(void)
{
    std::string error;
    m64p_error ret;

    CoreClearNetplayRefusal();

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    // every path ends here, controller hotkeys included
    if (CoreIsSynchronizedNetplayActive())
    {
        CoreSetError("CoreLoadSaveState: save states can't be loaded during netplay");
        return false;
    }

    if (refuse_for_extra_ram())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_STATE_LOAD, 0, nullptr);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreLoadSaveState: m64p::Core.DoCommand(M64CMD_STATE_LOAD) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreLoadSaveState(std::filesystem::path file)
{
    std::string error;
    m64p_error ret;

    CoreClearNetplayRefusal();

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    if (CoreIsSynchronizedNetplayActive())
    {
        CoreSetError("CoreLoadSaveState: save states can't be loaded during netplay");
        return false;
    }

    if (refuse_for_extra_ram())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_STATE_LOAD, 0, const_cast<char*>(file.string().c_str()));
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreLoadSaveState: m64p::Core.DoCommand(M64CMD_STATE_LOAD) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreSaveRollbackState(void)
{
    std::string error;
    m64p_error ret;
    static char memoryState[] = "MEMORY";

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_STATE_SAVE, static_cast<int>(CoreSaveStateType::Mupen64Plus), memoryState);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreSaveRollbackState: m64p::Core.DoCommand(M64CMD_STATE_SAVE) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }
    else
    {
        l_HasRollbackState = true;
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreLoadRollbackState(void)
{
    std::string error;
    m64p_error ret;
    static char memoryState[] = "MEMORY";

    if (!m64p::Core.IsHooked())
    {
        return false;
    }

    ret = m64p::Core.DoCommand(M64CMD_STATE_LOAD, 0, memoryState);
    if (ret != M64ERR_SUCCESS)
    {
        error = "CoreLoadRollbackState: m64p::Core.DoCommand(M64CMD_STATE_LOAD) Failed: ";
        error += m64p::Core.ErrorMessage(ret);
        CoreSetError(error);
    }

    return ret == M64ERR_SUCCESS;
}

CORE_EXPORT bool CoreHasRollbackState(void)
{
    return m64p::Core.IsHooked() && l_HasRollbackState;
}

CORE_EXPORT bool CoreNetplayRefusedLastRequest(void)
{
    return l_NetplayRefused;
}

void CoreClearNetplayRefusal(void)
{
    l_NetplayRefused = false;
}

void CoreRefuseNetplayRequest(CoreStateCallbackType type, int secondsLeft)
{
    l_NetplayRefused = true;
    CoreSendStateCallback(type, secondsLeft);
}
