/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "rmgk_statelog.hpp"
#include "rmgk_logwriter.hpp"
#include "rmgk_matchreport.hpp"

#include "Library.hpp"
#include "m64p/Api.hpp"

#include <algorithm>
#include <array>
#include <climits>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace
{
using HashFn = int (*)(const unsigned char*, int, unsigned long long*, int);
using NameFn = const char* (*)(int);
using KindFn = int (*)(int);

// The whole state's hash and the most parts the core has (state_hash.c).
constexpr int kMaxValues = 1 + 21 + 128 + 256;
constexpr int kKindMachine = 1;
// From here on kinds of memory: RDRAM, RSP and RDP, devices, saves.
constexpr int kKindMemory = 2;
constexpr int kMemoryKinds = 4;
constexpr int kDefaultEvery = 10;
// So many checks in a row with a difference in the machine part are a desync.
constexpr int kDesyncChecks = 3;
// So long after a difference, the checks that follow it have been compared.
constexpr int kSettledFrames = 120;
// So many frames without the other player's checksum: they don't check.
constexpr int kUncheckedFrames = 3;
constexpr size_t kMaxPending = 64;
constexpr uint32_t kSessionMarker = 0xffffffffu;

struct Record
{
    int count = 0;
    std::array<unsigned long long, kMaxValues> values{};
};

struct Player
{
    int streak = 0, streakStart = -1, firstMachine = -1, lastMachine = -1;
    bool open = false; // the report has the row's start, and not yet its end
    bool left = false; // their checks have ended, so an open row stays open
    int unchecked = 0;
    bool desync = false;
    int memoryChecks = 0, memoryFirst = -1, memoryLast = -1;
    int memoryKinds = 0; // bit 0: kKindMemory
};

HashFn l_Hash = nullptr;
NameFn l_Name = nullptr;
KindFn l_Kind = nullptr;
bool l_Active = false;
std::filesystem::path l_File;
int l_Every = kDefaultEvery;
int l_Epoch = -1; // -1 before the match's first session
bool l_HaveHeader = false;
std::map<int, Record> l_Pending; // hashed frames that can still change
Record l_Written;
bool l_HaveWritten = false;
int l_LastWritten = -1;
std::array<Player, 4> l_Players;
bool l_AnyDesync = false;
long long l_FramesWritten = 0, l_Hashes = 0, l_HashUs = 0, l_HashUsMax = 0, l_Failures = 0;

template <typename T>
void put(std::string& out, T value)
{
    out.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

// The file: "RMGKSTA1", u32 length and text (one "every N" line, then one
// "part <index> <kind> <name>" line per part). Then records, little-endian:
//   u32 frame, u16 n, n times (u16 part, u32 hash), for the parts whose hash
//   changed since the record before
//   u32 0xffffffff, u16 0, i32 epoch: a new session starts, in which the
//   first record has every part
void write_header(int parts)
{
    std::string text = "every " + std::to_string(l_Every) + "\n";
    for (int i = 0; i < parts; i++)
    {
        const char* name = l_Name(i);
        const int kind = l_Kind(i);
        text += "part " + std::to_string(i) +
            (kind == kKindMachine ? " machine " : kind >= kKindMemory ? " memory " : " ignored ") +
            (name != nullptr ? name : "?") + "\n";
    }
    std::string out = "RMGKSTA1";
    put<uint32_t>(out, static_cast<uint32_t>(text.size()));
    out += text;
    rmgk_logwriter::append(l_File, std::move(out), false);
    l_HaveHeader = true;
}

void write_record(int frame, const Record& record)
{
    std::string out;
    if (!l_HaveHeader)
    {
        write_header(record.count - 1);
    }
    if (!l_HaveWritten)
    {
        put<uint32_t>(out, kSessionMarker);
        put<uint16_t>(out, 0);
        put<int32_t>(out, l_Epoch);
    }
    std::string parts;
    uint16_t count = 0;
    for (int i = 1; i < record.count; i++)
    {
        if (!l_HaveWritten || i >= l_Written.count || record.values[i] != l_Written.values[i])
        {
            put<uint16_t>(parts, static_cast<uint16_t>(i - 1));
            put<uint32_t>(parts, static_cast<uint32_t>(record.values[i]));
            count++;
        }
    }
    put<uint32_t>(out, static_cast<uint32_t>(frame));
    put<uint16_t>(out, count);
    out += parts;
    rmgk_logwriter::append(l_File, std::move(out), false);
    l_Written = record;
    l_HaveWritten = true;
    l_LastWritten = frame;
    l_FramesWritten++;
}

void mix(std::uint64_t& hash, std::uint64_t value)
{
    hash = (hash ^ value) * 0xbf58476d1ce4e5b9ull;
    hash ^= hash >> 31;
}

// 16 bits for the machine, then 4 for each kind of memory. The frame is in
// them, so a difference that stays can't hide behind equal bits for long.
unsigned int make_checksum(int frame, const Record& record)
{
    std::array<std::uint64_t, 1 + kMemoryKinds> hashes{};
    for (std::uint64_t& hash : hashes)
    {
        mix(hash, 0x9e3779b97f4a7c15ull + static_cast<std::uint64_t>(frame));
    }
    for (int i = 1; i < record.count; i++)
    {
        const int kind = l_Kind(i - 1);
        if (kind >= kKindMachine && kind < kKindMemory + kMemoryKinds)
        {
            mix(hashes[static_cast<size_t>(kind - kKindMachine)], record.values[i]);
        }
    }
    unsigned int checksum = static_cast<unsigned int>(hashes[0] >> 48) << 16;
    for (int i = 0; i < kMemoryKinds; i++)
    {
        checksum |= static_cast<unsigned int>(hashes[static_cast<size_t>(1 + i)] >> 60) << (4 * i);
    }
    return checksum != 0 ? checksum : 1u;
}

std::string player_event(int player, std::initializer_list<int> values)
{
    std::string text = std::to_string(std::max(0, l_Epoch)) + " " + std::to_string(player);
    for (const int value : values)
    {
        text += " " + std::to_string(value);
    }
    return text;
}

// The checks after a row of differences too short for a desync were equal.
void end_row(int port, Player& player)
{
    if (player.open)
    {
        player.open = false;
        rmgk_matchreport::event("difference_over", player_event(port, {player.streakStart}));
    }
}

// A port belongs to one player for a session, so its counters do too.
void end_session()
{
    rmgk_statelog::on_confirmed(INT_MAX);
    for (size_t i = 0; i < l_Players.size(); i++)
    {
        const Player& player = l_Players[i];
        const int port = static_cast<int>(i) + 1;
        if (player.desync)
        {
            rmgk_matchreport::event("desync_last", player_event(port, {player.lastMachine}));
        }
        if (player.memoryChecks > 0)
        {
            rmgk_matchreport::event("memory_difference",
                player_event(port, {player.memoryFirst, player.memoryLast, player.memoryChecks, player.memoryKinds}));
        }
    }
    l_Players = {};
    l_HaveWritten = false;
    l_LastWritten = -1;
}
} // namespace

void rmgk_statelog::begin(const std::filesystem::path& file)
{
    l_Active = false;
    const CoreLibraryHandle core = static_cast<CoreLibraryHandle>(m64p::Core.GetHandle());
    l_Hash = reinterpret_cast<HashFn>(reinterpret_cast<void*>(CoreGetLibrarySymbol(core, "RmgkStateHash")));
    l_Name = reinterpret_cast<NameFn>(reinterpret_cast<void*>(CoreGetLibrarySymbol(core, "RmgkStateHashSectionName")));
    l_Kind = reinterpret_cast<KindFn>(reinterpret_cast<void*>(CoreGetLibrarySymbol(core, "RmgkStateHashSectionKind")));
    if (l_Hash == nullptr || l_Name == nullptr || l_Kind == nullptr)
    {
        return;
    }
    // For developers. Players with different values have few frames, or none,
    // that both check.
    const char* every = std::getenv("RMGK_DESYNC_LOG_EVERY");
    l_Every = every != nullptr ? std::max(1, std::atoi(every)) : kDefaultEvery;
    l_File = file;
    l_Epoch = -1;
    l_HaveHeader = false;
    l_HaveWritten = false;
    l_LastWritten = -1;
    l_Pending.clear();
    l_Players = {};
    l_AnyDesync = false;
    l_FramesWritten = l_Hashes = l_HashUs = l_HashUsMax = l_Failures = 0;
    l_Active = true;
}

void rmgk_statelog::end()
{
    if (!l_Active)
    {
        return;
    }
    // What isn't final by now never will be.
    l_Pending.clear();
    end_session();
    l_Active = false;
    rmgk_matchreport::event("state_checks", std::to_string(l_FramesWritten) + " " + std::to_string(l_Hashes) + " " +
        std::to_string(l_Hashes > 0 ? l_HashUs / l_Hashes : 0) + " " + std::to_string(l_HashUsMax) + " " +
        std::to_string(l_Failures));
    rmgk_logwriter::close(l_File);
}

bool rmgk_statelog::active()
{
    return l_Active;
}

bool rmgk_statelog::wants_frame(int frame)
{
    return l_Active && frame >= 0 && frame % l_Every == 0;
}

void rmgk_statelog::next_session(int epoch)
{
    if (!l_Active)
    {
        return;
    }
    if (l_Epoch >= 0)
    {
        end_session();
    }
    l_Epoch = epoch;
}

void rmgk_statelog::on_save(int epoch, int frame, const unsigned char* state, unsigned int len, unsigned int* checksum)
{
    if (!wants_frame(frame) || state == nullptr || len == 0)
    {
        return;
    }
    epoch = std::max(0, epoch); // a direct connection has none
    if (epoch != l_Epoch)
    {
        next_session(epoch);
    }
    const auto begin = std::chrono::steady_clock::now();
    if (l_Pending.size() >= kMaxPending)
    {
        l_Pending.erase(l_Pending.begin());
    }
    Record& record = l_Pending[frame];
    record.count = l_Hash(state, static_cast<int>(len), record.values.data(), kMaxValues);
    if (record.count <= 1)
    {
        l_Pending.erase(frame);
        l_Failures++;
        return;
    }
    if (checksum != nullptr)
    {
        *checksum = make_checksum(frame, record);
    }
    const long long us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - begin).count();
    l_Hashes++;
    l_HashUs += us;
    l_HashUsMax = std::max(l_HashUsMax, us);
}

void rmgk_statelog::on_confirmed(int frame)
{
    while (l_Active && !l_Pending.empty() && l_Pending.begin()->first <= frame)
    {
        const auto it = l_Pending.begin();
        if (it->first > l_LastWritten)
        {
            write_record(it->first, it->second);
        }
        l_Pending.erase(it);
    }
    for (size_t i = 0; l_Active && frame != INT_MAX && i < l_Players.size(); i++)
    {
        if (l_Players[i].open && !l_Players[i].left && frame - l_Players[i].lastMachine > kSettledFrames)
        {
            end_row(static_cast<int>(i) + 1, l_Players[i]);
        }
    }
}

void rmgk_statelog::on_left(int port)
{
    if (l_Active && port >= 1 && port <= static_cast<int>(l_Players.size()))
    {
        l_Players[static_cast<size_t>(port - 1)].left = true;
    }
}

bool rmgk_statelog::only_memory(unsigned int local, unsigned int remote)
{
    return (local >> 16) == (remote >> 16);
}

bool rmgk_statelog::on_difference(int port, int frame, unsigned int local, unsigned int remote)
{
    if (!l_Active || port < 1 || port > static_cast<int>(l_Players.size()) || local == 0)
    {
        return false;
    }
    Player& player = l_Players[static_cast<size_t>(port - 1)];
    if (remote == 0)
    {
        if (++player.unchecked == kUncheckedFrames)
        {
            rmgk_matchreport::event("unchecked", player_event(port, {}));
        }
        return false;
    }
    if (only_memory(local, remote))
    {
        if (player.memoryChecks++ == 0)
        {
            player.memoryFirst = frame;
        }
        player.memoryLast = frame;
        for (int i = 0; i < kMemoryKinds; i++)
        {
            player.memoryKinds |= (((local ^ remote) >> (4 * i)) & 0xf) != 0 ? 1 << i : 0;
        }
        return false;
    }

    // Equal checksums are not reported, so a gap ends the row.
    if (player.streak == 0 || frame != player.lastMachine + l_Every)
    {
        end_row(port, player);
        player.streak = 0;
        player.streakStart = frame;
    }
    player.streak++;
    player.firstMachine = player.firstMachine < 0 ? frame : player.firstMachine;
    player.lastMachine = frame;
    if (player.desync)
    {
        return false;
    }
    if (player.streak < kDesyncChecks)
    {
        // Noted at once: the match can end or crash before the row is long enough.
        if (player.streak == 1)
        {
            player.open = true;
            rmgk_matchreport::event("difference", player_event(port, {frame}) + " " + rmgk_matchreport::clock_text());
        }
        return false;
    }
    player.desync = true;
    player.open = false;
    rmgk_matchreport::event("desync", player_event(port, {player.streakStart}) + " " +
        rmgk_matchreport::clock_text());
    // Right after a desync some checks can still be equal.
    if (player.firstMachine < player.streakStart)
    {
        rmgk_matchreport::event("desync_first", player_event(port, {player.firstMachine}));
    }
    const bool first = !l_AnyDesync;
    l_AnyDesync = true;
    return first;
}
