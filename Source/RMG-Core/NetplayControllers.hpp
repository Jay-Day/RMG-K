#ifndef CORE_NETPLAYCONTROLLERS_HPP
#define CORE_NETPLAYCONTROLLERS_HPP

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

// The controllers of an online match, and of its replays and live replays:
// every PC emulates the same ones with the same paks, so the game gets the
// same answer to every controller and pak command everywhere, whatever each
// PC has. A memory pak starts blank (the same blank everywhere) and lives
// only as long as the match; a rumble pak drives the motor of the player's
// own controller, if it has one.
enum class CoreNetplayPak : uint8_t
{
    None   = 0,
    Memory = 1,
    Rumble = 2,
};

struct CoreNetplayControllers
{
    // The match's ports (1-4), its seats. The ports past them read as absent.
    int Ports = 0;
    // What each port has plugged in when the game starts. A port swap moves
    // the paks along with their players.
    std::array<CoreNetplayPak, 4> Paks{};
    // The ports with a player when the match starts, bit 0 for port 1. Only
    // those have a controller plugged in; a late joiner plugs theirs in and a
    // player who leaves unplugs it (CoreNetplayPortUnplugged). 0: every port
    // has one all along, with a player or not, as in matches with a client
    // from before this and in their replays.
    uint8_t PluggedPorts = 0;

    // Spelled out: RMG and the plugins include this header as C++17.
    bool operator==(const CoreNetplayControllers& other) const
    {
        return Ports == other.Ports && Paks == other.Paks && PluggedPorts == other.PluggedPorts;
    }
    bool operator!=(const CoreNetplayControllers& other) const
    {
        return !(*this == other);
    }
};

// The input of a port without a player, in a match with PluggedPorts: what
// GekkoNet gives a player who left from the frame everybody agreed on, what an
// empty seat always has, and what the replay's records hold for both. It's the
// two bits of a controller's answer that no button has (0x80 comes up only
// with L, R and Start held, 0x40 never), so no controller sends it, and a frame
// run before this PC knew that a player had left is run again.
constexpr uint32_t CoreNetplayPortUnplugged = 0x00C00000;

// Which ports the inputs of a frame have plugged in, bit 0 for port 1. The
// others' inputs become 0.
inline int CoreTakeNetplayPluggedPorts(uint32_t* inputs, int ports)
{
    int plugged = 0;
    for (int i = 0; i < ports && i < 4; i++)
    {
        if (inputs[i] == CoreNetplayPortUnplugged)
        {
            inputs[i] = 0;
        }
        else
        {
            plugged |= 1 << i;
        }
    }
    return plugged;
}

// The pak this PC's controller (0-3, its player in the input settings) brings
// to an online match, from what the player picked for it, no extra option:
//  - USB controller or keyboard: its profile's Pak (the game's own profile,
//    romMd5, when it has one), a Memory Pak also when the profile has none
//    set; a Transfer Pak goes as none
//  - raphnet adapter: the pak in the controller, as the plugin last found it
//    while no game ran (CorePluginsInputGetPak): a Controller Pak brings a
//    Memory Pak, anything else a Rumble Pak (also no pak, or not known: a
//    pad with its own rumble; the motor runs only for a real Rumble Pak)
//  - GameCube adapter: the player's own choice, a Rumble Pak or none (the one
//    the game sees offline too)
// A Memory Pak is the match's own blank one: no real pak's saves go in, and
// what the game saves to it ends with the match. The player's controller type
// (CoreGetInputPlayerTypes) picks the rule.
CoreNetplayPak CoreGetLocalNetplayPak(int controller, const std::string& romMd5);

// The match's host, before its table goes out (and a local session, before it
// runs): leaves out the paks the ROM database says file's game can't have
// (mupen64plus.ini's Mempak and Rumble), as offline play does. Every PC and
// replay then uses the table as given, so an edited database on one PC can't
// split it from the others. False when the file can't be read.
bool CoreApplyRomDatabaseToNetplayControllers(std::filesystem::path file, CoreNetplayControllers& controllers);

// The pre-match manifest's controllers section and a .krec's controllers
// record: 8 bytes (version 1, ports, a pak per port, the plugged ports, 1
// reserved). Deserializing refuses anything else. Clients from before
// PluggedPorts refuse any but 0 there, so they can't play a match or a replay
// that would go differently on them.
std::string CoreSerializeNetplayControllers(const CoreNetplayControllers& controllers);
bool CoreDeserializeNetplayControllers(const std::string& in, CoreNetplayControllers& controllers);

// Stages the controllers the next lobby match, late join or live replay runs
// with (from its manifest). Without any staged, a lobby match runs on each
// PC's input plugin as matches before these did. Offline, Kaillera server and
// direct games never use them.
void CoreSetNetplayControllers(const CoreNetplayControllers& controllers);
void CoreClearNetplayControllers(void);
bool CoreGetNetplayControllers(CoreNetplayControllers& controllers);

// The controllers the running emulation has, from when it starts until it
// ends. False when it runs on the input plugin's (offline, Kaillera server
// games, replays from before these).
bool CoreGetSessionControllers(CoreNetplayControllers& controllers);

#ifdef CORE_INTERNAL
// CoreApplyRomDatabaseToNetplayControllers for the open ROM.
bool CoreApplyRomDatabaseToOpenRomControllers(CoreNetplayControllers& controllers);
// CoreStartEmulation, before the session starts and the core runs: the core
// emulates these controllers in the run, or the input plugin's as always
// (nullopt). False when this core can't (then it runs on the input plugin's).
bool CoreApplySessionControllers(const std::optional<CoreNetplayControllers>& controllers);
// Bytes a rollback state needs for the session's memory paks, and the ports
// its paks are in, at most.
uint32_t CoreGetSessionMempakStateBytes(void);
// Emulation thread, between frames: which pak each port has, 2 bits per port
// from port 1's lowest: the port (0-3) the pak was in when the game started.
// The paks follow their players in a port swap; every PC must move them at
// the same frame. The map is -1 without session controllers.
int CoreGetSessionPakMap(void);
bool CoreSetSessionPakMap(int map);
// map with the paks of two ports (1-4) traded.
int CoreSwapPakMapPorts(int map, int portA, int portB);
// Emulation thread, from the callback that supplies a controller read's inputs:
// the ports with a controller plugged in from this read on
// (CoreTakeNetplayPluggedPorts). Every PC must change them at the same one.
void CoreSetSessionPluggedPorts(int ports);
// Bit per port: its rumble pak is on. 0 without session controllers.
int CoreGetSessionRumbleMask(void);
#endif // CORE_INTERNAL

#endif // CORE_NETPLAYCONTROLLERS_HPP
