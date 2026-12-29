/*
 * Game fixes: small patches to a game's own code that take out a bug: one
 * that makes the game run differently from PC to PC (on different plugins,
 * say), so a match or replay stays in sync, or a glaring mistake in a ROM
 * hack's release that its next one fixes. Unlike game options, nobody picks
 * them: they're on by default (SettingsID::Core_GameFixes), offline and in
 * the lobby matches this PC hosts. A synced session (lobby match, late join,
 * live replay, replay) applies only the fixes its match was played with,
 * whatever this PC's setting, so old replays still play as they did.
 *
 * A fix finds its place in the ROM by the code there, so it covers a game's
 * releases and the hacks built on them, or is for one release only and checks
 * every word it changes. A fix whose code isn't there does nothing.
 */
#ifndef CORE_GAMEFIXES_HPP
#define CORE_GAMEFIXES_HPP

#include "GameOptions.hpp"
#include "RomHeader.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// A fix's bit is its id, and it's stable: matches, replays (.krec) and match
// recordings (.rmgr) name a fix by it. Once a fix is released, never change
// the patches it makes and never reuse its bit. To change a fix, add a new one
// under the next free bit and keep the old one, so that what was played with
// it still plays the same; new matches then use only the new one. A fix may be
// extended to ROMs it didn't cover before. (Game options have the same rule:
// "Changing an option" in Data/GameOptions/README.md.)

// Super Smash Bros. 64's VS character select screen looks up each player's
// controller in the game's list of connected ones, reading until a -1. With
// four controllers the list has no -1, so the search runs on through the
// controller state after it until some byte is 0xFF. How long that takes
// (and what it writes) changes with memory the game doesn't mean to read, so
// PCs drift apart. The fix ends the search at the game's controller count:
// with fewer than four controllers it runs exactly as before, instruction for
// instruction. The US and Japanese releases, Smash Remix (+EXTRA) and 19XX.
constexpr uint32_t CoreGameFixSmashControllerScan = 1u << 0;

// Two for Smash Remix 2.0.1 alone, for mistakes that 2.0.2 is planned to fix.
// Their source is GameFixes/smash-remix-2.0.1.asm.
//
// DK's cargo pick-up damage never went stale: Remix's hook passed the staling
// lookup a leftover register instead of the attack. (Marina's cargo shares the
// code, so hers does too.)
constexpr uint32_t CoreGameFixRemixCargoStale = 1u << 1;
// Where Remix's Japanese characters and rules aren't what the Japanese
// release has. With the Shield Stun: Japanese setting: shield stun and the
// rebound of two grounded attacks that clank. The Japanese characters: Link's
// down smash and up air hitboxes and Spin Attack hit sound, Fox's rapid jab
// hit sound, Ness's PSI Magnet box and landing lag after PK Thunder 2
// bounces, the lifetime of Pikachu's Thunder Jolt once reflected, and the
// damage of an item any of them reflects. Nothing else in the game changes.
constexpr uint32_t CoreGameFixRemixJapanese = 1u << 2;

// Every fix this version has. A match or replay with any other is refused.
constexpr uint32_t CoreGameFixesAll =
    CoreGameFixSmashControllerScan | CoreGameFixRemixCargoStale | CoreGameFixRemixJapanese;

struct CoreGameFix
{
    // one of the CoreGameFix* bits
    uint32_t Id = 0;
    // where the code it fixes starts in the ROM (.z64 byte order)
    uint32_t Offset = 0;
    // its ROM patches, offsets in .z64 byte order, with the bytes each expects
    std::vector<CoreGameOptionPatch> Patches;
};

// The fixes among `fixes` that have their place in this ROM image (the file's
// bytes, in .z64, .v64 or .n64 order), with their patches. Only a game whose
// header CoreGameFixesForHeader names gets searched. A fix whose code is in
// the ROM more than once comes once for each copy.
std::vector<CoreGameFix> CoreFindGameFixes(const void* image, size_t size, uint32_t fixes);

// The same for a ROM file (any format the emulator opens). Empty when the
// file can't be read or isn't a cartridge ROM.
std::vector<CoreGameFix> CoreFindGameFixes(const std::filesystem::path& rom, uint32_t fixes);

// The fixes that may have a place in a game with this header (its GameID, CRC1
// and CRC2). By ID, the same first filter Smash 64's camera smoothing and
// volumes use (cartridge ID "AL": Super Smash Bros. and hacks that keep its
// header), and the fixes for one release by its CRCs too. 0 for other games.
uint32_t CoreGameFixesForHeader(const CoreRomHeader& header);

// The fixes this PC turns on offline and asks for in the lobby matches it
// hosts: CoreGameFixesAll, or 0 with SettingsID::Core_GameFixes off.
uint32_t CoreGetGameFixesSetting(void);

// What a match on this ROM file asks for when this PC hosts it: the fixes
// the setting turns on that may have a place in the game (by its cached
// header). Every player in the match plays with them, whatever their setting.
uint32_t CoreGetHostGameFixes(const std::filesystem::path& rom);

// Stages the fixes the next synced session (lobby match, late join, live
// replay, replay) plays with: its match's, from the pre-match manifest or the
// replay file. 0 until staged, and after a clear. Offline sessions go by the
// setting instead, and Kaillera server and direct games use none.
void CoreSetNetplayGameFixes(uint32_t fixes);
void CoreClearNetplayGameFixes(void);
uint32_t CoreGetNetplayGameFixes(void);

// The game fixes section of the pre-match manifest and a .krec's game fixes
// record ("RMGKFIX1" and a u32 of fix bits, little-endian). A section with a
// fix this version doesn't have is refused, with a message for a replay's
// record when replay is set: playing on without it would drift.
std::string CoreSerializeNetplayGameFixes(uint32_t fixes);
bool CoreDeserializeNetplayGameFixes(const std::string& in, uint32_t& fixes, bool replay = false);

#ifdef CORE_INTERNAL
// CoreOpenRom, with a cartridge open: finds the fixes the open ROM has a place
// for in the bytes it opened (image), before anything patches them. A disk
// (image null) has none.
void CoreFindOpenRomGameFixes(const void* image, size_t size);

// CoreStartEmulation, after the game options patched the ROM and before it
// runs: patches it with the fixes the session plays with (offline: the
// setting's; synced: the staged ones; other netplay: none), each one only
// where the ROM still has the code it expects. Logs each fix it applies.
void CoreApplyGameFixes(bool offline, bool synced);

struct CoreAppliedGameFix
{
    // one of the CoreGameFix* bits
    uint32_t Id = 0;
    // CoreHashGameOptionPatches of the patches it made, in every copy of the
    // code it fixes
    uint64_t Hash = 0;
};

// The fixes the last CoreApplyGameFixes put in the open ROM, by Id.
std::vector<CoreAppliedGameFix> CoreGetAppliedGameFixes(void);
#endif // CORE_INTERNAL

#endif // CORE_GAMEFIXES_HPP
