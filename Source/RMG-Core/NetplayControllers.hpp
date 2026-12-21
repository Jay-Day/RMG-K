#ifndef CORE_NETPLAYCONTROLLERS_HPP
#define CORE_NETPLAYCONTROLLERS_HPP

#include <array>
#include <cstdint>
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
    // What each port has plugged in.
    std::array<CoreNetplayPak, 4> Paks{};

    // Spelled out: RMG and the plugins include this header as C++17.
    bool operator==(const CoreNetplayControllers& other) const
    {
        return Ports == other.Ports && Paks == other.Paks;
    }
    bool operator!=(const CoreNetplayControllers& other) const
    {
        return !(*this == other);
    }
};

// The pak this PC's controller (0-3, its player in the input settings) brings
// to an online match: a USB controller's profile pak (the game's own profile,
// romMd5, when it has one; a Transfer Pak goes as none), a Rumble Pak for a
// raphnet adapter player (its motor runs only when the controller's own pak
// is one), a GameCube adapter player's pak (a Rumble Pak or none, the one the
// game sees offline too).
CoreNetplayPak CoreGetLocalNetplayPak(int controller, const std::string& romMd5);

// The pre-match manifest's controllers section and a .krec's controllers
// record: 8 bytes (version 1, ports, a pak per port, 2 reserved).
// Deserializing refuses anything else.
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
// CoreStartEmulation, before the session starts and the core runs: the core
// emulates these controllers in the run, or the input plugin's as always
// (nullopt). False when this core can't (then it runs on the input plugin's).
bool CoreApplySessionControllers(const std::optional<CoreNetplayControllers>& controllers);
// Bytes a rollback state needs for the session's memory paks at most.
uint32_t CoreGetSessionMempakStateBytes(void);
// Bit per port: its rumble pak is on. 0 without session controllers.
int CoreGetSessionRumbleMask(void);
#endif // CORE_INTERNAL

#endif // CORE_NETPLAYCONTROLLERS_HPP
