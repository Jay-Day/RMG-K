/*
 * Netplay game options: per-game choices a rollback match's host can turn on
 * (say, "Vanilla CSS" for Smash Remix). Each is a set of ROM patches that
 * every player, late joiner, live viewer and replay applies to the game before
 * it boots. Packs of them are JSON files in Data/GameOptions, keyed by ROM
 * MD5, and every client needs the pack: a match and its replay carry only the
 * option ids (with a stage list's share code and a hash of the patches), and
 * each client makes the patches from its own pack and ROM.
 *
 * So an option id's patches never change once released. A changed option
 * gets a new id, and the old one stays in the pack, "retired", so that
 * replays recorded with it still play.
 *
 * Packs in the user's config folder are custom: their option and preset ids
 * start with "custom-" (shipped packs' never do), and they can't replace a
 * shipped pack. Everyone in a match with a custom option needs the same file.
 */
#ifndef CORE_GAMEOPTIONS_HPP
#define CORE_GAMEOPTIONS_HPP

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

// What one match may carry. Received manifests are held to the same limits.
constexpr int CoreGameOptionsMaxOptions = 16;
// A room's limit while someone in it is on a client that doesn't say its own
// (the lobby's HELLO gameOptionsMax).
constexpr int CoreGameOptionsLegacyMaxOptions = 8;
constexpr int CoreGameOptionMaxPatches = 256;
constexpr size_t CoreGameOptionsMaxPatchBytes = 64 * 1024;
constexpr size_t CoreGameOptionMaxIdLength = 32;
constexpr size_t CoreGameOptionMaxLabelLength = 256;
// A stage list's share code is at most 223 characters (85 stages).
constexpr size_t CoreGameOptionMaxParamLength = 256;
// The most RAM past 8 MB options may use (the core's own limit too), in whole
// 4 KB pages.
constexpr uint32_t CoreGameOptionsMaxExtraRam = 0x100000;

struct CoreGameOptionPatch
{
    // ROM file offset, counting bytes in .z64 (big-endian) order.
    uint32_t Offset = 0;
    std::vector<uint8_t> Bytes;
    // The unpatched ROM's bytes there, as many as Bytes, checked before
    // patching.
    std::vector<uint8_t> Expect;

    // Spelled out: RMG builds this header as C++17 on Linux.
    bool operator==(const CoreGameOptionPatch& other) const
    {
        return Offset == other.Offset && Bytes == other.Bytes && Expect == other.Expect;
    }
};

struct CoreNetplayGameOption
{
    // [a-z0-9-], 1 to 32 characters.
    std::string Id;
    // English: what a client without the option calls it when it refuses.
    std::string Label;
    // What the host picked for an option that takes a choice: a stage list
    // option's share code, as CoreEncodeStageList writes it. Empty for others.
    std::string Param;
    // CoreHashGameOptionPatches of the option as the host's pack made it.
    uint64_t Hash = 0;
    // The patches this client's pack makes: empty until resolved
    // (CoreResolveGameOptions on the host, CoreResolveNetplayGameOptions for
    // everyone else). Never carried in a match or replay.
    std::vector<CoreGameOptionPatch> Patches;

    bool operator==(const CoreNetplayGameOption& other) const
    {
        return Id == other.Id && Label == other.Label && Param == other.Param && Hash == other.Hash &&
            Patches == other.Patches;
    }
};

// The game options a match is played with.
struct CoreNetplayGameOptions
{
    std::vector<CoreNetplayGameOption> Options;
    // Bytes of RAM the match's game gets past the N64's 8 MB, from 0x80800000
    // up: the most any of its options uses (pack "extraRam"). Nearly always 0.
    // Set from this client's pack along with the patches, and like them never
    // carried in a match or replay.
    uint32_t ExtraRam = 0;

    bool IsEmpty(void) const;
    size_t TotalPatchBytes(void) const;

    bool operator==(const CoreNetplayGameOptions& other) const
    {
        return Options == other.Options && ExtraRam == other.ExtraRam;
    }
};

// An id that named an option before (pack "aliases" on the option, or a
// retired option whose "replacedBy" names this one): a choice remembered by
// it, such as a saved set or the last room's settings, turns this option on
// instead, with the list of one of its stage list presets when it takes a
// list, and the options in With. A room's option ids are never read as
// aliases.
struct CoreGameOptionAlias
{
    std::string Id;
    // The id of one of the option's stage list presets (CoreStageListInfo::
    // Presets): always set for an option that takes a list, else empty.
    std::string StageListPreset;
    // Other options it turns on too, in pack order.
    std::vector<std::string> With;
};

// An option a pack offers for a ROM. Retired options (pack "retired": true)
// are never offered: they only resolve for a match or replay that has them.
struct CoreGameOptionInfo
{
    std::string Id;
    // In the language asked for when the pack has it, else English.
    std::string Label;
    std::string Description;
    std::string EnglishLabel;
    std::string EnglishDescription;
    // The pack it's from, and the pack's name for the game.
    std::string PackId;
    std::string Game;
    // The id of the group it's listed under (CoreGetGameOptionGroups), or
    // empty for none.
    std::string Group;
    // Options that must be on with it, and options that can't be on with it,
    // by id. Both only name options offered for the same ROM. Conflicts go
    // both ways: an option lists the ones that name it too.
    std::vector<std::string> Requires;
    std::vector<std::string> Conflicts;
    // The option only works as meant from a blank save (pack "saveData":
    // "blank"), say because the game reads the settings it changes from save
    // data: while it's on, a room's matches start without save data, whatever
    // save the host picked.
    bool NeedsBlankSave = false;
    // The option is made from a list of stages the host picks (pack
    // "stageList", see StageList.hpp), carried as its share code: it only
    // resolves with one. A preset turns it on with one of its stage list
    // presets (CoreGameOptionPresetInfo::Lists).
    bool StageList = false;
    // Never listed, counted or named to players (pack "hidden": true), but
    // applied like any other when a match has it: for rules a preset, an
    // alias or the lobby turns on, such as forcing Team Battle in ranked.
    bool Hidden = false;
    // The ids it stood in for before, valid ones only (none names an option
    // that's offered).
    std::vector<CoreGameOptionAlias> Aliases;
};

// A heading a pack sorts its options under ("Characters", "Stages").
struct CoreGameOptionGroupInfo
{
    std::string Id;
    // In the language asked for when the pack has it, else English.
    std::string Label;
    std::string EnglishLabel;
};

// Options a preset turns on as well once a match has this many players.
struct CoreGameOptionPresetExtra
{
    // 2 to 4. Every seated player counts, players on the same PC too.
    int MinPlayers = 0;
    // In pack order; none of them is among the preset's own Options.
    std::vector<std::string> Options;
    // What they do, in the language asked for when the pack has it, else
    // English: the end of "With 4 players in the match, <preset> ...", or
    // empty when the pack has none (the options' labels say it then).
    std::string Description;
};

// A named set of a pack's options ("Vanilla Tournament").
struct CoreGameOptionPresetInfo
{
    // [a-z0-9-], 1 to 32 characters, like an option id.
    std::string Id;
    // In the language asked for when the pack has it, else English.
    std::string Label;
    std::string Description;
    std::string EnglishLabel;
    std::string EnglishDescription;
    // The ids of the options it turns on, in pack order: at least one, and a
    // set CoreResolveGameOptions takes.
    std::vector<std::string> Options;
    // The share code of each stage list option among Options, from the
    // stage list preset the pack names for it: option id -> code.
    std::map<std::string, std::string> Lists;
    // What it adds with more players, fewest players first. The options with
    // every entry up to a match's player count added are a set
    // CoreResolveGameOptions takes too. A room on the preset still shows only
    // Options; the host's client adds these when the match starts.
    std::vector<CoreGameOptionPresetExtra> WithPlayers;
    // Ids the preset had before: a choice remembered by one of them is this
    // preset now. A room's preset id is never looked up by them.
    std::vector<std::string> Aliases;
    std::string PackId;
    // One of the lobby server's rulesets (CoreSetGameOptionRulesets) rather
    // than the pack's own. Its Lists may hold any list the stage list option
    // takes, not only one of its preset lists.
    bool Server = false;
    // Not offered, only known: a pack's preset the lobby server hides,
    // replaces with a ruleset of the same id or has a ruleset with the same
    // options for, or a ruleset of the server's it took back or changed since
    // the connection began. A room on one keeps its name and what it adds
    // with more players. Never picked, matched to a set of options or
    // looked up by an alias.
    bool Withdrawn = false;
};

// Reads the game options packs again: <shared data>/GameOptions/*.json, then
// the custom ones in <user config>/GameOptions/*.json. A custom pack with a
// shipped pack's id is skipped, and so are option and preset ids that don't
// fit their pack (custom ones start with "custom-", shipped ones don't).
// Malformed packs and options are skipped and logged. The first query below
// loads them; this picks up changed files. UI thread.
void CoreReloadGameOptionPacks(void);

// The options the packs offer for the ROM with this MD5, in pack order.
// language is like "ja_JP" or "ja"; empty or one a pack lacks gives English.
// UI thread.
std::vector<CoreGameOptionInfo> CoreGetGameOptions(const std::string& romMd5, const std::string& language = std::string());

// The groups the packs list this ROM's options under, in pack order. An
// option whose Group isn't among them has none. UI thread.
std::vector<CoreGameOptionGroupInfo> CoreGetGameOptionGroups(const std::string& romMd5, const std::string& language = std::string());

// The presets offered for this ROM: the lobby server's rulesets for its packs
// in the server's order, then the packs' presets in pack order without the
// ones the server hides or replaces; then the Withdrawn ones. Each names only
// options CoreGetGameOptions offers (in WithPlayers too), and no two offered
// ones have the same Options and Lists. UI thread.
std::vector<CoreGameOptionPresetInfo> CoreGetGameOptionPresets(const std::string& romMd5, const std::string& language = std::string());

// The lobby server's rulesets: presets for a shipped pack's game it adds,
// changes and takes back while it runs, as its GAME_RULESETS message's data
// (JSON): { "rulesets": [ { "id", "game" (a pack id), "label",
// "description", "translations", "options", "stageLists", "withPlayers" } ],
// "hidden": [ { "game", "id" } ] }. A ruleset is a pack preset in all but
// two things: stageLists may give an option a stage list's share code
// ("STG-...") instead of one of its preset lists, and an option id the pack
// has retired for another, or as an alias, names that option. One with the
// id of the pack's own preset replaces it; "hidden" names pack presets not
// to offer. Rulesets this client's packs can't use (an option they don't
// have, a set the pack's rules don't allow, a code their stage list can't
// read) are left out and logged, once per set; so is anything else that
// doesn't fit. Each call replaces the last set, and what it no longer has is
// Withdrawn, also when it has none (empty arrays); an empty string (no lobby)
// drops the set and the ones taken back before. Read again with the packs
// (CoreReloadGameOptionPacks). UI thread.
void CoreSetGameOptionRulesets(const std::string& json);

// The host's side: resolves the chosen option ids into what a match carries
// (each option with its patches, its stage list's code in Param and Hash) and
// the ExtraRam they use, checking every patch against the ROM file at rom (any
// format the emulator opens). Fails, with CoreGetError() saying why, for an id
// the ROM isn't offered (a retired one resolves), an option whose bytes don't
// match this ROM, options that change the same bytes or conflict, or an option
// without one it requires. No ids resolve to no options. UI thread.
bool CoreResolveGameOptions(const std::filesystem::path& rom, const std::string& romMd5,
                            const std::vector<std::string>& ids, CoreNetplayGameOptions& options);

// The same, with each stage list option's list: option id -> share code. An
// option that takes a list fails without a valid one; others ignore theirs.
bool CoreResolveGameOptions(const std::filesystem::path& rom, const std::string& romMd5,
                            const std::vector<std::string>& ids, const std::map<std::string, std::string>& lists,
                            CoreNetplayGameOptions& options);

// Everyone else's side: gives each option that came as an id (no Patches)
// its patches from this client's packs for the ROM with this MD5, a stage
// list option's from its Param, with the expect bytes the core checks when
// it patches, and sets ExtraRam to what they use. Fails, with CoreGetError()
// naming the option by its Label, when no pack here has the id, can't read its
// stage list code, or makes an option whose hash isn't the Hash it came with
// (the packs differ). replay says whose options they are in that message: a
// replay's, else the host's. Options resolved already stay as they are. Any
// thread.
bool CoreResolveNetplayGameOptions(const std::string& romMd5, CoreNetplayGameOptions& options, bool replay);

// The hash a match carries for an option's patches: 64-bit FNV-1a over each
// patch, by offset, as its offset and length (u32 little-endian) and bytes,
// then the option's extraRam (u32 little-endian) unless it's 0.
uint64_t CoreHashGameOptionPatches(const std::vector<CoreGameOptionPatch>& patches, uint32_t extraRam);

// Stages the game options the next synced session (rollback match, late
// join, live replay, replay) patches its ROM with, resolved or not: the
// session resolves any that aren't against its ROM when it starts. Offline
// and Kaillera server games never use them. Valid from staging until the
// next stage or clear.
void CoreSetNetplayGameOptions(const CoreNetplayGameOptions& options);

// Drops the staged game options.
void CoreClearNetplayGameOptions(void);

// The staged game options: what a match that was just synced, or is running,
// is played with.
const CoreNetplayGameOptions& CoreGetNetplayGameOptions(void);

// The game options section of the pre-match manifest and of a .krec's game
// options record ("RMGKGOP2"): per option its id, label, Param and Hash, no
// patches. Deserializing holds the data to the limits above and refuses
// anything else, with a message for a replay's record when replay is set; a
// test version of RMG-K's section gets a message of its own. A deserialized
// option has no patches until CoreResolveNetplayGameOptions.
bool CoreSerializeNetplayGameOptions(const CoreNetplayGameOptions& options, std::string& out);
bool CoreDeserializeNetplayGameOptions(const std::string& in, CoreNetplayGameOptions& options, bool replay = false);

// The bytes of RAM past 8 MB the session that started last has: its options'
// ExtraRam, or 0. Any thread.
uint32_t CoreGetNetplayExtraRam(void);

#ifdef CORE_INTERNAL
// CoreStartEmulation, with the ROM open, the plugins attached and the ROM's
// settings applied, before it runs: patches the ROM with the staged options for
// a synced session (enabled), resolving any that came as ids against the open
// ROM first, and gives it the RAM they use. Refuses to start, with an error,
// when an option doesn't resolve, a patch doesn't fit this ROM or it can't
// have the RAM.
bool CoreApplyNetplayGameOptions(bool enabled);
#endif // CORE_INTERNAL

#endif // CORE_GAMEOPTIONS_HPP
