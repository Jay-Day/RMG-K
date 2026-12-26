# Game options packs

A game options pack is a JSON file in this folder that offers a room's host extra options for one game. Each option is a set of ROM patches. When the host turns an option on, every client applies its patches to the ROM image in memory at match start, before the game boots. Packs are matched by the MD5 of the unpatched ROM.

Every client needs the pack: players, late joiners, live viewers, replay playback and MP4 export. A match and its replay carry only the option ids, and each client makes the patches from its own pack (see "What a match carries"). So an option id's patches never change once it's released: a changed option gets a new id (see "Changing an option").

A pack can also name presets: sets of its options the host picks in one go from the Game settings list in Create Room or in the room ("Vanilla Tournament"). The host can still turn options on and off one by one with the Customize... button beside the list, where they're listed under the pack's groups, and save a set there under a name of their own. A set that's none of the list's entries shows in the list as "Custom (n)" while it's the one picked. Saved sets are kept on the host's PC per ROM and listed after the presets; a room on one carries it as its preset with the id `user-<8 hex digits>` and the host's name for it, so preset ids starting with `user-` are reserved for those.

An option made from a stage list (Smash Remix's "Stage list") works the same way one level down: with Stage select on Custom, a list picker (the pack's preset lists such as "Dream Land only", the host's saved lists, each with how many stages it has, and "Custom (n stages)" while that's the one picked) with an Edit... button that opens the stage list editor. It's greyed out with the other stage selects. A room carries the list's name next to its code, so other players see "Dream Land only" or the host's own name for a saved list.

An option can be hidden: it's never listed, counted or named, but a match that has it is played with it. That's for rules other rules turn on (a preset with more players, an old option id, a ranked lobby), not for the host to pick. The Smash Remix pack hides the Japanese roster patch and the forced team rule.

## Schema (`format` 1)

```json
{
  "format": 1,
  "id": "smash-remix-2.0.1",
  "game": "Smash Remix 2.0.1",
  "romMd5": ["2B2D6B295106C54216B7FC7A2F14346E"],
  "groups": [
    { "id": "characters", "label": "Characters", "translations": { "ja": { "label": "..." } } }
  ],
  "presets": [
    {
      "id": "vanilla-tournament",
      "label": "Vanilla Tournament",
      "description": "...",
      "translations": { "ja": { "label": "...", "description": "..." } },
      "options": ["vanilla-css", "tournament-rules"],
      "withPlayers": [
        { "minPlayers": 4, "options": ["teams-default"], "description": "starts on Team Battle (players can still change it)",
          "translations": { "ja": { "description": "..." } } }
      ],
      "aliases": ["1v1-vanilla"]
    },
    {
      "id": "dream-land-ranked",
      "label": "...",
      "options": ["stage-list", "skip-sss"],
      "stageLists": { "stage-list": "dream-land" }
    }
  ],
  "options": [
    {
      "id": "vanilla-css",
      "label": "Vanilla CSS",
      "group": "characters",
      "description": "Only the original 12 characters can be picked.",
      "translations": { "ja": { "label": "...", "description": "..." } },
      "requires": [],
      "conflicts": [],
      "hidden": false,
      "aliases": ["vanilla-only"],
      "patches": [
        { "offset": "0x02D1ED68", "expect": "10000042", "bytes": "10000029", "note": "..." }
      ]
    }
  ]
}
```

- `romMd5`: uppercase MD5s of the ROMs the pack applies to, as big-endian `.z64` files.
- `offset`: a ROM file offset in hex, in big-endian `.z64` byte order.
- `expect`: the bytes the unpatched ROM has at `offset`. `bytes` is the replacement. Both are uppercase hex strings of the same length.
- If any `expect` doesn't match, the option can't be used with that ROM. Apply all of an option's patches or none of them.
- `note`: free text for maintainers.
- `translations`: optional, on options, groups and presets. Keys are UI language codes.
- `group`: optional. The id of one of the pack's `groups`; the host's list of options shows it under that group's heading, in the order the pack lists the options. Options without one come last, under "Other" (with no heading when they're all there is). The Smash Remix options the panel shows as choices of one above the groups (Character select, Stage select, Region profile and the Stage list) aren't listed under theirs. An option's `description` is the help shown at the bottom while it's hovered.
- `requires`: optional. Ids of options that must be on whenever this one is (J variants needs Vanilla CSS). Turning this one on turns them on too, and turning one of them off turns this one off.
- `conflicts`: optional. Ids of options that can't be on together with this one (two stage lists). It goes both ways, so naming it on one side is enough. Turning this one on turns them off.
- `hidden`: optional (`true` or `false`, default `false`). A hidden option never shows in the Custom view, "Custom (n)", the room's tag or anyone's read-only view, but it's applied and enforced like any other whenever a match has it. See "Hidden options" below for who turns them on and off.
- `aliases`: optional. Ids the option stood in for before, so a choice remembered on a player's PC (a saved set, the last room's settings) that names one gets this option instead. An entry is the old id as a string, or `{ "id": ..., "stageList": ..., "with": [...] }`: `stageList` names one of the option's preset lists (required for an option with a `stageList` block, which needs a list; not allowed on others), and `with` names other options the old id turns on too (not retired ones). A room's option ids are never read as aliases: a room from an older client shows that client's label for an id this pack no longer has. An alias is only for an id no released client sends in a match anymore; an option that was in released matches stays in the pack, `retired` (see "Changing an option").
- `retired`: optional (`true` or `false`, default `false`). The option is kept only so that matches and replays that have it still play. It's never offered, listed or counted, and a preset that names it (in `options` or `withPlayers`) is skipped (logged).
- `replacedBy` (on a retired option): optional. The id of the option that replaced it, in the same pack and not retired. A remembered choice of the retired id (a saved set, the last room's settings) gets that option instead, like an alias. It's ignored (logged) on an option that isn't retired, and when either option has a `stageList` block: give the new option an `aliases` entry with a list for that.
- `saveData`: optional (`"saveData": "blank"`). `"blank"` says the option only works as meant without save data, say because the game reads the settings it changes from its save. While an option with it is on, the room's matches start from a blank save, even when the host picked one with Sync save data: the host's save picker is locked with the reason, and the pick comes back once no such option is on. The host's client applies the rule when the match starts, so it holds for the match whatever the room shows. Prefer fixing the patch so it doesn't depend on save data, where that's cheap.
- `extraRam`: optional. How much RAM the option uses past the N64's 8 MB, in bytes (a hex string or a number): a multiple of 0x1000, up to 0x100000 (1 MB). See "Extra RAM" below.
- `groups`: optional, in display order. Each has an `id` (`[a-z0-9-]`, up to 32) and a `label`.
- `presets`: optional, in display order. Each has an `id` (`[a-z0-9-]`, up to 32), a `label` (keep it to 48 characters: the lobby server shows no more), a `description` and the `options` it turns on (at least one; the unchanged game is always offered as Default). Turning on exactly a preset's options shows that preset as the room's choice. Don't start an id with `user-`: clients read that as a host's saved set.
- `withPlayers` (on a preset): optional. Options the preset also turns on when a match starts with at least `minPlayers` players (2, 3 or 4), each entry naming options that aren't in its `options` or another entry. Every seated player counts, including players on the same PC as another; spectators don't. The room keeps showing the preset (its name, and its `options` in the Custom view, with a line saying what comes on with more players); the host's client adds the options when the match starts, and they're in that match's manifest and replay. A late joiner joins the match as it started, so options don't change mid-match: a match started with 3 players stays without the 4-player options when a fourth joins it. The preset is skipped (logged) when any player count's set can't be on together. An entry's optional `description` (translatable, under `translations` like a label) ends the Custom view's line about it, "With 4 players in the match, <preset> ..."; without one the line names the options it turns on, and an entry of hidden options without one gets no line. Entries can't name an option with a `stageList` block.
- `aliases` (on a preset): optional. Ids the preset had before. A host's remembered choice of one of them (the last room's game settings) is this preset now. A room's preset id is never read as an alias: a room from an older client on an old id shows that client's label for it.
- `stageLists` (on a preset): optional, `{ "<option id>": "<preset list id>" }`. A preset can turn on an option with a `stageList` block only with one of that option's preset lists named here (say, Dream Land only with Skip stage select for a ranked format); every option named here must be in its `options`. The list is part of the preset: the same options with another list are another preset, or custom. Remix Tournament selects Competitive stages this way.
- `stageList` (on an option): optional. The option is made from a list of stages the host picks in the stage list editor; see "Stage lists" below.

### Stage lists (`stageList`)

An option with a `stageList` block has its fixed `patches` (the same for every list) and five ranges whose bytes come from the host's list. The host picks 1 to `maxStages` stages, each once, in the order the stage select shows them, and for each stage whether its hazards and its movement are on. The list is laid out on the stage select's grid: each page has 1 to `rows` rows, and each row is one unbroken run of stages that starts at any column, sharing at least one column with the row above it on its page (five starters on the first row and the counterpicks on the second, say). A Random switch puts Random on every page, right after the last stage of its bottom row. The grid's size follows the list (see `grid`). The list travels as a short text code (its share code), and every client turns it into the same patches when the match starts.

```json
"stageList": {
  "codePrefix": "STG",
  "codeSalt": "smash-remix-2.0.1",
  "maxStages": 85,
  "table": { "offset": "0x02C568E0", "expect": "...", "pageCells": 18, "columns": 6, "rows": 3, "random": "0xDE", "blank": "0xFF" },
  "pages": { "offset": "0x02C56704", "expect": "00000003" },
  "modes": { "offset": "0x02C5B1C0", "expect": "..." },
  "grid": { "offset": "0x02C54864", "expect": "..." },
  "shifts": { "offset": "0x02C54FE4", "expect": "..." },
  "icons": { "fileTable": "0x001AC870", "files": 5455, "file": "0x0A04", "sprites": "0x02C56C9C", "randomSprite": "0x02C56FFC", "fileBases": "0x3CD08", "backgrounds": { "sprite": "0x26C88", "files": { "0xAD": "0x0FF5" } } },
  "groups": [ { "id": "page1", "label": "Vanilla and Smash stages", "translations": { "ja": { "label": "..." } } } ],
  "variantKinds": { "dl": { "label": "Dream Land layout", "translations": { "ja": { "label": "..." } } } },
  "presets": [ { "id": "dream-land", "label": "Dream Land only", "description": "...", "random": false, "pages": [[[0, 1]]], "stages": [["0x06", 0]] } ],
  "stages": [
    { "id": "0x00", "name": "Peach's Castle", "group": "page1", "hazards": true, "movement": true },
    { "id": "0x6B", "name": "Peach's Castle DL", "variantOf": "0x00", "short": "DL", "kind": "dl", "hazards": true }
  ]
}
```

- `table`: the stage select's cells, `pageCells` per page for as many pages as `expect` holds. A page uses its first C x R cells row by row, C and R being the list's grid size (at most `columns` x `rows`). Each of the page's rows puts its stages' ids at its start column; with the Random switch on, the bottom row's next cell gets the `random` id. Every other cell, and every cell of the pages past the list's, gets the `blank` id.
- `pages`: the page count, big-endian, as many bytes as `expect` has: the list's pages.
- `modes`: a byte per stage id. A listed stage's byte is its mode (bit 0 hazards off, bit 1 movement off); every other byte keeps the unpatched value.
- `grid`: the grid block, 60 bytes: columns, rows, cells (a byte each), a zero byte, the icons' draw flags (16 bits, then 16 zero bits), then floats: the icon scale, the cursor's scale and its x and y offsets from the icon, an x per column (6) and a y per row (3). The grid is C x R: C the widest span of columns any page's rows use (Random's cell included), R the most rows on any page. Its icons are W x 3W/4 with a gap of W/20 (rounded), W the largest multiple of 4 that fits C x R in 250 x 94 and is at most 80 for one row, 48 for two and 40 for three. The grid is centred, its left at 30 + (250 - width) / 4 * 2 and its top at 20 + (94 - height) / 4 * 2 (whole numbers, rounded down). The icon scale is W/40, the flags 0x220 when W is 40 and 0x200 otherwise, the cursor's scale (W + 3.2)/51.2 and both offsets -(W/8 + 1) (W/8 rounded down). So 6 x 3 is Remix's own grid and 5 x 2 the original game's. The sizes are in the client, not the pack.
- `shifts`: the page shift table, 8 bytes per page of `table`: an x shift for every page, then a y shift for every page, as floats (pixels, right and down). Each page moves so that its stages (Random's cell included) sit centred in the C x R grid: half the icon pitch (W plus the gap) for each free column right of its rows more than left of them, and half the row pitch (3W/4 plus the gap) for each row it has fewer than R, rounded down to a whole pixel. A page that fills the grid, and every page past the list's, gets 0.
- `expect` on the five ranges is the unpatched ROM's bytes there, checked like any patch's. The ranges count toward the option's patches and bytes, and two options whose ranges or patches overlap are treated as conflicting, as usual.
- `maxStages`: at most `columns` x `rows` times the pages, and at most 127. A list also has to fit the pages: every page needs a stage, no row can be wider than `columns` (the bottom row counting Random's cell when the switch is on), every row but a page's first shares at least one column with the row above it (Random's cell counts as its row's), and a list that would need more pages than `expect` holds is refused. A list that is only Random isn't a list.
- `stages`: every stage a list can have: base stages, each followed by its variants. `name` is shown as is. A base stage names its `group` (one of `groups`; for Remix they're the pages of its own stage select). A variant names its base stage in `variantOf` and is shown on its base stage's card as `short`; `kind` names one of `variantKinds`, and the editor's two layout filters list the stages of kind `dl` and `omega`. A base stage can have a `kind` too (Dream Land has `dl`), which only puts it in that filter. `hazards` and `movement` say what the stage has: the editor offers those switches only, and a mode is reduced to what the stage has.
- `presets`: optional named lists, each with `random` (the Random switch, true or false), `pages` (each page a list of its rows, each row `[start column, length]`) and `stages` (`[stage id, mode]` pairs in match order, as many as the rows hold), in the order the host's list of lists shows them (after Off, before the host's saved lists). Ids are `[a-z0-9-]` up to 32 and can't start with `user-`; labels follow the presets' rules (translatable, up to 48 characters). One that breaks the rules (a list's too), has the id of an earlier one or the same list, is left out (logged). A list with the same stages and settings as a preset list is that preset list wherever it shows, whoever made it, so a saved list can't be one too.
- `icons`: optional. Where the game keeps the stage select's icons, so the editor can show them: nothing is shipped, they're read from the player's own ROM when the editor opens (names only when it can't be read). The reader handles the original game's file table (vpk0-compressed files, relocation chains) and 16-bit RGBA sprites; `sprites` and `randomSprite` are ROM offsets of `(file index << 24) | offset` words, as Smash Remix's `Stages.icon_offset_table` has them. `backgrounds` is optional, for stages that share another stage's icon but have their own background: `files` gives the background's file by stage id, and `sprite` is where its sprite is in each of those files. The stage's icon is then the background averaged down to 40 x 30; when it can't be read, the stage keeps the game's icon. This only changes what RMG-K shows, not the stage select.
- Share code: Crockford base32 of these bits, most significant first: 2 bits version (0); 1 bit the Random switch; 3 bits the page count less one; for each page, 2 bits its row count less one, then 5 bits per row saying which of the 21 rows a 6-column grid can have it is, numbered by start column and then length (0 is column 0 with 1 stage, 5 is column 0 with 6, 6 is column 1 with 1, and so on to 20, column 5 with 1); then for each stage, in match order, 8 bits its id and a bit for each switch the stage has, hazards first, then movement (1 is off; a stage with neither has none); then a CRC-16/CCITT-FALSE over `codeSalt` and the bits before it (zero-padded to a byte), and zero bits to a whole character. The rows say how many stages there are. A room carries the bare characters (`40C33FMGPTR30` is Competitive stages); the editor shows them after `codePrefix` and `-` in groups of 4 (`STG-40C3-3FMG-PTR3-0`). Reading one ignores case, spaces and hyphens, takes O as 0 and I or L as 1, and the prefix may be left out. A code for another `codeSalt` (another game or version) fails its checksum, and one whose version isn't 0 is refused as made by a newer version. Codes are canonical: the same list always gives the same code, and a code whose grid doesn't start in column 0 doesn't read, nor does one whose rows break the rules above (a row past the grid, or not sharing a column with the row above it). Dream Land only is 8 characters (13 shown), a full 6 x 3 page of 18 stages about 40 (53 shown), and the longest list, 85 stages on 15 rows with the most switches the pack's stages have, 178 (226 shown).
- In a room the list goes as the option's `param` (its code; lobby servers from before params drop it, and clients then don't offer the option there). At match start the host's client checks the code and makes the patches. The manifest and the `.krec` carry the code with the option's id, and every other client makes the same patches from it with its own pack: the five ranges, the grid block and page shifts included, so the hash covers them. A client that can't read the code (a code version newer than it knows) refuses the match and says to update RMG-K. The lobby checks only the code's characters and length; a room's code is at most 178 characters.
- Next to the code goes the list's name, as `paramPreset` (`{ "id", "label" }`, the same shape and rules as a room's preset): a preset list's id with its English label, or `user-` and a saved list's id with the host's name for it. Other clients show their own pack's label for a preset list's id, else the label; a list without a name shows how many stages it has, or a preset list's name when its stages are one. The lobby filters the name like a preset's, and a host whose saved list's name it refuses sends the list without one. Lobby servers from before names drop it.
- Saved lists are kept per ROM on the player's PC (up to 30, names as for saved sets). A guest who saves the host's list from the read-only view starts with the host's name for it.

### Hidden options

`hidden` options are rules a host doesn't pick one by one. They can be selected in the following ways:

- A preset names one (in `options` or `withPlayers`), or the lobby sends it (ranked): picking a preset, a saved set or Default in the Game settings list replaces the whole set, hidden options included, so a preset brings exactly its own.
- The Remix panel selects the Japanese roster patch when both Region profile Japan and Vanilla character select are active.
- An alias turns one on (`with`) when a remembered set is read.
- A saved set has one because the set it was saved from did.

Hidden options count toward the 16-option limit. Loading an unranked Remix set clears its forced team rule. `withPlayers` options aren't part of the room's set at all: the host's client adds them when the match starts.

Keep patches out of ROM 0x1000-0x101000: the boot code (CIC) checksums that range, so editing it means fixing the header CRCs too. An option that can't avoid it patches them itself (8 bytes at 0x10), worked out over all of its own changes. Two such options can't be on together: neither's CRCs count the other's changes.

Options that can be on together must change different bytes. Two options whose patches overlap have to be listed in `conflicts` (on either side).

### Extra RAM (`extraRam`)

A game that has no RAM to spare can't take an option that needs more. `extraRam` gives a match with the option RAM the N64 doesn't have, right after its 8 MB: `"extraRam": "0x11000"` makes 0x80800000-0x80810FFF usable by the CPU, the RSP and DMA, zeroed at power-on. The game doesn't know about it, so the option's own patches have to use it, by fixed addresses.

- A match gets as much as the option that asks for the most. The sizes aren't added up, because the addresses are fixed: options that can be on together have to use different addresses, and each one's `extraRam` is where its part ends, counted from 0x80800000. An option that uses 0x80820000-0x80823FFF asks for 0x24000.
- It's part of every rollback state, so ask only for what's used. A match whose options don't ask for any has the same 8 MB and the same states as ever.
- It's for data: code can't run from it. Nothing that draws knows about it either: the video plugin still sees 8 MB, so keep framebuffers, textures and display lists out of it.
- Like the patches, it comes from each client's own pack: players, late joiners, live viewers, replay playback and MP4 export. The match and its replay don't carry the size, but the option's hash covers it, so a client whose pack has another size refuses, as one without the option or from before `extraRam` does (see "What a match carries").
- Save states can't be saved or loaded while a match or a replay has extra RAM (the save state formats hold 8 MB). It needs the Expansion Pak, which the emulator gives every game unless that game's settings turn it off.

## What a match carries

- At match start the host's client resolves the room's options (and a preset's `withPlayers` options for the player count) against its ROM. The pre-match manifest, and the `.krec`'s game options record, then carry for each option its id, its English label, a stage list option's share code, and a hash of the patches the host made. No patch bytes travel.
- Every other client (players, late joiners, live viewers, replay playback, MP4 export) looks each id up in its own pack for the ROM, makes the patches (a stage list's from the code), and compares their hash with the host's. The core checks each `expect` against the ROM when it patches it.
- A client whose pack doesn't have an id refuses the match or replay with a message that names the option by its label and says to update RMG-K. One whose patches hash differently (another version of the pack, shipped or custom) refuses with a message that its game options differ from the host's, or the replay's. Neither plays the game unpatched. For a custom option (see "Custom packs") the messages say to get the same custom pack instead of to update.
- The hash is 64-bit FNV-1a over the option's patches in offset order: for each patch its offset and length (u32 little-endian), then its bytes. An option with `extraRam` adds that at the end (u32 little-endian).

## Changing an option

An option id's patches never change once released. A match or replay names only the id, so changed patches under the same id would leave replays unplayable and clients on different versions unable to play together. Anything that changes the bytes an option writes needs a new id: its `patches`, its `extraRam`, or what its `stageList` block makes from a code (its ranges, table settings or `codeSalt`, or how the client makes the grid block and page shifts, which aren't in the pack). A label, description, translation, group or the option's place in the list can change under the same id.

To change an option:

1. Add the changed option under a new id, such as `vanilla-css-2`.
2. Keep the old option in the pack with its patches as they were, and add `"retired": true` and `"replacedBy": "<new id>"`.
3. Point presets, `requires`, `conflicts` and aliases' `with` at the new id.

Hosts then can't pick the old option, and a choice they remembered gets the new one, but matches and replays that have the old id still play. Never delete an option that was in a released pack, and never reuse its id.

## Custom packs

Players can make their own packs and share them. A custom pack goes in the `GameOptions` folder of the user's config directory (`Config/GameOptions` in a portable install), never in this folder.

- Every option id and preset id in a custom pack starts with `custom-` (32 characters at most in all, so 25 after the prefix); an option or preset without it is skipped (logged). Ids in the packs shipped here never start with `custom-`; such an option or preset is skipped too. Aliases follow the same rule (one that breaks it is ignored, logged), and `replacedBy` only names an option of the same pack, so a custom id never stands for an official one, nor the reverse. Stage list preset ids need no prefix: they only mean something under their option's id.
- A custom pack can't replace a shipped pack: one with a shipped pack's `id` is skipped (logged). It can add options for a ROM a shipped pack covers. Its presets only turn on its own options.
- Wherever players see a custom option's or preset's name (the Game settings list, the Custom view, the room's tag and its tooltip, the room lists, the replay list), it says "(custom pack)" after it. A host's saved sets aren't marked: they aren't from a pack.
- Every player in a match with a custom option needs the same pack file, and so does every late joiner, live viewer and anyone who plays or exports the replay. Without the option, a client refuses the match and says to get the host's custom pack; with a different version of it, the patches' hashes differ and it refuses too.
- The rule about never changing an option id's patches holds for custom packs as well, or older replays of matches with them stop playing.

## Smash Remix 2.0.1: `vanilla-css`

It was called "Vanilla only" (`vanilla-only`) before presets. The patches are the same, and the option's `aliases` make a remembered `vanilla-only` this option.

Only Mario, Fox, DK, Samus, Luigi, Link, Yoshi, Captain Falcon, Kirby, Pikachu, Jigglypuff and Ness (ids 0x00-0x0B) can be picked, as a human or as a CPU, and the VS character select screen looks like the original game's: the 12 original portraits in the original grid. Costumes, shades and teams work as before.

The source is [`src/smash-remix-2.0.1-vanilla-only.asm`](src/smash-remix-2.0.1-vanilla-only.asm). It names the routine each edit hooks and the instruction it replaces, and lists every way to get a character that it closes. In short:

Part 1, the lock (every character select screen):

- `CharacterSelect.get_character_id_` maps a token's position to a character on Remix's select screens. Its d-pad variant step now returns no character for anything outside 0x00-0x0B. That covers Remix portraits, the bonus bookend, variants and the 12-Character Battle grid.
- Both random routines always use Remix's own "Vanilla" random mode. That covers the "?" portrait, L-button random, new CPU panels and Tag Team.
- 12-Character Battle stays on its Default (vanilla) character set.
- The vanilla fighters' d-pad variant table rows are emptied, so their panels show no variant icons.
- A safety net drops a non-vanilla character restored when the VS character select opens.

Part 2, the original VS character select screen:

- Remix stopped loading the original portraits file (file 0x13) and drew its own grid instead. The file is still in the ROM, unchanged, so the screen loads it again and the original routine draws the portraits. Remix's grid, its bonus bookend and its random "?" aren't drawn. No image data is shipped.
- Remix hooked the original screen code wherever it turns a token position into a fighter or a fighter into a portrait: the hit test, the slide-in, token placement, the white flash and the drift of placed tokens. Those hooks take the original code path again, which can only give the 12 original fighters. 12-Character Battle uses the same screen with Remix's own grid, so each hook checks Remix's 12-Character Battle flag first and keeps Remix's behavior there.
- Tokens are full size again. L-button random and new CPU panels put their token on the original portrait.
- Training, 1P and Bonus keep Remix's select screens, with the lock.

How it was made: Remix's code is assembled at RAM 0x80400000 and copied there unchanged from ROM 0x02C00000 by one boot DMA, so ROM offset = RAM address - 0x7D800000. The original VS select screen's code (overlay 26) is loaded uncompressed from ROM 0x12FD80 to RAM 0x80131B00 whenever that screen opens, so ROM offset = RAM address - 0x80001D80 there. The addresses come from the bass symbol log of a v2.0.1 rebuild (`bass -sym`), from the ssb-decomp-re decompilation of the original game, and from a diff of that overlay between the original ROM and Remix. To check the JSON, copy the ROM and assemble the `.asm` over the copy with Remix's bass v14 (`bass -o copy.z64 smash-remix-2.0.1-vanilla-only.asm`, without `-create`). Then compare the copy against the original ROM.

Porting to a newer Remix: build it with `-sym`, find the same routines, check that the instructions match the `was:` comments in the `.asm`, update the addresses, reassemble, and regenerate `expect`/`bytes` from the diff. Then add a new pack file with the new MD5.

## Smash Remix 2.0.1: the other options

Each option below has its source in `src/`, made and checked the same way as `vanilla-css`: assemble the `.asm` over a copy of the ROM with bass v14, without `-create`, and diff the copy against the original. Code in Remix's own space uses ROM offset = RAM address - 0x7D800000, and code in the VS character select overlay ROM = RAM - 0x80001D80, as above.

Any of them can be on together, except that `vanilla-sss` and `stage-list` conflict, `teams-default` and `team-battle` conflict, and `j-variants` needs both `vanilla-css` and `j-gameplay`. All the state they add lives in emulated RAM. A host-picked starting save loads Remix's settings over the options' defaults at boot, so the options that set Remix settings set them again right after that (`random-vanilla`, `j-gameplay`), and the stage options keep the save's Stage Settings from loading at all. `tournament-profile` is meant to be Remix's whole Tournament profile, so it needs a blank save (`"saveData": "blank"`).

Two options of the first presets release are gone: `stages-dream-land` (Dream Land only, without a stage select) and `stages-competitive` (Competitive stages). They're `stage-list`'s preset lists now, and `stage-list`'s `aliases` turn a remembered one into the Stage list on that list, with `skip-sss` for Dream Land only, since that option skipped the stage select. Their generated sources went with them.

Before that, a tester saw Dream Land only give the save's tournament stage list, and Tournament settings not apply, with a save picked. Remix loads its settings toggles (the settings profile, the stage lists, Random's pick) from a save of its own revision once per boot, overwriting every toggle's value, so a patch that only changed a toggle's starting value lost to the save.

### `j-variants` (J variants)

The panel selects this automatically with Vanilla character select and Region profile Japan. Players pick among the original 12 on the original character select screen, and every fighter is the Japanese-version variant Remix ships, on the select screen too: the panel shows the J model, its name ("DONKEY KONG", "PURIN"), the announcer's J call and Remix's Japanese flag once picked, as Remix's own select screen does for a J variant. The variants are J Mario, J Fox, J DK, J Samus, J Luigi, J Link, J Yoshi, J Falcon, J Kirby, J Pikachu, Purin and J Ness, for humans, CPUs and random picks; the battle, stock icons and results show them too ("PURIN WIN!").

Source: [`src/smash-remix-2.0.1-j-variants.asm`](src/smash-remix-2.0.1-j-variants.asm).

- The select screen keeps the original ids; the routines that draw a panel (model, name and logo, announcer, picked pose, Remix's regional flag) are given the J id. The code sits in `mnPlayersVSCheckFighterLocked`'s body (RAM 0x8013204C), unreachable with `vanilla-css` on, and a never-called Remix debug routine (0x80526CD4).
- On the original panels Remix's J flag sat on the cursor and the name, so it's drawn at 3/4 size in the panel's lower-left corner, the one spot no panel element or standing fighter covers (`CharacterSelect.update_variant_indicators_`, RAM 0x80522220, VS screen only; Training, 1P and Bonus keep Remix's place and size).
- When the VS character select hands over to the stage select or the battle, the four fighter ids it wrote to the VS battle state, and Tag Team's queues, are swapped for the J ids.
- When the VS character select opens again, they're swapped back before anything reads them, so a rematch shows the same picks on the original grid.
- 12-Character Battle keeps the original fighters. Training, 1P and Bonus aren't changed.
- The battle-state swap and the id table sit in the rest of `mnPlayersVSMakePortraitShadow` after `vanilla-css`'s dispatchers (RAM 0x801323FC-0x80132507), which is unreachable once no fighter is locked.

### `vanilla-sss` (Vanilla SSS)

The VS stage select screen is the original game's: 10 big icons in two rows (Peach's Castle, Congo Jungle, Hyrule Castle, Planet Zebes, Mushroom Kingdom, Yoshi's Island, Dream Land, Sector Z, Saffron City and Random), the original cursor, the yellow name plate and the series emblem. Only those 9 stages can be played; Random, and a match with stage select off, pick among them. Hazards and stage movement are on. Remix's extras on that screen go with its grid: R/Z pages, the hazard and layout toggles, the Random roulette and the hold-L settings shortcut (it still works on the character select screen).

Source: [`src/smash-remix-2.0.1-vanilla-sss.asm`](src/smash-remix-2.0.1-vanilla-sss.asm), which includes the Random list [`src/smash-remix-2.0.1-vanilla-sss-random.asm`](src/smash-remix-2.0.1-vanilla-sss-random.asm), generated by [`src/smash-remix-2.0.1-gen-vanilla-sss-random.py`](src/smash-remix-2.0.1-gen-vanilla-sss-random.py) (`python smash-remix-2.0.1-gen-vanilla-sss-random.py Smash_Remix_2.0.1.z64 <out dir>`) from Random's stage list in the ROM.

- The stage select's code (mnMaps, scene 0x15) is loaded from ROM 0x14D670 to RAM 0x80131B00, so ROM = RAM - 0x7FFE4490 there. The original drawing, cursor and cursor movement that Remix patched out are put back, with the original words taken from the ROM Remix is built on.
- `Stages.get_stage_id_` answers with the stage of the original slot under the cursor, so the Remix hooks that stay (the preview, Random's preview, the pick) work on the original slots. `Stages.setup_` draws nothing.
- Random's stage toggles are on for the 9 stages and off for every other one.
- Mushroom Kingdom is never locked, so the screen doesn't depend on save data.
- A 6-word guard ([`src/smash-remix-2.0.1-stage-save-guard.asm`](src/smash-remix-2.0.1-stage-save-guard.asm)) keeps a starting save's Stage Settings from loading (`Toggles.load_`'s call at RAM 0x804604BC), so the list, layout and hazard mode hold with any save.

### `team-battle` (Team Battle only)

The forced team rule is reserved for ranked formats. Unranked rooms can still start in teams with `teams-default`.

The character select says "Team Battle" and team attack is on. The Free-for-all/Team Battle button does nothing, so the room can't switch back to free-for-all. Players pick team colors on their panels as usual; the first time the screen opens, P1 and P2 are red and P3 and P4 blue, so a 1v1 needs one player to change color. Remix's own modes keep their team rules and the button works there.

Source: [`src/smash-remix-2.0.1-team-battle.asm`](src/smash-remix-2.0.1-team-battle.asm). The id isn't `teams` because ranked-ssb has a `src/smash-remix-2.0.1-teams.asm` for its `teams-p1pN` options.

- A hook in `mnPlayersVSInitVars` (RAM 0x8013AF18) sets the screen's team flag and the VS battle state's team battle and team attack each time the screen opens, in normal VS only.
- The button's hit test (`mnPlayersVSCheckGameModeInRange`) returns FALSE in normal VS and goes on to Remix's routine in its modes.
- The code sits in `Hazards.peach_castle_II_setup_` (RAM 0x804906B0-0x8049074B), which nothing references.

### `teams-default` (Team Battle)

The presets turn it on for a match that starts with 4 players, and the host can turn it on in the Custom view for a room that starts in Team Battle with team attack on whatever the player count. It used to be hidden (labeled "Teams by default"), then labeled "Start on Team Battle". The first character select screen of the session is in Team Battle ("Team Battle" at the top left, P1 and P2 red, P3 and P4 blue, team attack on), and the Free-for-all/Team Battle button works: whatever the players pick stays, after a match, on every rematch and through the VS mode menu. It conflicts with `team-battle`, which would force Team Battle every time the screen opens.

Source: [`src/smash-remix-2.0.1-teams-default.asm`](src/smash-remix-2.0.1-teams-default.asm).

- Remix's `Settings.set_vs_settings_` runs once per boot, right after the game copies its default VS battle state, and writes Remix's VS defaults. Its last block now also stores `is_team_battle = TRUE` (RAM 0x800A4D0A); two words at RAM 0x8046F400. From there the game's own handling of the team flag takes over (the character select reads it when it opens and writes it back when it's left; the VS mode menu keeps it).
- The team flag isn't in save data, so a starting save can't change it.

### `skip-to-css` (Boot to character select)

After the N64 logo the game goes straight to the VS character select, with no splash, title or menus. Players can hold B or use the Back button to return to the VS mode menu.

Source: [`src/smash-remix-2.0.1-skip-to-css.asm`](src/smash-remix-2.0.1-skip-to-css.asm).

- The N64 logo's next scene (RAM 0x80131C94) is 0x10, the VS character select, instead of Remix's splash (0x37).
- `VsRemixMenu.global_game_mode` and `global_stocks` are set to what the skipped VS mode menu would have saved (timed stock, 4 stocks). Without that, the first match would be a time match although the screen shows "STOCK 4".

### `skip-sss` (Skip stage select)

From the character select, Start goes straight to the battle, also on every rematch; the stage select never shows. The stage is drawn at random from the stages in play: with `stage-list`, among the list's stages, each with its hazard and movement setting (a one-stage list always gives that stage); with `vanilla-sss`, among the original 9; with neither, Remix's own Random list. As with Stage Select off in the original game, the stage just played isn't drawn for the next match unless it's the only one. The VS options' "Stage Select" row stays Off. It applies to every VS mode that uses the VS character select; Training, 1P and Bonus have their own screens.

Source: [`src/smash-remix-2.0.1-skip-sss.asm`](src/smash-remix-2.0.1-skip-sss.asm).

- `mnPlayersVSFuncRun` (RAM 0x8013A9E0) picks scene 0x15 (the stage select) or 0x16 (the battle, with Remix's random stage pick) by `is_stage_select`; the load becomes a 0, so it's always the battle.
- Before Remix's stage pick, the same routine points `gSCManagerBattleState` at the VS battle state, as the battle does when it starts (RAM 0x8013AA00, over the original game's dead stage count). Remix's sound replacement treats scene 0x16 as "in a match" and reads the stage through that pointer, which is NULL until the first battle of the boot: on the direct character select -> battle path a sound in that frame stopped the game (seen with a starting save whose Random Select picked Remix characters, and on the unpatched ROM with Remix's own Stage Select Off).
- The VS options (overlay at RAM 0x80131B00, ROM 0x1252E0) open the row as Off, and its left/right and A handlers store Off.
- The old `stages-dream-land` cleared `is_stage_select` once at boot, so players could turn the stage select back on; `skip-sss` shares no byte with it.

### `tournament-profile` (Tournament settings)

Remix's settings (hold L on the character select or stage select) start on Remix's own Tournament profile values instead of Community: Hold To Pause on, CSS Panel Menu off, Hold To Exit Training on, the three combo meters off, Salty Runback off, Default CPU level 10, Improved AI off, Music Title at Match Start off, Pokemon Announcer off and Dragon King HUD off. "Load Profile" shows Tournament. They're defaults: anyone can change them during the match.

Source: [`src/smash-remix-2.0.1-tournament-profile.asm`](src/smash-remix-2.0.1-tournament-profile.asm).

- Each change is one toggle's value word (entry + 4) in Remix's `Toggles`. With no save data, netplay's default, Remix starts every toggle at that value.
- The stage toggles the stage options own (Stage Select Layout, Hazard Mode, Random's stage list) and Skip Results Screen are left alone, so "Current Profile" reads Custom.
- It needs a blank save (`"saveData": "blank"`): while it's on, the room plays with a blank save. A save with Remix settings in it would win over these values, and for "Tournament settings" to mean Remix's Tournament profile, every other Remix setting a save can change (Tripping, Game Speed and so on) has to start from Remix's defaults too.

### `random-vanilla` (Vanilla random characters)

On Remix's own character select, every random pick is one of the original 12: the "?" portrait, L-button random and new CPU panels. Remix Settings shows "Random Select: VANILLA ONLY", and anyone can set it back there. Players can still pick any character by hand.

Source: [`src/smash-remix-2.0.1-random-vanilla.asm`](src/smash-remix-2.0.1-random-vanilla.asm).

- One word: the Random Select toggle (`Toggles.entry_variant_random` + 4, RAM 0x804620D8) starts on VANILLA ONLY (3) instead of DEFAULT (0).
- With `vanilla-css` on it changes nothing (`vanilla-css` already forces Remix's vanilla random), so it's for rooms with Remix's roster on the screen.
- It holds with a starting save too: `Boot.load_` sets the toggle again after Remix loads the save (RAM 0x8046F394, code at 0x804FBEC4).

### `j-gameplay` (Japanese Gameplay)

The panel shows it as Region profile: Japan is the option on, North America off. Remix's settings that its Japanese profile changes start on the Japanese values: Hitlag, DI, Japanese Sounds (ALWAYS: every fighter's hits use the Japanese sounds), Japanese Stun/Sleep, Momentum Slide and Shield Stun on the Gameplay page, Whispy Mode on Stage Settings and Pokemon SFX on Pokemon Settings. They're defaults: anyone can change them in Remix's settings during the match. With Vanilla character select, it enables `j-variants` for the original 12. With Remix character select, players keep the full roster and the original 12 start as their Japanese variants (hover Mario for J Mario, Jigglypuff for Purin): D-pad left switches a player to the normal fighters and back, and the choice lasts until the game restarts. Random picks and CPU panels follow their port's choice. Remix's own fighters and 12-Character Battle aren't affected.

Source: [`src/smash-remix-2.0.1-j-gameplay.asm`](src/smash-remix-2.0.1-j-gameplay.asm).

- Remix has no single "J gameplay" toggle. Its Japanese profile (`Toggles.profile_defaults_JP`) differs from the default Community profile in 9 of its 531 toggles; this sets 8 of them. The Pokemon Announcer, which the Japanese profile turns off, belongs to `tournament-profile` (it turns it off too, and options that can be on together can't change the same byte). Hitstun stays NORMAL, as in the Japanese profile.
- Each toggle's value word is patched, and `Boot.load_`'s `jal Toggles.load_` (RAM 0x8046F384, the save path only) goes through a small routine that loads the save and then sets the eight values again, once per boot, so a starting save's other settings still load (music, player tags and so on). The routine sits in a never-called Remix debug routine (`CharacterSelectDebugMenu.DpadControl.force_settings_for_training_`, RAM 0x80527204).
- The Japanese variants are Remix's own d-pad variants: `CharacterSelect.variant_offset` (RAM 0x8051FDF4, one byte per port) starts on 3 (left) instead of 0. Random picks don't read it, so `get_random_char_id_` goes through a small routine that does (Random Select on ALL VARIANTS keeps its own roll); it fills the rest of the same debug routine, up to RAM 0x8052727F.

### `audio-enhancements` (Audio enhancements)

The game plays up to 32 sounds at once instead of 16, so music and sound effects cut out less when a lot is going on. Notes that are dying away also follow the music's volume, so they fade out and go quiet with a pause like the others. It sounds the same otherwise, and nothing else changes.

Source: [`src/smash-remix-2.0.1-audio-enhancements.asm`](src/smash-remix-2.0.1-audio-enhancements.asm).

- The synthesizer's settings (`dSYAudioPublicSettings`, RAM 0x8003CB46) ask for 32 voices, with the parameter updates and music events to go with them.
- The audio heap has room for 16 more voices (it ends with 10,304 of its 352,256 bytes free), but not for their sample buffers, 64 KB in all, and Remix uses all 8 MB. Those buffers are extra RAM (`extraRam` 0x11000): `syAudioDmaNew`'s allocation (RAM 0x8001EB40) goes through a small routine that gives the first 16 voices theirs from the heap and the others theirs from 0x80800000. The routine sits in one nothing calls (RAM 0x8002106C).
- Each sample load in a frame takes one of 50 DMA messages, with no check that there's one left. They're at 0x80810000 now, with room for 170 (`syAudioDma`, RAM 0x8001EA4C).
- When the music's volume changes, the game only gives each note's current ramp a new target. A note that dies away has 0 as its target, the same at any volume, so a change didn't reach it: held ones stayed loud in a pause, and ones that started in it stayed quiet after it. Now the level each note has is also scaled by (new / old volume) squared, as the synthesizer squares volumes: the music player's two lines for a volume change (RAM 0x8002C12C and 0x8002C168) pass the old and the new volume along with the new target, and the synthesizer's line that starts the ramp (RAM 0x8002A6C4) scales the level first. The code (50 words) sits in a debug routine nothing calls (RAM 0x80021958).
- Two things it leaves as they are: a song's own volume changes still don't reach a note that's dying away, and one that was faded to nothing stays silent if the volume comes back.
- All of it is in the range the N64 checksums as it boots, so the option patches the ROM header's CRCs too (0x10-0x17).

### `stage-list` (Stage list)

The stage select shows only the stages on the list, in its order, on a grid sized to the list: up to 6 columns and 3 rows, the same size on every page, up to 5 pages (R/Z switch pages). Bigger icons fill the screen when the grid is smaller (one row of up to 80 pixels wide, the original game's 48 with two rows, Remix's 40 with three). A page narrower or shorter than the grid sits centred in it, at the same icon size: it moves by half a column for each column it leaves free on one side more than on the other, and by half a row for each row it doesn't have. Each row is one unbroken run of stages and can start at any column, but shares at least one column with the row above it; the cells around them are left empty. With the list's Random switch on, every page has Random right after the last stage of its bottom row; the roulette lands only on the page's stages, and A on Random picks one of the listed stages. With one page, the page arrows and R/Z images aren't shown and R/Z do nothing. Hovering a stage shows "Hazards: On/Off" and "Movement: On/Off" as the list sets them for it, and L and C-down don't change them. Random, the roulette and a match with stage select off pick only among the listed stages, each with its setting. Rematches come back to the same list. A stage can be on the list once; Remix's variants (DL, Ω, Remix's versions) are stages of their own, so a second Dream Land is a variant like Winter Dream Land or Dream Land Ω. With `skip-sss` on, the battle starts on one of the listed stages without the stage select.

Choosing Custom under Stage select turns it on and enables the list picker with the three preset lists below (Competitive stages at first), the host's saved lists, and "Custom (n stages)" while the host's own unsaved list is the one picked. With Remix or Vanilla it's greyed out and shows the list Custom would use. Edit... beside it opens the stage list editor on the list picked: the stages as cards with the stage select's own icons, read from the host's ROM, under the headings Vanilla Stages, Remix Stages and Remix Variant Stages, with search and filters for Dream Land and Omega layouts (which show what they find without the headings); DL and Ω variants as chips on their base stage's card, the others on cards of their own. The list shows the stages in match order with the page breaks and a preview of each page, at the grid's size (named over it, "Layout 5 x 2"), each page moved to sit centred as on the stage select (only the cells its rows span are drawn); each stage has a Hazards and a Movement switch when it has them. A new or cleared list starts with Random on (so its first stage makes a 2 x 1 grid), and so does a list whose last stage is taken off. A stage added by clicking its card goes on the page shown, in the first row, top to bottom, with room for one more: at its right end, or at its left end when the right end is past the 6th column; a page's bottom row keeps a cell for Random, the rows above it don't. With no such row it goes on a new row under the page's bottom row. When the page is full it goes on the first page after it with room, the same way, else on a new page at the end, and with 5 pages, on the first page before it with room. Stages move along the list by dragging their rows and with the arrows on their rows (the rows keep their places and lengths), and on the preview by dragging their icons, or a stage from its card (its picture for the base stage, a chip for that variant; a stage on the list already moves as it would from the preview): while one is dragged, outlined cells show where it can go (either end of a row with room, which on a bottom row with Random is Random's own cell, and the row under a page's bottom row while the page has fewer than 3), a bar shows where it goes on a line of a row (a quarter of a cell each side of the line between two icons, or at a row's ends between its first or last stage and the cell past it): in front of the stage right of the line, or after the row's last stage, a framed icon with a swap mark the stage it would trade places with (the middle half of an icon; one from a card takes that stage's place), and a red outline or bar where it can't (a gap in a row, a row that wouldn't share a column with the one above or below it, or no room for it or Random); let go there and nothing changes. Put on a line of its own row, a stage only changes the order: the row keeps its cells. On another row's line, the rest of that row moves right a cell, or the row moves left when that would pass the 6th column (and the drop is refused only when there's no room either way). Dropped on an outlined cell, a stage lands in that cell, and the stages around it stay where they are unless a rule moves them: a row closes up a gap in its middle, the rows are moved to share a column (below), and the grid moves left when no row uses its first column. Dropped on Random's cell, the stage takes it and Random moves right a cell. With Random in the last column, where it can't, the stage goes in front of it as the row's last: one of the same row only changes the order, and for one from elsewhere the row moves left a cell. While a stage is held over a cell, the framed icon is where it will land, also where that isn't the cell it's held over (Random's in the last column, or past the end of a row that keeps its cells). Swapped stages keep their own switches and the grid stays as it is. Large arrows beside the preview turn its pages ("Page 1 of 2" over it; Ctrl+Page Up and Ctrl+Page Down too), and only show where there's a page to go to. While a stage is dragged, holding it on an arrow for half a second turns the page, and again every half second; past the last page, to a new empty page the size of the grid, which is kept only if the stage is dropped on it (not with 5 pages, or for a stage alone on its page). Dropped on the stages to pick from, a stage comes off the list, as with its card or its row's x: from either end of a row, the rest of the row stays where it is; from the middle, the row closes up; a row or page left empty goes, and the grid moves left when no row uses its first column. When taking a stage off or moving one leaves a row not sharing a column with the row above it, that row moves over by the least amount that makes it, and then the rows under it the same way, in order. Center, under the preview, centres every row of every page in the widest row's width (an odd free cell goes on the right, and Random's cell counts as its row's); it's greyed out when they all are. The Random switch over the preview puts Random on every page or takes it off; turning it on can move a stage down where a bottom row has no room. "Start from a list" offers the preset lists and the saved ones; a list can be saved under a name (per game, up to 30; not a preset list's stages or name, nor a list saved already) and shared as a code (Copy / Paste). Saved lists are renamed and deleted in the list picker. Guests see the list by its name (the host's name for a saved one), read-only, and can copy its code or save it, with the host's name filled in. A saved set of game settings with the option on keeps its list.

| Preset list | Stages |
|---|---|
| Dream Land only (`dream-land`) | Dream Land, hazards on, without Random (a 1 x 1 grid) |
| Competitive stages (`competitive`) | Dream Land, Goomba Road, Pokemon Stadium 2 and Pokemon Stadium, hazards on, in one row with Random |
| Dream Land variants (`dream-land-variants`) | Dream Land, the DL stages and Fray's Stage, 20 stages with Remix's tournament settings for them (hazards and movement off): Peach's Castle DL, Congo Jungle DL, Hyrule Castle DL, Planet Zebes DL, Mushroom Kingdom DL and Final Destination DL; Yoshi's Island DL, Dream Land, Sector Z DL, Saffron City DL and Duel Zone DL; on the second page Meta Crystal DL, Winter Dream Land, Crateria DL, Deku Tree DL and Mute City DL; Dream Land Beta DL, Battlefield DL, Fray's Stage and Fray's Stage - Night. Two pages of 6 x 2, rows of 6 and 5, then 5 and 4, with Random after each page's bottom row (`STG-4MMH-43DE-TDKV-MM3H-XSR6-Q3EB-4MMN-7DNN-7Z45-0DVE-QACG`). Fray's Stage - Night isn't a Dream Land layout, but Remix files it as Fray's Stage's DL variant and players use it as one. Cool Cool Mountain DL is left out: its ice platforms make it play differently. |

The first two were the `stages-dream-land` and `stages-competitive` options; the option's `aliases` take a remembered one to its list (`stages-dream-land` with `skip-sss`).

Source: [`src/smash-remix-2.0.1-stage-list.asm`](src/smash-remix-2.0.1-stage-list.asm) (the fixed part); the list part is made by the client (see "Stage lists").

- Remix's "Stage Select Layout" toggle picks its normal layout or its tournament layout (`Stages.stage_table_tournament`, 5 pages of 18 stage ids). The option fixes the layout to tournament: the toggle's starting value, and its 12 reads in Remix's Stages code become a constant, so a loaded save or the settings menu can't switch back.
- The list goes into the tournament table (`table`), its page count (`pages`), the mode of each listed stage into `Stages.tournament_hazard_mode_table` (`modes`), which Remix applies on every hover and every Random pick, and the grid's size, icon positions, icon scale and cursor size into the grid block (`grid`), where Remix's `Stages.get_index_` was, and each page's shift into the page shift table (`shifts`), over the first words of `Stages.right_check_`'s L hazard toggle code, which never runs (the layout read before it is always the tournament layout, and nothing else jumps in). The per-page hazard exceptions in `Stages.get_stage_id_` (Dream Land, Yoshi's Island DL, Saffron City DL) are taken out.
- `Stages.add_stage_to_random_list_` adds a stage to Random's list when it's on the stage select's table, instead of by its random toggle and Tournament default, so Random never depends on toggles or save data.
- `Stages.swap_stage_` set the hazard mode after a tournament-layout Random pick but skipped the "don't freeze stage" flag (a Remix bug), so "movement off" on a Random pick followed the stage hovered before; the branch is taken out.
- Nothing it changes reads save data. Not covered: saved Whispy Mode, Saffron Pokemon rate, Camera Mode and Yoshi's Island cloud settings still load from a save.
- Checked headless against the unpatched ROM for 6 lists (1 stage, a full page, 2 pages with every mode, 85 stages, variants, the Competitive stages list), from emulated RAM: every icon of every page, Random draws, stage select off, direct picks and rematch (16/16 checks each), and with a non-default Remix save (17/17).
- The grid: the icon loop (`Render.draw_texture_grid_`), the cursor, the cursor's moves, the roulette and the page check (`check_valid_page_`) read the grid block, so the stage select draws C x R icons at its scale and positions, and draws nothing on a blank cell. The icon loop and the cursor add the page's shift (`page_shift_`, after `Stages.add_stage_to_random_list_`); R/Z only change the page's image pointer, and the grid's per-frame routine (`Render.update_live_grid_`) then draws the page again through the same loop. The cursor moves only between cells with a stage or Random, skipping blanks along its row or column, and a move with nowhere to go makes no sound. Opening the screen or switching page puts it on the nearest stage in its row, else the nearest by column in the first row from the top that has one. The roulette picks evenly among the page's stages. A blank or Random cell reads as Random in `Stages.get_stage_id_`. With one page, `setup_` doesn't draw the page row and R/Z do nothing. The fixed patches put Remix's 6 x 3 grid in the block, which the list's own block then replaces.
- Checked headless (angrylion, dynarec, cached and pure interpreter) for lists from 1 x 1 to 6 x 3, a row in the middle columns, a short bottom row with Random, a short second page and offset rows: every move from every stage cell, R/Z from every cell, the cursor's position and scale, 25 roulette spins and a pick that starts the match (all pass). A 6 x 3 list matches the old fixed part move for move, and its screenshot is pixel-identical. Not seen on GLideN64.

## Smash Remix 2.0.1: presets

| Preset | Options | With 4 players, also | Old ids (aliases) |
|---|---|---|---|
| Vanilla Tournament (`vanilla-tournament`) | `vanilla-css`, `stage-list` (Dream Land only), `skip-to-css`, `tournament-profile` | `teams-default` | `1v1-vanilla`, `teams-vanilla` |
| Remix Tournament (`remix-tournament`) | `skip-to-css`, `tournament-profile`, `stage-list` (Competitive stages) | `teams-default` | `1v1-remix`, `teams-remix` |

- Both start at character select with Remix tournament settings and a blank save.
- There's no separate teams preset: a match that starts with 4 players (players on the same PC count) starts on Team Battle, and players can still switch to free-for-all in the game's menu (`teams-default`). With 2 or 3, it starts on free-for-all. The preset adds the option at match start. Turning that switch on makes the set custom, starting on Team Battle with any number of players.
- Vanilla Tournament uses the Dream Land only list and keeps stage select enabled. Remix Tournament uses Competitive stages. Saved sets that used the old `tournament-layout` option load Competitive stages too.
- They replaced four presets (1v1 Vanilla, 1v1 Remix, Teams Vanilla, Teams Remix). A host whose last room was on one of those gets the tournament preset with the same roster.
- `audio-enhancements` is in neither preset.

## How the emulator reads packs

- It loads every `*.json` here (the installed `Data/GameOptions`), then the custom packs in the user's `GameOptions` folder in the config directory (`Config/GameOptions` in a portable install). A custom pack with the same `id` as a shipped one is skipped (logged); see "Custom packs".
- A pack needs `format` 1, an `id` of `[a-z0-9._-]` (up to 64), at least one `romMd5` (32 hex digits, any case) and at least one usable option. Unknown fields are ignored. A pack or option that breaks a rule is skipped and logged ("Game options: ..." in the debug log); the rest still load.
- Option ids are `[a-z0-9-]`, up to 32. Labels must be UTF-8 without control characters, up to 256 bytes. If two packs offer the same option id for a ROM, the first pack (shipped ones before the user's, each by file name) wins. The same goes for group and preset ids.
- `offset` can also be a plain JSON number (decimal). Hex in `expect`/`bytes` may be lowercase and may have spaces between bytes.
- One option has at most 256 patches and 64 KiB of patch bytes, and its patches must not overlap. A match carries at most 16 options and 64 KiB of patch bytes in all; options whose patches overlap can't be on together, and are treated as conflicting when the pack doesn't say so (logged).
- Clients from before presets take at most 8 options. A room with more than 8 on can't start, or take a late joiner, while one of them is seated, and a lobby server from before presets takes at most 8.
- `group` naming a group the pack doesn't list is ignored (logged). An id in `requires` or `conflicts` that names no option in the pack, or the option itself, is ignored (logged). An option that requires one that was skipped, or that would need two conflicting options on together, is skipped (logged).
- A preset is skipped (logged) when it names an option the pack doesn't have or skipped, turns on no options, or names a set that can't be on together: more than 16, more than 64 KiB, two that conflict or overlap, or one without an option it requires. A preset with another one's id, or with the same options and stage lists as an earlier one, is skipped too. So is one whose `withPlayers` isn't a list of entries with a `minPlayers` of 2, 3 or 4 (each at most once) and at least one usable option not named before (none with a `stageList` block), or makes a set like that for some player count; one that turns on an option with a `stageList` block without naming one of its preset lists in `stageLists`; and one whose `stageLists` isn't an object, names an option it doesn't turn on, or names a list the option doesn't have. Bad `aliases` entries are ignored (logged), and so is a `withPlayers` `description` that isn't a valid label.
- `saveData` with any value but `"blank"` is ignored (logged), and so are `hidden` and `retired` with anything but `true` or `false`.
- An option's alias is ignored (logged) when it isn't an id (or an object with one), is the option's own id or any option's id in the pack (skipped options too), is another alias's, has a `stageList` on an option without a `stageList` block or none (or one the option's lists don't have) on an option with one, names in `with` the option itself, an option with a `stageList` block or no usable option, or makes a set that can't be on together (one without what it requires, two that conflict). An alias whose id is an option another pack offers for the ROM, or whose `with` names options another pack took, isn't offered either.
- An option whose `stageList` breaks a rule is skipped (logged): a code prefix of 1-8 letters A-Z and a salt of 1-64 printable ASCII characters; the five ranges with offset and `expect`, not overlapping each other, the option's patches or 0x1000-0x101000, a 60-byte `grid` and `shifts` of 8 bytes per page of the table; `pageCells` 1-64, `columns` 1-6, `rows` 1-3, `columns` x `rows` at most `pageCells`, `random` and `blank` ids that differ, 1 to 7 whole pages in the table; `maxStages` 1 to what the pages hold (and 127); a page count wide enough; at least one stage, each with a unique id below the `modes` table's length that isn't the `random` or the `blank` id, and a name; every `variantOf` naming a base stage. A group or kind a stage names that isn't listed is ignored; an incomplete `icons` block is ignored (logged: names only). A preset list that breaks the rules, starts with `user-`, or has the id or the stages of an earlier one is left out (logged).
- When a match starts, the host's client checks the options again: one without an option it requires, two that conflict, or two that overlap keep the match from starting with that set.
- An option whose `extraRam` isn't a multiple of 0x1000 from 0x1000 to 0x100000 is skipped (logged).
- An option that changes ROM 0x1000-0x101000 must also patch all of the header CRCs (0x10-0x17), or it's skipped.
- The host checks every `expect` against its ROM file when the match starts. Every other client gets the option ids and makes the patches from its own pack, with their `expect` bytes, which the core checks when it patches the ROM; see "What a match carries".
