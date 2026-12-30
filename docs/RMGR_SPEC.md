# RMG-K Replay File Format (`.rmgr`) — Specification

**Status:** format version `7`. Readers also accept version `6` (§6).

## 1. Overview

A `.rmgr` file is a self-contained binary recording of one N64 match. It serves two distinct purposes, and most tools that use these files will want both:

1. **Best-effort deterministic replay** — the recorded controller inputs, together with the scene seed captured in `MatchSettings` (`sceneSeed`, §5.1; files from before `familyVersion` 3 have none) and the emulator settings, cheats, save data and ROM patches recorded in `SessionSettings`, `CheatCode`, `SaveData` and `RomPatch` (§4.4–§4.7), are enough to re-simulate the match from scratch, provided the replayer follows the procedure in §5.1. `rngSeed` alone is not enough. This is deterministic replay-from-inputs, not frame-perfect *live analysis without re-simulating*: it does not make any already-recorded state field (e.g. an item spawn that already happened) independently derivable without actually re-running that simulation.
2. **Direct analysis** — recorded game state (position, damage, stocks, action state, …) is enough to build stats, visualizations, or search tooling *without* re-running the emulator at all.

A recording is one of two kinds:

1. **Inputs only.** Player names, port slot types and controller inputs (§4). The format allows this for any N64 title, and it serves the same purpose as a `.krec`, scoped to a single recording session. RMG-K does not write these files: it records only the four recognized builds (§5), so every file it writes is of the second kind.
2. **Inputs plus game state.** Adds detailed per-frame game state for analysis and replay (§5). This needs a game family the recorder recognizes (§2.1); today that is `smash64`.

Two things distinguish this format from a plain input-recording format like `.krec`:

- **It's split into two layers.** A small **core** event set (player names, port slot types, controller inputs, match end) is defined for *any* N64 title — this layer alone makes a `.rmgr` file at least as useful as a `.krec` recording. A second, **game-family-specific extension** event set (position, damage, stocks, items, stage hazards, …) is recorded when the loaded ROM's game family is recognized by this recorder. A file with only the core layer (empty `gameFamily`) is valid and readers must accept it, but RMG-K writes no such files: it records only the four recognized builds and does nothing for other ROMs. See §2.1.
- **The event stream is compressed.** Per-frame data is highly redundant frame-to-frame, so the entire event stream (everything after the fixed header) is compressed as a single zlib stream (RFC 1950: a deflate stream with zlib's 2-byte header and Adler-32 trailer), written once when the match ends. See §3.4.

The design is modeled on [Slippi's `.slp` format](https://github.com/project-slippi/slippi-wiki/blob/master/SPEC.md) (Super Smash Bros. Melee / Dolphin) — a self-describing binary event stream — but is **not** byte-compatible with it, and deliberately drops or changes several of Slippi's choices.

**Target platform:** N64 titles specifically (the container format is not attempting to be console-agnostic) — see §2.1 for how it generalizes across *different* N64 titles rather than different consoles.

## 2. Design goals

- **Complete per-frame state, kept compact.** Every frame records the game state itself (position, damage, stocks, action state, …), so a reader can use it without reimplementing game logic. For example, each fighter's current damage is recorded on every frame, rather than recording hits and expecting the reader to add them up and reset when the player loses a stock. Compression keeps files small despite that redundancy: payloads are plain fixed-size layouts, and space is saved by compressing the stream, not by bit-packing or delta-encoding.
- **Robust versioning.** The container format and the game-specific data it records can both change without breaking compatibility. Every event is a 1-byte command code followed by a payload whose size the first event declares (`EventPayloads`), so a parser can skip events and trailing fields it doesn't know (§6). Each game family's event definitions are versioned separately from the container, and the header names the program that wrote the file and its version (§3.2).
- **Game-agnostic, with game families.** Core events are defined for any N64 title. A game family (§2.1) groups a game's regional variants and mods under one shared set of extension events, so a reader that supports the family reads every build in it.

**Non-goals:**

- **Live streaming.** The recorder buffers the match in memory and writes the file once, when the match ends, so a match can't be read while it is in progress, and a crash or force-quit mid-match leaves no file. Live reading could be added later (§9).

### 2.1 The core / game-family-extension split

Every `.rmgr` file from a current writer contains the **core** event set (older files may have fewer; see §6): `MatchStart` (player names, port slot types), `SessionSettings`, `CheatCode`, `SaveData` and `RomPatch` (the emulator settings, cheats, save data and ROM patches the match was played with, needed to reproduce it), `InputFrame` (controller state, one per seated port per frame), and `MatchEnd` (final frame count, end reason). This is deliberately close to a `.krec`-equivalent recording — enough to know who played, on which ports, and what they pressed, for any N64 title the format is applied to. RMG-K itself records only the recognized builds below, so each of its files also carries the extension layer.

A file *additionally* contains a **game-family extension** event set when `FileHeader.gameFamily` is non-empty — i.e. when this recorder specifically knows how to read that title's memory layout. Currently exactly one family is defined, `smash64` (§5), covering Smash Remix, vanilla SSB64 (NA and JP), and 19XXTE 1.6 (NA). A future family (e.g. Mario Kart 64) would define its own, entirely separate extension event set under its own `gameFamily` string — it would never carry Smash-only fields like `damagePercent` or `stocksRemaining`, the same way `smash64` files never carry fields a future racing-game family would need.

`gameFamily` is a coarser identity than `goodName` (§3.2): `goodName` pins down the exact ROM build a file came from; `gameFamily` tells a reader which extension event *definitions* apply, without that reader needing to maintain its own list of every `goodName` string that has ever meant "this is Smash." A new Smash Remix build is automatically readable by any tool that already understands `gameFamily == "smash64"`, with zero changes to that tool, the moment its recorder starts stamping that family string.

### 2.2 How `.rmgr` differs from Slippi's `.slp`

`.rmgr` keeps Slippi's self-describing, append-only event stream, but changes its container, write model, versioning and scope. Compared against the [Slippi replay spec](https://github.com/project-slippi/slippi-wiki/blob/master/SPEC.md).

| Aspect | .slp | .rmgr | Why |
| --- | --- | --- | --- |
| Container | UBJSON object: raw event bytes, then a metadata element (startAt, lastFrame, players, playedOn, consoleNick) | Fixed 152-byte binary header, then the event stream; no metadata block | Identity and timestamp are readable without parsing or decompressing the stream |
| Writing | Streamed during the game; the raw length stays 0 while writing, and the file can be read live | Buffered in memory, written once at match end | No seek-and-patch step, and the whole stream can be compressed. Cost: no live reading, and a crash leaves no file |
| Compression | None | Event stream compressed as one zlib stream | Per-frame data is highly redundant |
| Byte order | Big-endian | Little-endian | Matches the host platforms; structs are written as-is |
| Scope | Melee only | Any N64 title: core events always, game-family extension events when the game is recognized (RMG-K records only recognized builds) | One format across N64 games |
| Versioning | One major.minor.build version in Game Start covers every field | A container version, a version per game family's extension spec, and the writer's name and version | The container, a family's game data and the writer change independently, so each gets its own field |
| Event codes | 0x35–0x41; Event Payloads begins with its own byte size (3n+1) | 0x01–0x0F; Event Payloads begins with an entry count | Arbitrary; no practical difference. A count byte allows up to 255 event types; a 3n+1 size byte caps the list at 84 |
| Per-frame events | Frame Start, Pre-Frame, Post-Frame, Item Update, Frame Bookend | InputFrame (core); StateFrame, ItemUpdate, StageHazardUpdate, PauseFrame (smash64); no frame start or end markers | Inputs are game-agnostic; state and pause frames belong to the game family |
| RNG seed | In Game Start, every Frame Start and every Pre-Frame | `sceneSeed` once in MatchSettings (taken at the switch to the battle scene), plus an `RngSeed` event (§5.6) on the first frame and on every frame where the seed changed | Writing it only when it changes keeps the size small, since the seed changes on a minority of frames. A reader recovers the draw count by stepping the LCG |
| Inputs | Processed sticks and triggers (floats), processed and physical buttons, physical triggers, raw stick bytes | Raw controller state (u16 buttons, i8 stick X/Y) on every frame, human and CPU ports alike (`smash64` `familyVersion` 6+; versions 5 and earlier recorded processed fighter input on ongoing frames, `frame >= 1`) | The raw state is what the player actually pressed; the game's processed value is derived from it (§4.2). Raw state also preserves pause and pre-GO button holds |
| Player identity | Nametag, display name, connect code, Slippi UID | A 32-byte name per port, from netplay room data | Names come from netplay room metadata, which carries no stable player ID |
| Game end | Method (TIME!, GAME!, No Contest), LRAS initiator, placements | MatchEnd: aborted or normal; MatchResult: stocks remaining per port | Results are game-specific, so they live in the extension layer |
| Items | Spawn ID, owner, velocity, damage, expiration timer; up to 15 per frame | GObj address (can be reused), kind, position, scale | The other fields are not yet mapped in memory |
| Stage hazards | One event type per hazard, sent on change (Fountain of Dreams platforms, Whispy direction, Stadium transformations) | One bitmask event, sent every frame a hazard is active | New hazards claim bits rather than new event types |
| ID tables | Linked external spreadsheets | Listed in the spec | Tables are versioned with the spec and readable offline. Cost: a longer document |
| Unchanged | Event Payloads first; fields only appended; unknown events skipped by size | Same | Old and new parsers stay compatible |

## 3. File structure

```
+----------------+----------------------------------------+
| File Header    | 152 bytes, fixed, uncompressed          |
+----------------+----------------------------------------+
| Event Stream   | zlib-compressed block, decompresses     |
| (compressed)   | to the sequence of events described in  |
|                | §4/§5                                    |
+----------------+----------------------------------------+
```

There is no footer, no trailing metadata block, and no UBJSON/JSON wrapper of any kind. The header is followed immediately by exactly `compressedLength` bytes of zlib-compressed data — nothing before it, nothing after it, no framing around the compressed block itself.

### 3.1 File header (152 bytes)

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `char[4]` | `magic` | Always the ASCII bytes `R`, `M`, `G`, `R` (no NUL). |
| 0x04 | 1 | `u8` | `version` | Container format version. `7` for files written to this spec; readers also accept `6` (§6). |
| 0x05 | 2 | `u16` | `familyVersion` | Version of the `gameFamily` extension spec this file follows, e.g. `5` for the `smash64` events in §5. `0` when `gameFamily` is empty. See §3.2. |
| 0x07 | 1 | `u8` | `reserved` | Always zero. Reserved for future header fields. |
| 0x08 | 16 | `char[16]` | `gameFamily` | NUL-padded ASCII identifier for which game-family extension event set (§5) applies, e.g. `"smash64"`. **All-zero** (empty) for a core-only recording with no extension events, which is valid; RMG-K does not write these, since it records only recognized builds. Truncated if longer than 16 bytes (no defined family name is expected to need that much room). |
| 0x18 | 64 | `char[64]` | `goodName` | The recorded ROM's `GoodName` (mupen64plus-core's ROM database identity string), UTF-8, NUL-padded — not necessarily NUL-terminated if it fills the field. Truncated (at a character boundary, §7) if longer than 64 bytes. All-zero if the ROM database has no identity for the loaded ROM. |
| 0x58 | 32 | `char[32]` | `clientName` | Name and version of the program that wrote the file, UTF-8, NUL-padded — not necessarily NUL-terminated if it fills the field. For example `RMG-K v0.9.16` for a release, or `RMG-K vdev-2310-a1b2c3d4` for a development build (commit count and commit hash). See §3.2. |
| 0x78 | 8 | `u64` | `recordedAtEpochMillis` | Wall-clock time the recording started, **milliseconds** since the Unix epoch (UTC) — from `std::chrono::system_clock`. Independent of the filename's timestamp (§3.3), though the recorder writes the same instant to both (truncated to whole seconds there). |
| 0x80 | 4 | `u32` | `uncompressedLength` | Byte length of the event stream *after* decompression. Lets a reader preallocate its decompression output buffer instead of growing it dynamically. |
| 0x84 | 4 | `u32` | `compressedLength` | Byte length of the zlib-compressed block immediately following the header — i.e. `header_size (152) + compressedLength` is the total file size. Always correct on disk: because the whole match is buffered before anything is written, there is no "0 until finalized" convention, and no truncated-but-valid file is possible — see §2's buffering trade-off. |
| 0x88 | 16 | `u8[16]` | `fileId` | Random identifier of this file: an RFC 4122 version-4 UUID, stored as the 16 raw bytes in the order of its canonical hex string (so `123e4567-e89b-42d3-a456-426614174000` is stored as `12 3e 45 67 e8 9b 42 d3 a4 56 42 66 14 17 40 00`; byte `6` has high nibble `4`, byte `8` has top bits `10`). Generated once, when the file is created, and never derived from the file's content. It lets a tool recognise a file after its metadata has been edited and its bytes, hash and filename have changed. It identifies the *file*, not the match: in netplay, each player's recording of the same match has a different `fileId`. Editing and creation rules are in §6. |

### 3.2 `gameFamily`, `familyVersion`, `goodName` and `clientName`

Four header fields describe what produced a file. Each answers a different question:

- **`gameFamily`** says *which extension event definitions apply*. It changes rarely. Empty means core events only; RMG-K does not write such files.
- **`familyVersion`** says *which version of that family's extension spec* the file follows. It is bumped whenever the family's event definitions change, for example when a new event type or a new trailing field is added to the `smash64` events. Every build in a family shares one numbering, so `smash64` version 2 means the same events for every `goodName`. Every build writes the full layout for its family version. When a field doesn't exist in a particular ROM (vanilla SSB64 has none of Smash Remix's gameplay settings, for example), the writer stores `0` there, and `goodName` tells a reader whether that `0` is a real value. `0` when `gameFamily` is empty.
- **`goodName`** says *which exact ROM build* produced the file. `SmashRemix2.0.1` and a hypothetical `SmashRemix2.0.2` are different `goodName`s under the same `gameFamily`, because their memory layouts can differ. It never changes for a given ROM.
- **`clientName`** says *which program and version wrote the file*, such as `RMG-K v0.9.16`. When a writer bug is fixed (for example, a field read from the wrong memory offset), readers can use `clientName` to tell affected files from fixed ones. A fix like that changes no event definition, so it doesn't bump `familyVersion`.

A reader should check `gameFamily` and `familyVersion` before trusting an extension event's meaning — including not only appended fields and new event codes, but also domain changes to existing events such as `smash64` `familyVersion` 4's negative countdown frames (§4.2, §6) — and can use `goodName` and `clientName` to apply build-specific rules or work around known writer bugs. Core events in core-only files (`gameFamily` empty) need none of this: they're valid to read regardless of these fields.

### 3.3 Filename convention

Not part of the on-disk format itself (a reader must not depend on it — the header's own `recordedAtEpochMillis` is the source of truth for when a recording started), but the recorder names files `YYYYMMDD-HHMMSS[-Player1][-Player2]...-<id>.rmgr` — 4-digit year, 24-hour clock, local time, one hyphen-joined segment per seated player's name (each sourced from `MatchStart.playerNames`, capped at 24 bytes, never splitting a UTF-8 character, filesystem-unsafe characters replaced with `_`), then the first 8 hex digits of the header's `fileId`. The ID keeps names unique when recordings from different people or sessions are put together, for example two players' recordings of the same match. The timestamp reflects the same instant written to `recordedAtEpochMillis`, just truncated to whole seconds and rendered as local wall-clock time instead of a UTC epoch value.

If that name is somehow already taken, the recorder appends `-2`, `-3`, ... before the extension until it finds a free name, rather than overwriting an existing file.

RMG-K writes files to a `Replays` folder: in portable mode, next to the program; otherwise in the user data folder (`$XDG_DATA_HOME/RMG/Replays` on Linux, defaulting to `~/.local/share/RMG/Replays`; `%APPDATA%\RMG\Replays` on Windows).

Inside it, each session (from starting the game to closing it) has its own folder, in a folder for the year the session started:

```
Replays/
  2026/
    20261227-200000-Alice-Bob/
      20261227-200130-Alice-Bob-3f9a0c71.rmgr
      20261227-200512-Alice-Bob-b20e6d48.rmgr
```

The session folder is named like a file without the ID, from the time the session started and the players of its first recorded match, and keeps that name if the players change. It is created when that match is written, so a session with no recorded match has none. On Windows the player names in the folder's name are shortened when a file with the longest possible name might not fit in the path length limit. As with file names, a reader must not depend on this layout.

### 3.4 Compression

Everything after the 152-byte header is one zlib stream (RFC 1950), covering the entire event stream — `EventPayloads` through the final `MatchEnd`/`MatchResult`. It is not raw deflate (RFC 1951) or gzip (RFC 1952): decompress it with zlib's `uncompress`/`inflate` using the default window bits, or the equivalent in other languages (for example `zlib.decompress` in Python, `inflateSync` in Node.js). Compressed at the highest available level; this only costs CPU time once, at match end, not per frame, since the recorder buffers events in memory during the match rather than compressing incrementally.

The header itself is **not** compressed — `magic`, `version`, `gameFamily`, `familyVersion`, `clientName`, `goodName`, and the timestamp fields are readable by any tool without decompressing anything, which matters for a file browser or library UI that wants to list many recordings' identity/timestamp without paying the cost of decompressing each one's (much larger) event stream.

A reader decompresses exactly `compressedLength` bytes starting at file offset `152` (`0x98`) for version `7`, or `136` (`0x88`) for version `6` (§6) and should get back exactly `uncompressedLength` bytes of event-stream data to parse as described below. There is no partial-file/truncated-recording case to handle for the event stream itself: because the whole match is buffered before any of this is written, a `.rmgr` file on disk is either the complete, valid output of a match that reached `MatchEnd`, or the file doesn't exist at all.

## 4. Core events

Present in every file from a current writer (older files may lack some; §6).

### 4.1 Match Start — code `0x02`

Written exactly once, as the first event after `EventPayloads`, and followed immediately by `SessionSettings` (§4.4), the `CheatCode` events (§4.5), the `SaveData` events (§4.6) and the `RomPatch` events (§4.7). Player display names are sourced from netplay room metadata (RMG-K's own slot-indexed name table, populated by every netplay path), never from any in-game name tag — for an offline match, or a port with no assigned name, the corresponding `playerNames` entry is all zero bytes.

Payload size: **132 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 128 | `char[4][32]` | `playerNames` | 4× a 32-byte, NUL-padded (not necessarily NUL-terminated if the name fills all 32 bytes) **UTF-8** name string, port 0-3 in order. The 32 bytes are a byte limit, not a character limit: a longer name is cut at a character boundary, so no field ends in half a character. These are the names at the start of the match: in an RMG-K rollback room, players can swap ports or take over a free one mid-match, which the file does not record, so from then on a port's inputs can be another player's. |
| 0x80 | 4 | `u8[4]` | `slotType` | Per port 0-3: `0` human, `1` CPU, `2` empty. |

Game-family-specific match settings (stage, character, stock count, damage ratio, items, teams, handicap, CPU difficulty, …) are **not** part of this event — see `MatchSettings` (§5.1) for the `smash64` extension equivalent. A game-agnostic reader (or a recognized-but-not-yet-supported title) has everything it needs from `MatchStart`/`InputFrame`/`MatchEnd` alone to reconstruct who played what inputs, on which ports.

### 4.2 Input Frame — code `0x03`

Input-side data for one simulated frame, one event per seated port per frame.

Named `InputFrame` rather than "Pre-Frame" since this event has no game-family-specific counterpart to be "pre-" relative to — it's the entire core per-frame input record, full stop.

Payload size: **9 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | Signed frame counter, monotonically increasing, one recorded frame per emulated frame in which the simulation ran. `0` is the first frame the match enters the "ongoing" game state ("GO"). Core-only files (empty `gameFamily`) and `smash64` `familyVersion` 3 or earlier start at `0`. From `smash64` `familyVersion` 4, pre-match countdown frames before "GO" are recorded with negative indices `-N`..`-1`, counting back from `0` (paused frames do not advance this counter — see §5.7). |
| 0x04 | 1 | `u8` | `port` | `0`-`3`. |
| 0x05 | 2 | `u16` | `buttons` | Button bitmask. See §8.4 and the source distinction below. |
| 0x07 | 1 | `i8` | `stickX` | Stick X, signed. |
| 0x08 | 1 | `i8` | `stickY` | Stick Y, signed. |

**Countdown frame numbering (`smash64` `familyVersion` 4).** `N` is not a fixed constant: a full vanilla VS countdown is roughly 390 frames (90 entry frames plus 300 countdown frames), while Smash Remix and Sudden Death produce different counts. Recording begins at the first `game_status == 0` frame the recorder sees (once seated fighters exist); **readers must not assume any particular value of `N`**. Because the recorder only learns `N` when `game_status` transitions to `1` ("GO"), it buffers countdown frames in memory and renumbers them `-N`..`-1` at GO. If emulation stops, is reset, or the session ends before GO ever arrives (START does nothing during the countdown, so a match cannot be quit in-game before GO), the `M` recorded countdown frames are numbered `-M`..`-1` and `MatchEnd.finalFrame` is `-1` (§4.3).

**Default meaning.** Unless a game family says otherwise, `InputFrame` holds the raw controller state the game read on that frame: the button bitmask and the two stick axes as the controller reported them, before any processing the game applies to produce a character's input.

**`smash64` `familyVersion` 6 and later: raw on every frame.** `InputFrame` records `gSYControllerDevices[port]` (`button_hold`, `stick_range.x`, `stick_range.y`) on every frame — countdown (`frame < 0`), GO (`frame == 0`) and ongoing (`frame >= 1`) — read at the same point as `PauseFrame` (§5.7), so it is the value the game consumed on that frame. One event is still written per seated port per frame, including CPU ports; a CPU port records whatever its pad reports, normally neutral (`0, 0, 0`), **not** the AI's synthesized input (the AI input is no longer recorded). The payload size is unchanged. Because the same source is used throughout, there is no change of representation at the countdown/GO/ongoing boundaries, and button-edge analysis across them is exact (notably START held through frames `-1` and `0` into frame `1`).

**Deriving the game's processed human input from raw (`smash64`).** This derivation applies to a human port whose Smash Remix `DpadControl` and `DpadFunctions` settings are both `0` (always true on vanilla NA/JP and 19XXTE). With `DpadControl` non-zero it does not hold: Remix's `set_R_macro` (hook `0x800E12FC`, `src/css/DpadControl.asm`) expands `R` to `A|L` (`0x8020`) instead of `A|Z`; the Stickless modes map the D-pad to the stick at fighter level in `DpadFunctions` (`src/css/DpadFunctions.asm`); and Stick Swap is likewise finished there. For such ports the processed input cannot be recovered with the steps below. For an eligible port, `ftMainProcUpdateInterrupt` (`src/ft/ftmain.c`) builds the fighter's input (`FTStruct->input.pl`) from the raw pad in this order: (1) if `buttons & 0x0010` (`R`), set `A|Z` too (`buttons |= 0x8000 | 0x2000`); (2) clamp `stickX` and `stickY` each to `[-80, +80]`; (3) if the match's `backupErrorFlags` (`MatchSettings`, §5.1; `gSCManagerBackupData.error_flags`) has bit `0x02` (`LBBACKUP_ERROR_HALFSTICKRANGE`, an anti-piracy flag) set, halve each clamped axis with truncation toward zero. A fighter that is control-locked (`fp->is_control_disable`, which includes the entire pre-match countdown and frame `0`, see below) does not update `input.pl` at all, so its processed input is all zeros on those frames. Taps and releases are the per-frame difference of the derived hold masks, except while the fighter is in hitlag (`hitlag_tics != 0`): then `ftMainProcUpdateInterrupt` ORs each new tap and release into `button_tap` / `button_release` instead of replacing them, so they accumulate over the hitlag frames and are replaced on the first frame after it ends. CPU ports are not recorded as AI output; a viewer that needs a CPU's input must re-simulate (§5.1).

**Smash Remix and raw input.** On Smash Remix (source line numbers here are for 2.0.1; 2.0.0 is identical, and 1.5.2 works the same way but has no Single Button Mode), the recorded value is the post-delay, post-remap pad that the game's own code reads, which is mostly what the player pressed but not always. Remix's source (`JSsixtyfour/smashremix`, revision `5e04fe7`) applies these steps *before* `gSYControllerDevices` is read by the recorder: (a) the per-port **`InputDelay`** (`RemixSettings` `kind 1` index `9`, `0..12` frames) is applied inside the routine that writes `gSYControllerDevices` (`src/InputDelay.asm`, `apply_input_delay_`, hook at `0x80003FF8`, lines 18-114: it keeps a ring buffer of the last 12 frames of `button_hold`, `button_tap`, turbo, `button_release` and the stick bytes per port and substitutes the value from `delay` frames ago), so **the recorded raw input is already delayed by `InputDelay` frames relative to the physical press** (input delay of `d` means the physical press was `d` frames earlier than the recorded frame); (b) immediately afterwards, the hook at `0x80004000` (`src/css/DpadControl.asm`, `css_cursor_and_dpad_controls_`, lines 126-460) rewrites the same values for ports whose **`DpadControl`** setting (`kind 1` index `16`, `0..4`) is non-zero ("Stick Swap" swaps D-pad and stick globally; only value `2`, "Stickless", zeroes the stick at this level during unpaused matches, while value `4`, "Stickless J", does not (`_SNJ_clear_x_y`); related CSS cursor handling) and chains into **Single Button Mode** (`src/SingleButtonMode.asm`, `_check_toggle`, lines 14-105, gated on the `singleButtonMode` toggle, `MatchSettings` offset `0x3F`, §5.1), which, during matches, masks off every button except the chosen one (`A`, `B` or `R`) plus `START` and the D-pad, and in the "+C" modes the C buttons as well. After that, in the fighter's own input handling (a hook at `0x800E1330` inside the routine that turns the pad's button bitmask into a player's input, `src/css/DpadFunctions.asm`, `dpad_macro_check_`, from line 29, which finishes the `DpadControl` stick swap and also applies **`DpadFunctions`** ("Dpad map" macros, `kind 1` index `15`)), a D-pad press is mapped to smash/tilt/special stick-and-button inputs for human fighters. This happens *after* `gSYControllerDevices` is read, so it changes the fighter's input but **not** the recorded raw state. The `Hold To Pause` toggle (`src/Pause.asm`, `hold_`, hook at `0x8011408C`) only gates the pause decision on START and does not change the pad. A viewer that wants what a player physically pressed must therefore (1) shift each port's recorded input back by that port's `InputDelay`, and (2) treat ports with a non-zero `DpadControl`, a non-zero `singleButtonMode`, or a non-zero `DpadFunctions` as having a pad that does not equal the physical controller (for the first two, the recorded pad is already rewritten; for `DpadFunctions` the D-pad mapping is applied only at fighter level, and `DpadControl`'s `R` macro is likewise finished there (`set_R_macro`), so the plain derivation in this section does not reproduce those inputs). With all four settings at `0` (the default), the recorded pad is the physical pad delayed by nothing. Vanilla NA/JP and 19XXTE have none of these hooks.

**Older `familyVersion` (5 and earlier).** Ongoing frames (`frame >= 1`, and `frame == 0` in `familyVersion` 3 and earlier) read `FTStruct->input.pl`, the game's processed fighter input struct — the one representation available uniformly for both human and CPU ports. For human ports, `input.pl` differs from raw controller state: holding `R` (`0x0010`) also sets `A|Z` (`0x8000 | 0x2000`), and `stickX`/`stickY` are clamped to `[-80, +80]` (and halved if the anti-piracy `LBBACKUP_ERROR_HALFSTICKRANGE` flag is set; versions 5 and earlier did not record that flag). For CPU ports, `input.pl` carries the AI's synthesized inputs (`ftComputerProcessAll`). Readers must branch on `familyVersion`: files with `familyVersion <= 5` keep the meaning in this paragraph and the next one.


*`familyVersion` 4 and 5.* Through the entire pre-match countdown (`frame < 0`) **and on frame `0` itself**, however, every fighter is control-locked (`fp->is_control_disable == TRUE` from `ftParamLockPlayerControl`, `src/ft/ftmanager.c`), so `FTStruct->input.pl` is never updated and reads all zeros. On frame `0` ("GO"), `ftMainProcUpdateInterrupt` (GObj link `3`, priority `5`) executes *before* `ifCommonCountdownThread` (link `11`, priority `5`, ordered after link `3` by `gcLinkGObjProcess`) calls `ifCommonAnnounceGoSetStatus()` to unlock control and set `game_status = 1`. Consequently, in `smash64` `familyVersion` 4 and 5, `InputFrame` for `frame <= 0` (countdown `-N`..`-1` and GO frame `0`) records raw device state from `gSYControllerDevices[port]` (`button_hold`, `stick_range.x`, `stick_range.y` — the same source and timing as `PauseFrame`, §5.7, without `R`→`A|Z` expansion or `±80` clamping) so that button holds across GO (notably START held through frames `-1` and `0` into frame `1`, which must not trigger a pause on frame `1`) preserve exact edge detection during re-simulation. **Transition warning (`0`→`1`, `familyVersion` 4 and 5 only; gone in `familyVersion` 6, where every frame is raw):** because frame `0` is raw device state and frame `1` is processed `FTStruct->input.pl`, press-edge analysis across `0`→`1` can observe a synthetic `A`/`Z` press (raw `R` on frame `0` becoming processed `R|A|Z` on frame `1`) and a stick step down to `±80` if the stick exceeded `±80` on frame `0`.

### 4.3 Match End — code `0x05`

Written exactly once, as the last core event in the stream. In a game-family file, the family's own end events (such as `smash64`'s `MatchResult`, §5.5) may follow it.

Payload size: **5 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `finalFrame` | The last ongoing `frame` (`>= 0`) recorded for this match (the ongoing-frame count minus 1, even if no `InputFrame` was written on that frame), or `-1` if emulation stopped, was reset, or the session ended before reaching frame `0` ("GO") — unaffected by negative countdown frames or `PauseFrame` events. (Writers before `smash64` `familyVersion` 4 wrote `0` when zero frames were recorded.) |
| 0x04 | 1 | `u8` | `endReason` | `0` aborted (match reset, screen exit, or the emulator/process stopped mid-match — these causes are not currently distinguished), `1` normal end. |

Final per-port results (e.g. Smash's stocks-remaining placements) are not a universal concept across N64 titles and are **not** part of this event — see `MatchResult` (§5.5) for the `smash64` extension equivalent.

### 4.4 Session Settings — code `0x0A`

Written exactly once, immediately after `MatchStart`. The emulator settings the match was recorded under. They change the emulated hardware's timing or memory, so replaying the same inputs under different values can drift or desync (a different `countPerOp` shifts menu timing by several frames, for example). The writer reads each value from the running emulator core, where it has already been resolved, so it is right however the session was started: offline, a lobby or Kaillera match. RMG-K does not record while playing back a `.krec` or spectating, so those sessions produce no file.

Payload size: **81 bytes** (16 before the diagnostic fields at `0x10`–`0x50` were appended; a reader takes the size from `EventPayloads` and reads only the fields that fit).

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `u32` | `countPerOp` | The counter factor (CP0 `Count` cycles per emulated instruction) used by the core during the recorded match. When replaying a match in the emulator, the core's `CountPerOp` must be set to this value. |
| 0x04 | 4 | `u32` | `countPerOpDenomPot` | The core's `CountPerOpDenomPot` setting (overclock: cycles per update are divided by 2^n), limited to `31` as the core does. |
| 0x08 | 4 | `i32` | `siDmaDuration` | The effective SI DMA duration: the core's `SiDmaDuration` setting if it is `0` or greater, otherwise the ROM database's value. |
| 0x0C | 1 | `u8` | `expansionPak` | `1` if the 4MB Expansion Pak was installed (8MB RDRAM), `0` if it was disabled. Disabled if either the ROM database or the core's `DisableExtraMem` setting says so. |
| 0x0D | 1 | `u8` | `saveType` | The ROM's save type, as mupen64plus-core numbers it: `0` EEPROM 4Kbit, `1` EEPROM 16Kbit, `2` SRAM, `3` FlashRAM, `4` Controller Pak, `5` none. |
| 0x0E | 1 | `u8` | `randomizeInterrupt` | `1` if the core added random `0`–`63` cycle jitter to PI/SI interrupt timing (the core's offline default; forced to `0` in synced netplay). Replayers should run with `0` for determinism; in testing, SSB64 VS matches recorded offline with `1` reproduced identically when replayed with `0` (battle logic is paced by the video interrupt), though games or loading paths sensitive to PI/SI DMA completion timing may only reproduce when both sides use `0`. |
| 0x0F | 1 | `u8` | `saveSource` | Where the game's save data (the cartridge's EEPROM, SRAM or FlashRAM) came from: the most recent thing that set the cartridge's save memory before this match. `0` this player's own save files, `1` a blank save (as in synced netplay without shared save data), `2` a save supplied by the session and given to every player (for example a rollback room's host save), `3` an emulator state that replaced the save memory (a netplay late join, or a savestate that carries save memory). Other values are reserved: read them as *unknown*. Write `1` when the ROM has no save (`saveType == 5`). This is provenance only: when `SaveData` (§4.6) is present, its contents are what the game used. |
| 0x10 | 32 | UTF-8 | `gfxPlugin` | Recorded for diagnosis; not known to affect Smash 64 gameplay. The graphics plugin in use: its file name without directory and without the platform extension (`.dll`, `.so` or `.dylib`), so Windows `mupen64plus-video-GLideN64.dll` and Linux `mupen64plus-video-GLideN64.so` both give `mupen64plus-video-GLideN64`. UTF-8 (§7), NUL-padded; a 32-byte name has no terminator, and a longer one is cut at a character boundary within 32 bytes. The file name's case is preserved, so readers should compare ids case-insensitively. All zeros if unknown. The graphics plugin determines frame buffer behaviour (see `frameBufferEmulation`). |
| 0x30 | 32 | UTF-8 | `rspPlugin` | Recorded for diagnosis; not known to affect Smash 64 gameplay. The RSP plugin in use, in the same form as `gfxPlugin`. HLE and LLE RSP plugins can differ in when RSP tasks complete and so in interrupt timing. In synced netplay the RSP plugin is the one RMG-K switched to for the session, not the one in the user's settings. |
| 0x50 | 1 | `u8` | `frameBufferEmulation` | Recorded for diagnosis; not known to affect Smash 64 gameplay. Whether the graphics plugin's frame buffer emulation was on: `0` off, `1` on, `0xFF` unknown or not applicable (the plugin has no such setting, as with ParaLLEl-RDP and angrylion-rdp-plus, or it was not loaded). With it on, the plugin writes rendered frames back into RDRAM, which changes memory contents. Smash 64 reads the frame buffer only to draw the results-screen transition (`lbTransitionSetupTransition` copies the frame out of RDRAM), not for game logic, but that copy lands in RDRAM, so RAM hashes and desync comparisons between peers with different settings can differ. For GLideN64 it is the user's setting for the ROM (per-game custom settings included), read at match start, when this event is written. GLideN64 also turns it on by itself for a moment around that results-screen transition when the user keeps it off (only for Smash 64 (U) and Smash Remix, with `enableForTransitions` on and a depth-compare/MSAA combination that allows it); that is not counted here. RMG-K's enhanced frame buffer is not counted either: it leaves RDRAM as it is with frame buffer emulation off. `0xFF` for ParaLLEl-RDP and angrylion-rdp-plus means not applicable: those low-level RDP plugins always keep RDRAM accurate, so they behave like "on". |

**Placement.** The event comes right after `MatchStart` rather than first because `MatchStart` stays the first event after `EventPayloads`, and because the settings are only needed once, before any per-frame event. Readers parse the whole decompressed stream anyway, so the position only matters for being stable.

**Absence.** A file whose `EventPayloads` doesn't declare code `0x0A` was written before this event existed: its settings are *unknown*, not defaults.

**`saveSource` and `SaveData` go together.** A writer that writes `saveSource` must declare code `0x0E` in `EventPayloads`, even when it writes no `SaveData` events. Some early writers recorded only the core's "disable save file loading" setting in this byte, under the name `saveLoadingDisabled`, and did not declare `0x0E`. In such a file (`0x0A` declared, `0x0E` not), read `0` as this player's own save files and `1` as *blank or supplied by the session* (synced netplay turns that setting on even when a room shares the host's save).

### 4.5 Cheat Code — code `0x0B`

The GameShark cheats in effect, one event per code. Events are fixed-size, so a cheat with several codes is several events sharing one `cheatIndex`. Cheats change the game's memory, so a replay has to apply the same ones.

Payload size: **14 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | The first frame (same counter as `InputFrame.frame`) this code is in effect from. `0` for every code that was already applied when the match started. |
| 0x04 | 2 | `u16` | `cheatIndex` | Groups the codes of one cheat: they share an index, which counts up from `0` in the order the cheats were applied. `0xFFFF` is the "no cheats" marker, below. |
| 0x06 | 4 | `u32` | `address` | The code's address word as handed to the core, with the GameShark code type in the top byte. |
| 0x0A | 4 | `u32` | `value` | The code's value word as handed to the core. For a cheat with a user-selected option, the option is already combined into the value, so a reader doesn't need the option tables. |

**Reconstructing the active list.** Group the `CheatCode` events by `frame`. The list in effect at frame `F` is the group with the greatest `frame` that is less than or equal to `F` — or, if `F` precedes every group (for example, negative countdown frames when the earliest group has `frame == 0`), the earliest group — replacing any earlier group completely, rather than adding to it. Within a group, apply the codes in stream order (conditional GameShark codes act on the code after them, so order matters), and use `cheatIndex` to tell where one cheat ends and the next begins. A group that consists of one event with `cheatIndex == 0xFFFF` (`address` and `value` zero) means *no cheats from this frame on*.

- **No cheats:** no `CheatCode` events at all, in a file whose `EventPayloads` declares code `0x0B`. Every file from a writer that supports this event declares it, with or without cheats.
- **Unknown:** a file that doesn't declare code `0x0B` predates cheat recording. Its cheats are unknown.
- **Changes mid-match:** the format supports them (a new group at the frame of the change), but **the current writer records only the cheats in effect when the match starts**, all with `frame` `0`. Cheats changed from the cheat dialog while a match is running are not recorded. A reader must still handle later groups and the `0xFFFF` marker, so files from a writer that adds this later need no new reader.

Cheats are recorded as applied to the core, not as the player's cheat list: a cheat that is enabled but skipped (for example one with a missing option) isn't applied and isn't recorded. The GameShark-button state isn't recorded either; synced netplay doesn't allow pressing it.

### 4.6 Save Data — code `0x0E`

The contents of the game's save memory. N64 games keep unlocks, options and progress there and can read it at any time, so a replay may need the same save to reproduce a match, and a session that starts a game from a chosen save needs it recorded. Saves can be up to 128 KB, so the contents are split across fixed-size events. Each event carries one chunk of one save kind.

Payload size: **272 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | The first frame (same counter as `InputFrame.frame`) these contents are in effect from. `0` for the save as it was when the match started. |
| 0x04 | 1 | `u8` | `kind` | Which save memory: `0` EEPROM, `1` SRAM, `2` FlashRAM, `3`–`6` the Controller Pak in port `0`–`3`. Other values are reserved; skip events with a kind you don't know. This is not the same numbering as `SessionSettings.saveType` (§4.4); when the two disagree, `SaveData` is what the game used. |
| 0x05 | 3 | `u8[3]` | `reserved` | Always zero. |
| 0x08 | 4 | `u32` | `totalSize` | Size in bytes of this kind's whole contents. `0` means this kind has no contents from `frame` on; that is written as exactly one event with `offset` `0` and `data` all zero. |
| 0x0C | 4 | `u32` | `offset` | Where this chunk starts within the contents, a multiple of 256. |
| 0x10 | 256 | `u8[256]` | `data` | The chunk, in the cartridge's own byte order: `data[i]` is the byte at save address `offset + i`, as the N64 sees it. Bytes past `totalSize` are zero. |

**Reconstructing a save.** Group the events by `frame` and `kind`. A group holds exactly `ceil(totalSize / 256)` chunks (one when `totalSize` is `0`), consecutive in the stream, in ascending `offset` with no gaps or repeats, all with the same `totalSize`. It replaces that kind's contents completely from its `frame` on. A group that breaks any of these rules is invalid: treat that kind as unknown. The contents in effect at frame `F` are, for each kind, the group with the greatest `frame` that is less than or equal to `F`, or the earliest group if `F` precedes them all (as for `CheatCode`, §4.5). The save as it was when the match started has `frame` `0` and so also applies to negative countdown frames (§4.2).

- **Recorded:** the file declares code `0x0E` and has events. Kinds with no events didn't exist or were not recorded.
- **Not recorded:** the file declares code `0x0E` but has no events. The writer chose not to include the save, so its contents are unknown, even when `saveSource == 1`. Writers should include blank saves too: mupen64plus-core fills blank save memory with `0xFF`, which compresses to almost nothing.
- **Unknown:** a file that doesn't declare code `0x0E` predates this event.
- **Changes mid-match:** the format supports them (a new group at the frame of the change). A writer may record only the save as it was when the match started, with `frame` `0`, and only the cartridge kinds (`0`–`2`); RMG-K does both. A reader must still handle later groups and Controller Pak kinds.

The contents are the emulated save memory when the recorder opened the file, which is what the game itself reads, whatever `saveSource` says it came from. mupen64plus-core keeps SRAM and FlashRAM in host word order (it accesses them with the `^ S8` byte swizzle), so a writer built on it must undo that swizzle to produce the cartridge byte order above; it keeps EEPROM in order. The whole event stream is compressed (§3.4), so a blank or mostly empty save costs little.

### 4.7 ROM Patch — code `0x10`

A change the emulator made to the ROM in memory before the game booted. `goodName` (§3.2) names the ROM as it was on disk, so a file with these events was not played on exactly that ROM: re-simulating it needs the same patches, and an analysis may want to group matches by them. Placed after `SaveData` and before any game-family event, one event per change.

Payload size: **300 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 1 | `u8` | `kind` | `1` game fix, `2` game option. Other values are reserved: the ROM was changed in a way this reader doesn't know. |
| 0x01 | 1 | `u8` | `fixNumber` | `kind` `1`: which fix, below. `0` for `kind` `2`. |
| 0x02 | 2 | `u8[2]` | `reserved` | Always zero. |
| 0x04 | 8 | `u64` | `hash` | Hash of the patches as they were applied, below. |
| 0x0C | 32 | UTF-8 | `id` | `kind` `2`: the option's id, for example `j-gameplay`. NUL-padded; a 32-byte id has no terminator. All zeros for `kind` `1`. |
| 0x2C | 256 | UTF-8 | `param` | `kind` `2`: what the host picked, for an option that takes a choice (a stage list's share code). NUL-padded, all zeros if there is none. All zeros for `kind` `1`. |

**`hash`** is the 64-bit FNV-1a hash (offset basis `0xCBF29CE484222325`, prime `0x100000001B3`) over the patches, sorted by ROM offset. For each patch it covers the offset (`u32` little-endian, counting bytes in `.z64` order), the length (`u32` little-endian), and the bytes written. For a game option that uses extra RAM, the amount follows at the end (`u32` little-endian). A replayer must make the patches itself and refuse to replay if the hash differs.

**Game fixes** are small patches for bugs that make a game run differently from PC to PC, and for glaring mistakes in a ROM hack's release that its next one fixes. RMG-K has them on by default, offline too, so most files have this event. One event is written per fix, and only if it was applied.

| `fixNumber` | Fix |
| --: | --- |
| 0 | Smash 64's VS character select screen stops its controller search at the controller count, instead of reading past the end of the list. No effect during a match. |
| 1 | Smash Remix 2.0.1 only: DK's cargo pick-up damage (and Marina's, which shares the code) goes stale. |
| 2 | Smash Remix 2.0.1 only: Remix's Japanese characters and its Shield Stun: Japanese setting match the Japanese release in more places (hitboxes, landing lag, projectile lifetime, reflected item damage, shield stun, clank rebound, hit sounds). |

The patches of fix `0`, as ROM offset (`.z64` order) and the bytes written:

| Builds | `hash` | Patches |
| --- | --- | --- |
| All recognized builds (§5) except vanilla JP | `0x9E715E6BE0CBA88C` | `0x13852C`: `8CA551A0`; `0x138544`: `10A0000C`; `0x138570`: `1485FFF9` |
| Vanilla JP | `0xFEAC955EED3527F7` | `0x1393BC`: `8CA55190`; `0x1393D4`: `10A0000C`; `0x139400`: `1485FFF9` |

Fixes `1` and `2` are for Smash Remix 2.0.1 alone:

| `fixNumber` | `hash` | Patches |
| --: | --- | --- |
| 1 | `0xB88D4079C74378CB` | `0x0C9004`: `8E260288` |
| 2 | `0x5033AC26E99B921C` | 15 patches, 744 bytes: `kRemixJapanese` in `Source/RMG-Core/GameFixesSmashRemix.inc`. Each run of consecutive words is one patch. |

Both change code in ROM `0x1000`-`0x101000`, which the game checksums as it boots. After applying them (and any options), recompute the header's two CRC words at `0x10` for the patched ROM (the usual N64 ROM checksum, here for CIC 6103), or the game stops at boot. The new CRC words aren't in `hash`. RMG-K's core does this in `M64CMD_ROM_PATCH`.

A released fix keeps its number and its patches; a changed fix gets a new number. So a file with another `hash` for a fix on these builds was written by a version of RMG-K that broke that rule or was modified; `clientName` (§3.2) says which version.

**Game options** are rule and convenience changes the host of a rollback room picks, such as `j-gameplay` or a stage list for Smash Remix 2.0.1. The patches themselves are not in the file: they come from RMG-K's option packs (`Data/GameOptions`), where a released id's patches never change. `hash` is the one RMG-K also carries in a match and in a `.krec`. Options are listed in the order the match carried them.

- **Not patched:** the file declares code `0x10` and has no events.
- **Unknown:** a file that doesn't declare code `0x10` predates this event.

## 5. `smash64` game-family extension events

Present only when `FileHeader.gameFamily == "smash64"`, except `EventPayloads` (§5.0), which every file has. The events below are `smash64` family version `7` (`FileHeader.familyVersion == 7`). Readers must also accept earlier versions (including `familyVersion` 6, which lacks `holderPort` (33-byte `ItemUpdate`), `familyVersion` 5, which lacks `backupErrorFlags` and records processed fighter input on ongoing frames, `familyVersion` 4, which lacks `RemixSettings`, `sceneFrameCounter`, and `itemToggles`, and `familyVersion` 3, which also lacks negative countdown frames and `PauseFrame` events); see §6.

**Recognized builds.** The recorder recognizes 6 builds by ROM MD5 (writing their canonical `mupen64plus.ini` `GoodName` to `FileHeader.goodName` per §3.1):

- `SmashRemix2.0.1` — Smash Remix 2.0.1
- `SmashRemix2.0.0` — Smash Remix 2.0.0
- `SmashRemix1.5.2` — Smash Remix 1.5.2
- `Super Smash Bros. (U) [!]` — vanilla NTSC-U v1.0
- `Nintendo All-Star! Dairantou Smash Brothers (J) [!]` — vanilla NTSC-J
- `19XX TE 1.6` — 19XXTE 1.6 (NA)

19XXTE has no official 1.6 JP release (the JP build exists only on the 19XX source's master branch, post-1.6). Early writers may have written files with `goodName` `19XXTEJ 1.1`; readers should accept them, but they are untested.

All six builds share the same `familyVersion` and the exact same event layouts (§3.2), with these differences for vanilla and 19XXTE:

- `MatchSettings` is the same size as on Remix (100 bytes), but the 39 Remix `Toggles.asm` fields, `sceneFrameCounter`, and the upper 32 bits of `itemToggles` are always `0` (not applicable; see §3.2), and `RemixSettings` (`0x0F`) is declared in `EventPayloads` with zero events written.
- **Hold-to-pause:** vanilla NA and vanilla JP pause immediately on a 1-frame START tap (`button_tap & 0x1000`); 19XXTE 1.6 requires holding START for 30 consecutive frames and pauses on the 31st (hardcoded, with no toggle); Smash Remix uses its live `Hold To Pause` toggle (`RemixSettings` `kind 0`, index `1` on all three supported versions, §5.8).
- Salty Runback does not exist, so a match only ends via `game_status == 5` (or abort/reset).
- `gameType` is the raw byte (vanilla stock-only is `2`, not Remix's forced `3`); don't infer stock mode from it.
- Combo fields keep the same addresses but use vanilla combo rules (no Remix `Combo.asm` chain extension). Playable character IDs are `0x00`-`0x0B` (vanilla range `0x00`-`0x1C` in §8.1), stage IDs `0x00`-`0x10`. On 19XXTE, stage `0x0E` is labeled "Battlefield" (Duel Zone in vanilla).
- 19XXTE's handicap hook (starting stocks = handicap − 1) and its `Stages.frozen_mode` flag (`0x8038D7A8`) are not recorded yet.
- On JP releases (`Nintendo All-Star! Dairantou Smash Brothers (J) [!]`, and files from early writers with `19XXTEJ 1.1`), the absolute addresses of global data (screen, reset flag, match info pointer, RNG seed, GObj link table, Whispy) differ from NA while all struct offsets are identical. JP gameplay constants differ from NA by design (e.g. reflect multiplier 1.5 vs 1.8), so `goodName` tells a reader which ruleset the match was played under.

The addresses are derived from the SSB64 decompilation, the 19XX source and Smash Remix's source. They have been checked by re-simulation in testing: recordings from vanilla NA, vanilla JP, 19XXTE 1.6 (NA) and Smash Remix 2.0.1 replay frame-identically from `sceneSeed` (§5.1), subject to the gaps listed in §9. Early `19XXTEJ 1.1` files have not been tested. The Smash Remix 2.0.0 and 1.5.2 addresses come from the symbols of each version's own source and were checked in the running game, including against the names in its settings menus, but re-simulation of those two versions has not been tested.

**Smash Remix versions.** The three versions write the same events in the same layout. Older versions lack some settings; those are recorded as `0`. For the 39 `MatchSettings` toggles, `0` is also how the game plays without the setting. For the other missing values it isn't the newer versions' default (`kothTime` is `30` there, for example), so read it as "doesn't exist". Values are always the version's own, and a few mean different things (§5.1.1), so read them together with `goodName`.

### 5.0 Event Payloads — code `0x01`

Always the first event in the decompressed stream, in every file, core-only ones included. It does not list its own code. Declares the exact payload size (not including the 1-byte command code) of every other event type this file uses — the entire forward-compatibility mechanism a parser relies on to skip codes it doesn't recognize.

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 1 | `u8` | `count` | Number of `(code, size)` entries that follow. |
| 0x01 | 3×count | see below | `entries` | `count` repetitions of the 3-byte entry below. |

Each entry:

| Offset (rel.) | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| +0x00 | 1 | `u8` | `code` | The event command code this entry describes. |
| +0x01 | 2 | `u16` | `size` | That event's payload size, in bytes. |

A current writer's file with `gameFamily` empty declares only the seven core codes (`MatchStart`, `InputFrame`, `MatchEnd`, `SessionSettings`, `CheatCode`, `SaveData`, `RomPatch`). A `smash64` file declares those seven plus the eight below (`StateFrame`, `ItemUpdate`, `StageHazardUpdate`, `MatchSettings`, `MatchResult`, from `familyVersion` 3 `RngSeed`, from `familyVersion` 4 `PauseFrame`, and from `familyVersion` 5 `RemixSettings`). Every `familyVersion` 4+ `smash64` file declares `PauseFrame` (`0x0D`) even when no pauses occurred during the match, so a reader can distinguish "no pauses" (code `0x0D` declared, zero `PauseFrame` events) from "pauses unknown" (`familyVersion` 3 or earlier, code `0x0D` not declared). Every `familyVersion` 5+ `smash64` file declares `RemixSettings` (`0x0F`, 268 bytes), including non-Remix builds (which write zero `RemixSettings` events). **A parser must always read an event's size from that file's own `EventPayloads` event, never hardcode it, and must always read `count` itself rather than assuming a fixed number of entries** — this is exactly why a reader that doesn't recognize a `gameFamily` (or an older reader facing a newer family version's appended fields) can still parse the rest of a file correctly.

### 5.1 Match Settings — code `0x08`

Written exactly once, after `MatchStart` and its `SessionSettings`, `CheatCode`, `SaveData` and `RomPatch` events (§4.4–§4.7), before any `RemixSettings` (§5.8) or per-frame event. Everything Smash-specific and static for the whole match. `characterId`, `costumeId`, `teamColor`, `portTeam`, `portHandicap` and `portCpuLevel` all come from the per-port `SCPlayerData` slot struct the character-select screen fills in before the match, so they are valid even when this event is written during the pre-match countdown before fighters spawn (unseated ports leave `portHandicap` and `portCpuLevel` at `0`). Some early writers read `portHandicap` and `portCpuLevel` from the spawned fighter instead, so their files can hold `0` for seated ports on the first match after the game booted; only `clientName` tells them apart. From `familyVersion` 5, Smash Remix VS character-select debug menu per-port overrides and mode globals are captured in `RemixSettings` (§5.8).

Payload size: **100 bytes** (99 in `familyVersion` 5, which lacks `backupErrorFlags`; 87 in `familyVersion` 3–4, which lack `sceneFrameCounter` and `itemToggles`; 76 in `familyVersion` 2, which also lacks the four `scene*` fields; 75 in `familyVersion` 1, which also lacks `teamAttack`).

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 1 | `u8` | `stageId` | See §8.2. |
| 0x01 | 1 | `u8` | `gameType` | `1` time, `2` stock, `3` both (Remix always forces stock). |
| 0x02 | 1 | `u8` | `stockCountSetting` | 0-based (i.e. `2` means "3 stocks"). |
| 0x03 | 1 | `u8` | `timeLimitMinutes` | `100` = infinite. |
| 0x04 | 1 | `u8` | `damageRatio` | `50` = 50%, `200` = 200%. |
| 0x05 | 1 | `u8` | `itemFrequency` | `0` none, `1` very low, `2` low, `3` medium, `4` high, `5` very high. |
| 0x06 | 1 | `u8` | `teamsEnabled` | `0` off, `1` on. |
| 0x07 | 1 | `u8` | `handicapMode` | `0` off, `1` on, `2` auto. |
| 0x08 | 4 | `u8[4]` | `characterId` | Per port 0-3. See §8.1. Meaningless for a port whose `MatchStart.slotType == 2` (empty). |
| 0x0C | 4 | `u8[4]` | `costumeId` | Per port 0-3. |
| 0x10 | 4 | `u8[4]` | `teamColor` | Per port 0-3. The color the game shows for the port (emblem, name tag); see §5.1.3. Wrong in `familyVersion` 1 files, see §5.1.3. |
| 0x14 | 4 | `u8[4]` | `portTeam` | Per port 0-3. The team ID when `teamsEnabled` is `1`, the port index (`0`-`3`) when it's `0`; see §5.1.3. Meaningless for an empty port. |
| 0x18 | 4 | `u8[4]` | `portHandicap` | Per-port handicap value, meaningful only when `handicapMode != 0`. |
| 0x1C | 4 | `u8[4]` | `portCpuLevel` | CPU difficulty per port; meaningless for a `human` port. |
| 0x20 | 4 | `i32` | `rngSeed` | `sSYUtilsRandomSeed` as of when the recorder opened the file — vanilla SSB64 LCG, unmodified by Remix (read from `0x8003B940` on NA/Remix, `0x8003BD50` on JP). **Not enough to re-simulate the match**; use `sceneSeed`. See the note below the table. |
| 0x24 | 1 | `u8` | `hitstun` | Gameplay setting. |
| 0x25 | 1 | `u8` | `hitlag` | Gameplay setting. |
| 0x26 | 1 | `u8` | `di` | Gameplay setting. |
| 0x27 | 1 | `u8` | `japaneseSounds` | Gameplay setting. |
| 0x28 | 1 | `u8` | `japaneseStunSleep` | Gameplay setting. |
| 0x29 | 1 | `u8` | `momentumSlide` | Gameplay setting. |
| 0x2A | 1 | `u8` | `shieldStun` | Gameplay setting. |
| 0x2B | 1 | `u8` | `zCancel` | Gameplay setting. |
| 0x2C | 1 | `u8` | `punishFailedZCancel` | Gameplay setting. |
| 0x2D | 1 | `u8` | `improvedAI` | Gameplay setting. |
| 0x2E | 1 | `u8` | `tripping` | Gameplay setting. |
| 0x2F | 1 | `u8` | `rage` | Gameplay setting. |
| 0x30 | 1 | `u8` | `footstoolJumping` | Gameplay setting. |
| 0x31 | 1 | `u8` | `airDodging` | Gameplay setting. |
| 0x32 | 1 | `u8` | `jabLocking` | Gameplay setting. |
| 0x33 | 1 | `u8` | `edgeCJumping` | Gameplay setting. |
| 0x34 | 1 | `u8` | `perfectShielding` | Gameplay setting. |
| 0x35 | 1 | `u8` | `parrying` | Gameplay setting (labeled BETA in Remix's own menu). |
| 0x36 | 1 | `u8` | `spotDodging` | Gameplay setting. |
| 0x37 | 1 | `u8` | `fastFallAerials` | Gameplay setting. |
| 0x38 | 1 | `u8` | `ledgeTrumping` | Gameplay setting. |
| 0x39 | 1 | `u8` | `wallTeching` | Gameplay setting. |
| 0x3A | 1 | `u8` | `chargeSmashes` | Gameplay setting. |
| 0x3B | 1 | `u8` | `itemContainers` | Gameplay setting. |
| 0x3C | 1 | `u8` | `gameSpeed` | Gameplay setting. |
| 0x3D | 1 | `u8` | `specialZoom` | Gameplay setting (labeled BETA in Remix's own menu). |
| 0x3E | 1 | `u8` | `blastzoneWarp` | Gameplay setting (labeled BETA in Remix's own menu). |
| 0x3F | 1 | `u8` | `singleButtonMode` | Gameplay setting. |
| 0x40 | 1 | `u8` | `allItemsRDropAerial` | Gameplay setting. |
| 0x41 | 1 | `u8` | `moveStaling` | Gameplay setting. |
| 0x42 | 1 | `u8` | `stopwatchItem` | Gameplay setting. |
| 0x43 | 1 | `u8` | `stageSelectLayout` | Stage setting. |
| 0x44 | 1 | `u8` | `hazardMode` | Stage setting. |
| 0x45 | 1 | `u8` | `whispyMode` | Stage setting. |
| 0x46 | 1 | `u8` | `saffronPokemonRate` | Stage setting. |
| 0x47 | 1 | `u8` | `pokemonAnnouncer` | Stage setting. |
| 0x48 | 1 | `u8` | `dragonKingHUD` | Stage setting. |
| 0x49 | 1 | `u8` | `cameraMode` | Stage setting. |
| 0x4A | 1 | `u8` | `yoshiIslandCloudAnims` | Stage setting. |
| 0x4B | 1 | `u8` | `teamAttack` | `0` off, `1` on. Whether teammates can hurt each other; only applies when `teamsEnabled` is `1`. Added in `familyVersion` 2. |
| 0x4C | 4 | `i32` | `sceneSeed` | `sSYUtilsRandomSeed` read on the first frame callback where the current-screen id became the VS battle screen (`0x16`), before stage setup ran. The seed a replayer must load; see the note below the table. Written whenever a screen switch was observed (`0` when no switch was seen). Added in `familyVersion` 3. |
| 0x50 | 1 | `u8` | `sceneSeedValid` | `1` if `sceneSeed` was captured at the screen switch and passed the recorder's self-check; `0` if no switch was seen (in which case `sceneSeed`, `sceneSeedDraws` and `sceneSeedPrev` are `0`) or if the self-check did not verify reachability (`sceneSeed` and `sceneSeedPrev` are still written, `sceneSeedDraws` is `0`). Added in `familyVersion` 3. |
| 0x51 | 2 | `u16` | `sceneSeedDraws` | Exact number of RNG draws from `sceneSeed` to `rngSeed` (`0`..`65535`): stepping `sceneSeed` through the LCG this many times gives `rngSeed`. `0` when `sceneSeedValid` is `0`. These are the stage-setup and fighter-spawn draws plus any before the recorder opened the file. Added in `familyVersion` 3. |
| 0x53 | 4 | `i32` | `sceneSeedPrev` | The seed on the last frame callback before the switch (the last callback on the previous screen). Added in `familyVersion` 3. |
| 0x57 | 4 | `u32` | `sceneFrameCounter` | Smash Remix `Global.frame_counter` (`0x8003CB30`), read on the exact `0x16` VS battle screen switch callback together with `sceneSeed`. Needed for re-simulation because Smash Remix features such as the Stopwatch item, Wario, Rage smoke, and King of the Hill draw from the RNG a variable number of times (`1`–`64`, via `Global.get_random_int_safe_`) depending on the low bits of `Global.frame_counter`. `0` when no switch was observed and `0` on non-Remix builds (vanilla NA/JP, 19XXTE). Added in `familyVersion` 5. |
| 0x5B | 8 | `u64` | `itemToggles` | Per-item switch bitmask, read at file open while building `MatchSettings` (VS battle init never mutates either half between the `0x16` switch and file open). Low 32 bits (`itemToggles & 0xFFFFFFFF`): `(*gSCManagerBattleState) + 0x0C` (`gSCManagerBattleState->item_toggles`, big-endian `u32`; pointer `gSCManagerBattleState` is at `0x800A50E8` on NA/Remix/19XXTE NA and `0x800A30A8` on JP/19XXTE JP) on all `smash64` builds. High 32 bits (`itemToggles >> 32`): Smash Remix `Item.EXTENDED_ENABLED_BITMASK` (`0x8044571C` on `SmashRemix2.0.1`, `0x80445424` on `SmashRemix2.0.0`, big-endian `u32`; bit 0 = Stopwatch), `0` on `SmashRemix1.5.2` and non-Remix builds. Added in `familyVersion` 5. |
| 0x63 | 1 | `u8` | `backupErrorFlags` | The raw byte `gSCManagerBackupData.error_flags` (the game's anti-piracy/save-integrity flags, `LBBackupData.error_flags`), read when the file opens. Bit `0x01` random knockback, `0x02` halved stick range (`LBBACKUP_ERROR_HALFSTICKRANGE`), `0x04` forces Mario in 1P, `0x08` forces Peach's Castle in VS. A reader recomputing the game's processed human input from raw `InputFrame`s needs bit `0x02` (§4.2). Addresses: `0x800A4AC2` on NA/Remix/19XXTE NA (`gSCManagerBackupData` at `0x800A44E0` plus `0x5E2`, found from the decompilation's `LBBackupData` layout, size `0x5EC`, ending 4 bytes before `gSCManagerSceneData` at `0x800A4AD0`), `0x800A2A82` on JP/19XXTE JP (the NA address shifted by `-0x2040`, the same shift as the other globals ahead of `gSCManagerSceneData`; derived, not measured on a JP ROM). A failed read writes `0`. Added in `familyVersion` 6; absent (read as unknown) in `familyVersion` 5 and earlier. |

**RNG seed and determinism.** The game has one RNG: `sSYUtilsRandomSeed` (`0x8003B940` on NA/Remix, `0x8003BD50` on JP; big-endian `s32`), a classic LCG. Every "random" draw anywhere — item spawns, CPU decisions, hit-effect variance, damage rolls, Whispy Woods' timing, and more — advances it via `seed = (seed * 214013 + 2531011) mod 2^32`. There's no per-mechanic seed, and any 32-bit value is valid state. It is never reset; it keeps advancing from power-on, including on menus.

`rngSeed` is the value at the moment the recorder opened the file, which is **not enough to re-simulate a match**. When the battle scene loads, stage setup draws from the RNG before the recorder can look. On Dream Land these draws include Whispy's wind wait, Whispy's blink wait (`grPupupuInitAll`) and the background-actor spawner's wait (`efGroundMakeAppearActor`). The recorder opens the file once `game_status` reads `0` or `1`, so whether `rngSeed` was captured before or after those draws depends on what the game was doing beforehand, and the same match can record different values. Seeding a replay with `rngSeed` therefore drifts the stage's RNG-driven events and everything downstream. The field keeps its original meaning so existing files stay interpretable.

`sceneSeed` is the fix. The recorder watches the current-screen id on every frame callback (`0x800A4AD0` on NA/Remix, `0x800A2A90` on JP). On the callback where it changes from any other value to the VS battle screen (`0x16`), it reads the seed — and, on Smash Remix builds, `Global.frame_counter` (`0x8003CB30`, stored as `sceneFrameCounter`, which drives variable-count RNG draws in features such as Stopwatch, Wario, Rage smoke, and King of the Hill). Stage setup has not run yet, the value equals the seed on the last frame of stage select, and the next draws are the stage's own initialization. To re-simulate a match, a replayer applies the `RomPatch` patches to the ROM (§4.7); boots the game with the `SessionSettings`, the `CheatCode` cheats and, when present, the `SaveData` save loaded as the cartridge's save; reaches the battle with the `MatchSettings`; at the switch to the battle screen (`0x16`), sets `sSYUtilsRandomSeed = sceneSeed`, writes `itemToggles` (low 32 bits as a big-endian `u32` into `(*gSCManagerBattleState) + 0x0C`, and the high 32 bits as a big-endian `u32` into `Item.EXTENDED_ENABLED_BITMASK`, at `0x8044571C` on `SmashRemix2.0.1` or `0x80445424` on `SmashRemix2.0.0`; `SmashRemix1.5.2` and non-Remix builds don't have it, so skip that write there), and — on Smash Remix builds — writes `Global.frame_counter = sceneFrameCounter` and injects the recorded `RemixSettings` `kind 0`, `kind 1`, and `kind 2` values (§5.8); lets the game run its own stage init; and feeds the recorded inputs in the following order:

1. Feed neutral (`buttons = 0`, `stickX = 0`, `stickY = 0`) on any emulated frames before the first recorded countdown frame, then feed the countdown `InputFrame` events (`-N`..`-1`) in frame order, one emulated frame per `frame`.
2. For each ongoing frame `F = 0, 1, ...`, feed `F`'s `InputFrame` events as one emulated frame, immediately followed by any `PauseFrame` events with `frame == F` in ascending `pauseIndex` order (`0`..`k`), each `pauseIndex` as a separate emulated frame.
3. For any port with no record on a given frame (unseated ports on `InputFrame` frames, or a seated port missing a record), feed neutral (`buttons = 0`, `stickX = 0`, `stickY = 0`). `PauseFrame` carries records for all four ports (`0`-`3`).
4. Note the input representation (§4.2). From `familyVersion` 6, every `InputFrame` and every `PauseFrame` holds raw device state (`gSYControllerDevices[port]`), so feed the recorded values as-is on every seated port, CPU ports included, on every frame; the game's own `R`→`A|Z` expansion, `±80` clamp and half-stick-range handling then reproduce a human port's processed input. A CPU port's recorded value is what its pad gave, and the game checks `START` on all four devices during play (`ifCommonBattleGoUpdateInterface`, e.g. hold-to-pause from a pad on a CPU port), so it must be fed too; the CPU's fighter control still comes from `ftComputerProcessAll`, not the pad. For `familyVersion` 5 and earlier, `InputFrame`s for `frame <= 0` and all `PauseFrame`s hold raw device state, while ongoing `InputFrame`s (`frame >= 1`) hold processed `FTStruct->input.pl` values (for human ports, `R` has `A|Z` expanded alongside it and sticks are clamped to `±80`); for CPU ports (slot type CPU in `MatchStart`) on ongoing frames feed the controller pad as neutral (`0, 0, 0`), **not** the AI output that `InputFrame` holds.
   On Smash Remix, a port with a non-zero `InputDelay`, `DpadControl`, or `singleButtonMode` records the pad *after* those features rewrote it (§4.2). Re-simulating from the recorded values is still correct as long as the replayer feeds them to `gSYControllerDevices` at a point *after* those hooks, or equivalently injects them into the same place the recorder reads; a replayer that injects before the hooks must set those settings to `0` (neutral) for the match, or the delay/remap is applied twice.

It must not write the seed any later, and it must not use `rngSeed`. In testing, injecting only this seed, the recorded inputs and settings reproduced all 11681 frames of a Dream Land match exactly. Loading `SaveData` before boot has not been tested yet.

Self-check. When the file is opened, the recorder always stores the captured `sceneSeed` and `sceneSeedPrev` whenever a screen switch was observed, and computes the exact LCG distance from `sceneSeed` to the live seed. If the distance is within `65535` draws (Smash Remix draws roughly 970 times per fighter during battle load, so a 4-player match needs several thousand, well under `65535`), `sceneSeedValid` is set to `1` and the exact step count is stored as `sceneSeedDraws`. Otherwise `sceneSeedValid` stays `0` and `sceneSeedDraws` is `0` to mark the capture as unverified without discarding `sceneSeed`. Because `rngSeed` is read at the same moment, `sceneSeedDraws` also relates an old-style `rngSeed` to `sceneSeed`: the stage-setup and fighter-spawn draws already happened by the time it was read.

`sceneSeedPrev` is the seed one callback earlier. It equals `sceneSeed` unless a draw fell between the last callback on the previous screen and the switch callback. `sceneSeed` is the value to use; the recorder logs a warning if the two differ, and a replayer that sees them differ should treat the capture as less certain.

`sceneSeedValid` is `0` in two cases. First, when the recorder did not observe a screen switch for this match (for example, Smash Remix's Salty Runback started a new match without leaving screen `0x16`, so no switch was seen); in this case `sceneSeed`, `sceneSeedDraws` and `sceneSeedPrev` are all `0`, and the match is not reproducible from its seed (a real seed of `0` with no switch seen can't be told apart from this, but `0` is one state in 2^32). Second, when a screen switch was observed (`sceneSeed` and `sceneSeedPrev` are written as captured) but the self-check did not find `rngSeed` within `65535` draws (`sceneSeedDraws` is `0`); a replayer should treat such a capture as unverified rather than guaranteed reproducible, though it may still attempt replay from the non-zero `sceneSeed` (for instance, if a future mod draws more than `65535` times during battle load). Files from `familyVersion` 2 or earlier have no `sceneSeed` at all (their `MatchSettings` is shorter); their `rngSeed` is the only seed they carry, with the caveat above. `0x16` is `nSCKindVSBattle` in the decomp and `Global.screen.VS_BATTLE` in Smash Remix; 1P modes and Training use other scenes and are not recorded.

Seeding does not make already-recorded state fields independently derivable: a replayer still has to run the simulation.

**Gameplay/stage settings.** The 39 fields from `hitstun` through `yoshiIslandCloudAnims` are Smash Remix's own `Toggles.asm` menu-configured mutators — **match properties, captured once alongside the rest of `MatchSettings`, not per-frame data**: they reflect the setting in effect for the whole match, not anything that can change frame to frame. Every value is a raw `u8` read from a 4-byte, big-endian memory word (the *live value* at a `Toggles.asm` entry's `+0x4` offset, not the entry's own base address) — see §5.1.1/§5.1.2 for what each value means. In `familyVersion` 5+, these 39 bytes remain populated for backward compatibility with older readers while the saved `Toggles.asm` values, the VS character-select debug menu overrides and the Remix mode globals (§5.8; exclusions in §9) are recorded in `RemixSettings`.

#### 5.1.1 Gameplay settings — value meanings

| Field | Values (0-based) |
| --- | --- |
| `hitstun` | `0`=Normal; `1`=Melee |
| `hitlag` | `0`=Normal; `1`=Japanese; `2`=Melee; `3`=Ultimate; `4`=None |
| `di` | `0`=Normal; `1`=Japanese; `2`=Ultimate |
| `japaneseSounds` | `0`=Default; `1`=Always; `2`=Never |
| `japaneseStunSleep` | `0`=Off; `1`=On |
| `momentumSlide` | `0`=Off; `1`=On |
| `shieldStun` | `0`=Default; `1`=Japanese; `2`=Melee; `3`=Brawl; `4`=Ultimate |
| `zCancel` | `0`=Default; `1`=Disabled; `2`=Melee (7 frames); `3`=Auto; `4`=Glide Mode |
| `punishFailedZCancel` | `0`=Off; `1`=7% Damage; `2`=Lava Floor; `3`=Shield-Break; `4`=Instant K.O.; `5`=Force Taunt; `6`=Bury; `7`=Laugh Track; `8`=Egg; `9`=Sleep; `10`=Trip; `11`=Random |
| `improvedAI` | `0`=Off; `1`=On |
| `tripping` | `0`=Off; `1`=Low; `2`=High; `3`="Brawl" |
| `rage` | `0`=Off; `1`=Ultimate; `2`=Smash 4; `3`=Berserk; `4`=Fatigue |
| `footstoolJumping` | `0`=Off; `1`=On |
| `airDodging` | `0`=Off; `1`=Melee; `2`=Ultimate; `3`=Air Dash |
| `jabLocking` | `0`=Off; `1`=On |
| `edgeCJumping` | `0`=Off; `1`=On |
| `perfectShielding` | `0`=Off; `1`=On |
| `parrying` | `0`=Off; `1`=On |
| `spotDodging` | `0`=Off; `1`=On |
| `fastFallAerials` | `0`=Off; `1`=On |
| `ledgeTrumping` | `0`=Off; `1`=On |
| `wallTeching` | `0`=Off; `1`=On |
| `chargeSmashes` | `0`=Off; `1`=On; `2`=Unlimited Charge |
| `itemContainers` | `0`=Default; `1`=Off; `2`=Never Explode; `3`=Always Explode |
| `gameSpeed` | `0`=1/1; `1`=1.2x; `2`=1.3x; `3`=1.5x; `4`=1.75x; `5`=2.0x; `6`=3.0x; `7`=1/8; `8`=1/4; `9`=1/3; `10`=1/2; `11`=2/3; `12`=3/4 |
| `specialZoom` | `0`=Off; `1`=Match End; `2`=Any KO |
| `blastzoneWarp` | `0`=Off; `1`=Left/Right; `2`=Top/Bottom; `3`=All |
| `singleButtonMode` | `0`=Off; `1`="A"; `2`="B"; `3`="R"; `4`="A"+"C"; `5`="B"+"C"; `6`="R"+"C" |
| `allItemsRDropAerial` | `0`=Off; `1`=On |
| `moveStaling` | `0`=Default; `1`=Disabled; `2`=Lenient; `3`=Strict; `4`=Wait For It; `5`=Reverse; `6`=Cheap Shot |
| `stopwatchItem` | `0`=Default; `1`=Slow Always; `2`=Fast Always; `3`=Backfire Always; `4`=Backfire Never |

**Older Smash Remix versions.** The table is for `SmashRemix2.0.1`. The other versions differ as follows:

| Version | Always `0` (setting doesn't exist) | Different values |
| --- | --- | --- |
| `SmashRemix2.0.0` | `japaneseStunSleep` | `punishFailedZCancel`: `9`=Random (no Sleep or Trip) |
| `SmashRemix1.5.2` | `japaneseStunSleep`, `rage`, `parrying`, `gameSpeed`, `specialZoom`, `singleButtonMode`, `allItemsRDropAerial`, `moveStaling`, `stopwatchItem`, and the upper 32 bits of `itemToggles` | `hitlag`: `3`=None (no Ultimate). `punishFailedZCancel`: `9`=Random (no Sleep or Trip). `di`, `shieldStun` and `chargeSmashes` only have `0` and `1`. |

#### 5.1.2 Stage settings — value meanings

| Field | Values (0-based) |
| --- | --- |
| `stageSelectLayout` | `0`=Normal; `1`=Tournament |
| `hazardMode` | `0`=Normal; `1`=Hazards Off; `2`=Movement Off; `3`=All Off |
| `whispyMode` | `0`=Normal; `1`=Japanese; `2`=Super; `3`=Hyper |
| `saffronPokemonRate` | `0`=Normal; `1`=Super; `2`=Hyper; `3`=Quick Attack |
| `pokemonAnnouncer` | `0`=Stadium; `1`=All Stages; `2`=Off |
| `dragonKingHUD` | `0`=Dragon King; `1`=All Stages; `2`=Off |
| `cameraMode` | `0`=Normal; `1`=Bonus; `2`=Fixed; `3`=Scene |
| `yoshiIslandCloudAnims` | `0`=Off; `1`=On |

#### 5.1.3 Teams

In a team battle (`teamsEnabled` = `1`), teammates share a `portTeam` value. In free-for-all, each port's `portTeam` is its own port index, so every player is on a team of one.

| `portTeam` | Team |
| --: | --- |
| `0` | Red |
| `1` | Blue |
| `2` | Green |
| `3` | Yellow (Smash Remix only; vanilla SSB64 has three teams) |

`teamColor` is the color the game draws for the port. In a team battle it follows the team (red team → `0`, blue → `1`, green → `3`, yellow → `2`), CPUs included. In free-for-all it's the port's own color for a human (port 1 red, port 2 blue, port 3 yellow, port 4 green) and `4` for a CPU.

| `teamColor` | Color |
| --: | --- |
| `0` | Red |
| `1` | Blue |
| `2` | Yellow |
| `3` | Green |
| `4` | Grey (CPU) |

These values come from the SSB64 decompilation (`SCPlayerData`, `SCBattlePlayerColor` and `SCBattleTeamID`) and Smash Remix's `Teams.asm`.

**`familyVersion` 1 files.** Writers of `familyVersion` 1 read `teamColor` from the wrong byte (the alternate palette the game uses when teammates pick the same character), so its value there doesn't follow the teams and should be ignored; derive the color from `portTeam` instead. They also read `portTeam` from the spawned fighter, so it can be `0` if the event was written before characters spawned.

### 5.2 State Frame — code `0x04`

State-side data, captured **after** that frame's physics/collision resolution — the resulting state. One event per seated port per frame, always immediately following that port's `InputFrame` in the stream.

Named `StateFrame` for the same reason as `InputFrame` above — it's paired with the core input event by convention/ordering, not by a "Pre/Post" naming relationship baked into the format itself.

Payload size: **71 bytes**.

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | Same frame counter as the paired `InputFrame`. |
| 0x04 | 1 | `u8` | `port` | `0`-`3`. |
| 0x05 | 1 | `u8` | `characterId` | See §8.1. |
| 0x06 | 2 | `u16` | `actionStateId` | See §8.3. |
| 0x08 | 4 | `f32` | `positionX` | IEEE-754 single precision. |
| 0x0C | 4 | `f32` | `positionY` |  |
| 0x10 | 4 | `i32` | `facingDirection` | `1` = facing right, `-1` = facing left. |
| 0x14 | 4 | `f32` | `velocityX` |  |
| 0x18 | 4 | `f32` | `velocityY` |  |
| 0x1C | 4 | `u32` | `damagePercent` | Whole-number percent, as the game itself stores it (not a float). |
| 0x20 | 1 | `i8` | `stocksRemaining` | 0-based; negative once eliminated. |
| 0x21 | 1 | `u8` | `jumpsRemaining` | `jumpsMax` (per-character) minus `jumps_used`, which resets to `0` on landing. `0` through most of a grounded match is normal. |
| 0x22 | 1 | `u8` | `groundedState` | `0` grounded, `1` airborne. |
| 0x23 | 1 | `u8` | `hurtboxState` | The motion-script hit status (`GMHitStatus`, low byte of `hitstatus`, `FTStruct+0x5B8`): `0` hurtboxes off, `1` normal, `2` invincible (can be hit, takes no damage/knockback), `3` intangible (can't be hit). Dodges, rolls and ledge-grab intangibility show here; respawn invincibility doesn't (see `specialHitStatus`), and Super Star item invincibility isn't recorded. |
| 0x24 | 2 | `u16` | `hitstunCounter` | Remaining hitstun frames (`FTStruct+0xB1A`). From `familyVersion` 5, masked to `0` on all builds unless the fighter is in hitstun (`(FTStruct+0x18C & 1) != 0` or raw 32-bit unsigned read of `FTStruct+0x7EC != 0`). See note below. |
| 0x26 | 4 | `u32` | `actionFrameCounter` | Frame counter of the current action state (resets when the action state changes). |
| 0x2A | 4 | `u32` | `comboHitCount` | Belongs to the *victim* (this port), not the attacker: hits taken in the current unbroken chain. `0` = no active chain, `1` = a single hit, `2+` = an actual combo. |
| 0x2E | 4 | `u32` | `comboDamage` | Running damage dealt within the same chain as `comboHitCount`; zeroes at the same instant. |
| 0x32 | 4 | `f32` | `scaleX` | The fighter's render scale: its root joint's `DObj` `scale.vec.f.x` (`FTStruct+0x8E8` → `DObj+0x40`). `1.0` × Remix's Giant/Tiny setting normally; `0` if unreadable. |
| 0x36 | 4 | `f32` | `scaleY` | Same joint, `DObj+0x44`. |
| 0x3A | 4 | `i32` | `characterSpecific` | `FTStruct+0xADC`, the first word of the per-character `passive_vars` union — meaning depends on the character (table below). |
| 0x3E | 4 | `i32` | `shieldHealth` | `FTStruct+0x34` (`shield_health`). |
| 0x42 | 1 | `u8` | `specialHitStatus` | Low byte of `special_hitstatus` (`FTStruct+0x5AC`), a hit status (values as `hurtboxState`) set by the timed invincible/intangible counters: respawn invincibility (`2`), wall-bounce and being trapped in Yoshi's egg (`3`), and a 1-frame re-hit grace after taking damage. |
| 0x43 | 4 | `f32` | `knockbackResist` | `FTStruct+0x7E8` (`knockback_resist_status`): temporary armor, knockback units subtracted from incoming knockback; cleared on every action change. Among the original 12 only Yoshi's double jump sets it (140 NA / 110 JP). `0` = no armor. |

The game treats `hurtboxState` and `specialHitStatus` as independent layers active at the same time: a fighter can't be hit if either is `3`, and takes no damage if either is `2`. Dodges, rolls and ledge-grab intangibility show in `hurtboxState`; respawn invincibility in `specialHitStatus`. A third layer, the Super Star item's invincibility (`star_hitstatus`, `FTStruct+0x5B4`), isn't recorded.

`scaleX`/`scaleY` matter for gameplay, not just visuals: Remix derives the fighter's ECB and ledge-grab reach from the same size multiplier. In particular, Kirby's aerial up-special can leave him stuck slightly larger than normal until he respawns (a known Remix issue), which shows up here.

`characterSpecific` by character (identical in NA and JP builds):

| Character | Meaning | Values |
| --- | --- | --- |
| Samus | Stored Charge Shot level (`charge_level`) | `0`–`7`; reset to `0` on firing |
| Donkey Kong | Stored Giant Punch charge (`charge_level`) | `0`–`10`; reset to `0` on release |
| Kirby | Copied ability (`copy_id`) — the copied fighter's character ID | §8.1 IDs; **`8` (Kirby) = no copy ability**. Can be lost at random (1 in 12) when hit, or replaced by inhaling again |
| Everyone else | Not meaningful | — |

These values appear to **persist through losing a stock**. In the decompilation, every reset of Samus's/DK's `charge_level` and Kirby's `copy_id` is tied to a gameplay event (firing the charge, losing the copy ability, the 1-in-12 roll when hit), and the respawn path (`ftcommonrebirth.c`, `ftcommondead.c`, `ftcommonentry.c`) doesn't clear them. This comes from reading the code, not from testing in a live game — treat them as persisting until a recording shows otherwise.

**Union aliasing in `hitstunCounter` and `characterSpecific`.** Two `StateFrame` fields read from per-status or per-character unions in `FTStruct`:

- `hitstunCounter` (`FTStruct+0xB1A`) is the low 16 bits of `fp->status_vars` (`+0xB18`), which `ftMainSetStatus()` does not zero on action changes. From `familyVersion` 5, writers read `+0xB1A` only when `(FTStruct+0x18C & 1) != 0` (`fp->is_hitstun`) or the raw 32-bit unsigned word at `FTStruct+0x7EC != 0` (`fp->damage_knockback_stack`, set during damage and wall-bounce hitstun — where `is_hitstun` is cleared while `hitstun_tics` is still live — and unconditionally cleared to `0.0F` by `ftMainSetStatus()` on every action-state change), and write `0` otherwise on all `smash64` builds. In `familyVersion` 4 and earlier, `+0xB1A` was read unconditionally, so outside hitstun it can contain aliased `status_vars` bits including stale `GObj*` heap-pointer low halfwords (for example Pikachu's Down-B `thunder_gobj`, Yoshi's egg, Ness/Lucas's PK Thunder, or Sonic's Homing Attack) that differ between identical runs.
- `characterSpecific` (`FTStruct+0xADC`) is the first 32-bit word of `fp->passive_vars`. For some characters and items — notably Link and Young Link's active boomerang (`boomerang_gobj`), King Dedede's minion, and any fighter's Flashbang — this word holds a `GObj*` heap pointer whose RDRAM address can differ between runs even when gameplay is identical. Ignore `characterSpecific` for characters other than those in the table above.

### 5.3 Item Update — code `0x06`

Zero or more per frame — one per live Item or Weapon `GObj`, following that frame's `InputFrame`/`StateFrame` pairs. Items and Weapons live on two separate `GObj` lists (`gGCCommonLinks[4]` Item, `gGCCommonLinks[5]` Weapon), not one shared list.

**Held items (`familyVersion` 7 and later).** Items carried by a fighter (e.g. Link's bomb in his hand) are emitted like any other, with `holderPort` set to the holding fighter's port. The recorder reads the game's own `ITStruct.is_hold` flag (the second bit from the most significant end of the `ITStruct` bitfield byte that also holds `is_allow_pickup`; mask `0x40`; byte offset `0x2CE` in NA-layout builds, `0x2CA` in JP-layout builds). `itMainSetFighterHold` sets it and also stores the holder's port in `ITStruct.player`; the throw/drop path clears it. `holderPort` is `ITStruct.player` while `is_hold` is set, else `0xFF`. `ITStruct.owner_gobj` and `player` are left set after release, so they alone do not mean "held". Weapons are never held and always write `0xFF`. **While `holderPort != 0xFF`, `positionX/Y/Z` are NOT world coordinates:** the item's `GObj` is re-parented onto a hand-joint `DObj`, so the position is that joint's local or stale transform (precisely: at pickup `gcSetDObjTransformsForGObj` writes the item model's root `DObjDesc` translate onto the hand joint, so the position is a constant per item kind, not the hand's position; for Link's bomb about `(-69.8, 341.6, 113.8)`). A reader must draw a held item at the holder's own position (or hand) instead. `scaleX`/`scaleY` of a held item are read from the item's own `DObj` (the hand joint's child) when readable.

**Files before `familyVersion` 7** have no `holderPort` and dropped Items whose position was within 10 units of the origin on all three axes, as a proxy for "held". That proxy was unreliable: held Link bombs (`ITKind` 21) and possibly other held items appear in those files at a fixed bogus hand-local position (Link's bomb: about `(-69.8, 341.6, 113.8)` every frame) until thrown.

Payload size: **34 bytes** (`familyVersion` 7; 33 bytes in earlier files).

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | Same frame counter as that frame's `InputFrame`/`StateFrame`. |
| 0x04 | 4 | `u32` | `objectAddress` | The `GObj`'s own RDRAM address — the closest available stable per-object identity, valid for as long as that object is alive. Not a semantic spawn ID; the address can be reused once an object is freed. |
| 0x08 | 1 | `u8` | `linkId` | `4` = Item, `5` = Weapon — which enum `kind` below means. See §8.6. |
| 0x09 | 4 | `i32` | `kind` | `ITKind` (`linkId == 4`) or `WPKind` (`linkId == 5`) — the real, named per-instance type. Full enums in §8.6. |
| 0x0D | 4 | `f32` | `positionX` | IEEE-754 single precision. World-space, except while `holderPort != 0xFF`. |
| 0x11 | 4 | `f32` | `positionY` |  |
| 0x15 | 4 | `f32` | `positionZ` |  |
| 0x19 | 4 | `f32` | `scaleX` | The object's render scale — its `DObj`'s `scale.vec.f.x` (`GObj+0x74` → `DObj+0x40`; for a held item, the child `DObj`: `GObj+0x74` → `DObj+0x10` → `+0x40`). |
| 0x1D | 4 | `f32` | `scaleY` | `DObj+0x44` (`scale.vec.f.y`; held items: child `DObj+0x44`). |
| 0x21 | 1 | `u8` | `holderPort` | `familyVersion` 7+. Port `0`-`3` of the fighter holding this Item, or `0xFF` if not held (always `0xFF` for Weapons). While held, the position fields are not world coordinates. |

`scaleX`/`scaleY` are constant for most objects. Samus's Charge Shot (`WPKind` `0x02`) is the notable exception: the orb she charges in front of her cannon is the same weapon object that's later fired, and while charging the game sets `scaleX = scaleY = gfx_size / 30` for its current charge level (`wpSamusChargeShotProcUpdate`), which climbs one level every 20 frames of charging:

| Charge level | `gfx_size` | Scale (`gfx_size / 30`) | Damage | Hitbox size |
| --: | --: | --: | --: | --: |
| 0 | 150 | 5.00 | 3 | 100 |
| 1 | 230 | 7.67 | 6 | 120 |
| 2 | 280 | 9.33 | 9 | 140 |
| 3 | 340 | 11.33 | 12 | 160 |
| 4 | 410 | 13.67 | 15 | 180 |
| 5 | 490 | 16.33 | 18 | 200 |
| 6 | 600 | 20.00 | 21 | 240 |
| 7 (full) | 700 | 23.33 | 26 | 260 |

(From `dWPSamusChargeShotWeaponAttributes[]`, `wpsamuschargeshot.c`, same for NA and JP builds.)

Deliberately not captured (not yet mapped in memory): velocity, damage/knockback dealt, owner/attacker port (`holderPort` records the current holder, which is not the owner), and any per-object timer/expiration. A future family version can append any of these as trailing fields once mapped, without breaking this version's readers.

### 5.4 Stage Hazard Update — code `0x07`

Zero or one per frame, following that frame's `ItemUpdate` events — written only when at least one tracked hazard is currently active, same sparse convention as `ItemUpdate` (never a zeroed/placeholder event for "nothing active"). Currently tracks exactly one hazard: Whispy Woods' wind on Dream Land. More hazards (Zebes' rising acid, Duel Zone's disappearing platforms, …) can claim more bits in `hazardFlags` later via the field-append mechanism, without needing a new event type.

Payload size: **5 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | Same frame counter as that frame's `InputFrame`/`StateFrame`. |
| 0x04 | 1 | `u8` | `hazardFlags` | Bitmask. Bit `0x01`: Whispy Woods currently blowing (Dream Land only). Bit `0x02`: wind direction — `0` = blowing left, `1` = blowing right; only meaningful when bit `0x01` is also set. |

### 5.5 Match Result — code `0x09`

Written exactly once, as the last event in the stream — immediately after the core `MatchEnd` event.

Payload size: **4 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i8[4]` | `placements` | Final stocks remaining, per port 0-3 (0-based, same convention as `StateFrame.stocksRemaining`). `-1` for any port that was eliminated (stock value `-1`) as well as any port that was never seated. |

### 5.6 RNG Seed — code `0x0C`

Added in `familyVersion` 3. Records the game's RNG seed (`sSYUtilsRandomSeed`, §5.1) during the match, read at the same point in each frame as that frame's `StateFrame`. Written once on the match's first recorded frame — in `familyVersion` 4, the first countdown frame (`-N`, or `0` if recording began after the countdown); in `familyVersion` 3, frame `0` — then on every countdown or ongoing frame where the seed differs from the value in the previous `RngSeed` event; frames where it did not change have no event. Written after all of a frame's `InputFrame`/`StateFrame` pairs and before its `ItemUpdate` events. Paused frames (§5.7) neither emit `RngSeed` events nor reset the comparison baseline: the first ongoing frame after a pause compares against the last recorded `RngSeed` before the pause.

Payload size: **8 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | Same frame counter as that frame's `InputFrame`/`StateFrame`. |
| 0x04 | 4 | `i32` | `seed` | The seed value. |

The seed advances once per draw (`seed = seed * 214013 + 2531011`, mod 2^32), so a reader can recover how many draws happened between two events by stepping the earlier seed forward until it equals the later one. A frame with no event had no draws.

Purpose: exact desync detection when re-simulating a match. The seed is a fingerprint of everything that consumed randomness, and it often diverges thousands of frames before any gameplay field does (for example the background flyers on Dream Land draw without affecting play). A replayer compares its own seed history against these events and finds the first frame where the simulation departed, rather than waiting for a visible difference.

### 5.7 Pause Frame — code `0x0D`

Added in `familyVersion` 4. Records controller inputs on frames while the match is paused, keeping `InputFrame.frame` strictly on match time so pauses do not shift ongoing frame indices. Old readers that do not recognize code `0x0D` skip it using the payload size declared in `EventPayloads` (§6).

Payload size: **14 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 4 | `i32` | `frame` | The last ongoing `frame` (`>= 0`) before the pause began. |
| 0x04 | 4 | `u32` | `pauseIndex` | 0-based frame counter within this pause (`0, 1, 2, ...`), incrementing once per paused emulated frame and resetting to `0` on the next pause. |
| 0x08 | 1 | `u8` | `port` | Controller port `0`-`3`. Written for **all 4 ports** (`0`-`3`, seated or unseated, human or CPU). |
| 0x09 | 2 | `u16` | `buttons` | Raw device button bitmask (`gSYControllerDevices[port].button_hold`), same bit definitions as `InputFrame.buttons` (§8.4). |
| 0x0B | 1 | `i8` | `stickX` | Raw device stick X (`gSYControllerDevices[port].stick_range.x`), signed. |
| 0x0C | 1 | `i8` | `stickY` | Raw device stick Y (`gSYControllerDevices[port].stick_range.y`), signed. |
| 0x0D | 1 | `u8` | `pausingPort` | Port (`0`-`3`) that initiated and controls this pause (`sIFCommonBattlePausePlayer`). Only this port can pan the pause camera, unpause, or trigger a pause-menu reset. |

**All 4 ports and `pausingPort`.** Any of the 4 N64 controllers can pause a VS match — including a controller on an unseated port (`pkind == nFTPlayerKindNot`, which enters `nIFPauseKindPlayerNA`) or a pad plugged into a CPU port (`ifCommonBattleGoUpdateInterface`, `src/if/ifcommon.c`, checks `START_BUTTON` on all 4 devices). Once paused, `ifCommonBattlePauseUpdateInterface()` reads only `gSYControllerDevices[sIFCommonBattlePausePlayer]` to pan the camera, unpause, or reset. Accordingly, `PauseFrame` is emitted for **all 4 ports** (`0`-`3`) on every paused frame, in poll order (`pauseIndex` ascending; ports `0`-`3` in order within each `pauseIndex`), and carries `pausingPort` directly from `sIFCommonBattlePausePlayer` so readers do not have to infer it from button edges (which is ambiguous if another port was already holding START or was in a pause-ignoring `Sleep` state). Events are placed in the stream immediately after all events for `frame` (`InputFrame`, `StateFrame`, `RngSeed`, `ItemUpdate`, `StageHazardUpdate`) and before `frame + 1` (or `MatchEnd` if the match ends while paused).

**Which frames count as paused (status edges).** Membership is defined by the `game_status` value read **after** the frame runs (when the recorder's per-frame callback fires):

- **Pause entry (`pauseIndex == 0`):** The frame on which a pause triggers during `game_status == 1` (`Go`) skips `gcRunAll()` and transitions `game_status` to `2` (`Pause`) before the callback fires, so it reads back as `2` and is recorded as `pauseIndex == 0`. On vanilla NA/JP (and Smash Remix with `Hold To Pause` off), this is the frame a controller taps START; on hold-to-pause builds (19XXTE 1.6, or Smash Remix with `Hold To Pause` on), the pause triggers on the 31st consecutive frame START is held (after a 30-frame hold), and the 30 preceding held frames are ordinary ongoing `InputFrame`s.
- **Paused body:** Subsequent frames while paused read back as `2` (`pauseIndex == 1, 2, ...`).
- **Unpause START frame:** The frame on which `pausingPort` taps START during `game_status == 2` transitions `game_status` to `3` (`Unpause`) before the callback fires, so it reads back as `3` and is recorded as the next `pauseIndex`.
- **Camera restore & resume:** For a normal pause (`nIFPauseKindDefault` / `nIFPauseKindBonus`), `sIFCommonBattlePauseCameraRestoreWait` starts at `20`, so the next 20 frames also read back as `3` and are recorded with incrementing `pauseIndex`. For `nIFPauseKindPlayerNA` (pause kind `0`: an unseated port, an out-of-bounds fighter, or other `is_menu_ignore` / `Sleep` / Bonus-CPU fall-through cases), the restore wait is `0`, so status `3` lasts **only** the unpause START frame. On the final restore frame (`wait == 0`), `ifCommonBattlePauseRestoreInterfaceAll()` sets `game_status = 1` (`Go`) and calls `gcRunAll()`, so it reads back as `1` and is recorded as ongoing frame `frame + 1` (not a `PauseFrame`).

Pauses cannot occur during the pre-match countdown (`game_status == 0` runs `gcRunAll()` directly with no START check), and a pause cannot span a normal match end. A pause ends either by resuming at `frame + 1`, or prematurely via a pause-menu reset (`A+B+R+Z`, `game_status == 7`, §8.5), an emulator stop, or leaving the VS battle screen (all three finalizing the recording with `MatchEnd.endReason == 0`). Because resuming executes at least one ongoing frame before START can pause again, `(frame, pauseIndex, port)` is unique within a match.

**Controller-state source and read timing.** While paused (`game_status` `2` or `3`), the engine does not call `gcRunAll()`, so fighter input structs (`FTStruct->input.pl`) remain frozen at their pre-pause values. `PauseFrame` therefore reads directly from `gSYControllerDevices[port]` (`SYController`: `button_hold`, `stick_range.x`, `stick_range.y`), which uses the same button bitmask (§8.4) and signed stick axes as `InputFrame` without fighter-level `R`→`A|Z` expansion or `±80` stick clamping. The recorder must read `gSYControllerDevices` at the value **the game consumed on that frame** (after `syControllerFuncRead()` and `ifCommonBattleUpdateInterfaceAll()` have run for that frame, and before the next frame's `syControllerUpdateGlobalData()` overwrites it); reading at the wrong phase shifts `PauseFrame` by one frame relative to `InputFrame` and breaks re-simulation.

**No `StateFrame` or `RngSeed`.** Paused frames do not emit `StateFrame`, `ItemUpdate`, `StageHazardUpdate`, or `RngSeed` events. Verified against the **vanilla SSB64 decompilation** (`ssb-decomp-re`): while `game_status` is `2` (`Pause`) or `3` (`Unpause`), `ifCommonBattleUpdateInterfaceAll()` (`src/if/ifcommon.c`) skips `gcRunAll()` entirely — halting all fighter, CPU AI, item, weapon, stage-hazard, particle, and HUD update processes — and executes only `ifCommonBattlePauseUpdateInterface()` / `ifCommonBattlePauseRestoreInterfaceAll()`, `gmCameraRunFuncCamera()` (`src/gm/gmcamera.c`), `grWallpaperRunProcessAll()` (`src/gr/grwallpaper.c`), and `ifCommonSetMaxNumGObj()`, plus `syControllerFuncRead()` and `gcDrawAll()`. None of these functions, nor any display callback, calls `syUtilsRand*` or modifies `sSYUtilsRandomSeed`. Smash Remix and 19XXTE pause hooks have not been audited; if a modded build did draw from `sSYUtilsRandomSeed` while paused, those draws would show up on the next ongoing frame's `RngSeed` event (since pauses never reset the `RngSeed` comparison baseline, §5.6).

### 5.8 Remix Settings — code `0x0F`

Added in `familyVersion` 5. Captures Smash Remix's live settings surface — the 531 saved `Toggles.asm` values across the five saved toggle lists (`kind 0`), all 19 VS character-select debug menu per-port overrides (`kind 1`), and 22 scalar Remix mode/match globals (`kind 2`) — in fixed-size chunks of 64 `u32` elements. Captured at the exact `0x16` VS battle screen switch together with `sceneSeed` and `sceneFrameCounter` (`captureSource == 0`, matching the replayer injection point, since VS battle init hooks such as `StockMode.set_initial_stock_count_` can mutate fields like `previous_stock_count_table` between `0x16` and countdown frame 0); when no `0x16` switch was observed (for example a Salty Runback or mid-match state load), the writer falls back to reading live memory when the file opens (`captureSource == 1`). Written as one run of events — kinds `0`, `1`, `2` in that order — directly after `MatchSettings` (`0x08`) and before any per-frame event on Smash Remix builds. Always declared in `EventPayloads` (`0x01`) for every `familyVersion` 5+ `smash64` file; non-Remix builds (vanilla NA/JP, 19XXTE) write zero `RemixSettings` events.

Payload size: **268 bytes.**

| Offset | Size | Type | Field | Notes |
| --: | --: | --- | --- | --- |
| 0x00 | 1 | `u8` | `kind` | Which setting table: `0` = five saved `Toggles.asm` lists, `1` = VS character-select debug menu per-port arrays, `2` = scalar mode/match globals. Skip unknown `kind` values. |
| 0x01 | 1 | `u8` | `captureSource` | `0` = captured at the `0x16` VS battle screen switch; `1` = file-open fallback (no `0x16` switch was observed). |
| 0x02 | 2 | `u8[2]` | `reserved` | Always zero. |
| 0x04 | 4 | `u32` | `totalCount` | Total number of `u32` elements in this `kind`. `0` is written as exactly one chunk with `offset == 0` and `data` all zero. |
| 0x08 | 4 | `u32` | `offset` | Element index (not byte offset) of `data[0]`, a multiple of `64`. |
| 0x0C | 256 | `u32[64]` | `data` | Little-endian `u32` element values for indices `offset`..`offset + 63`. Elements at index `>= totalCount` are zero. |

**Reconstructing each kind.** Group events by `kind`. A valid group consists of `ceil(totalCount / 64)` consecutive chunks (or `1` chunk when `totalCount == 0`) in ascending `offset` (`0, 64, 128, ...`) with no gaps or repeats, zero `reserved` bytes, and identical `totalCount` and `captureSource`. If a group breaks any of these rules, treat that `kind` as malformed. Skip any `kind` value you do not recognize.

**Failure handling.**

- **Replayers:** on `familyVersion` 5+ Smash Remix files, a replayer must refuse to replay (with a clear error) if the `kind 2` group is missing or malformed, if `sramRevision` (`kind 2` index `0`) does not match the loaded ROM, if `kind 0` is missing, malformed, has `totalCount == 0`, or does not match the live walked entry count, or if `kind 1` is malformed or has an unexpected count. A replayer should also warn or refuse when `captureSource == 1` (since VS battle init may already have mutated fields before capture), optionally allowing an explicit user override flag.
- **Analysis readers:** treat `kind 0` with `totalCount == 0` as **unknown** (not as an empty toggle list), treat any malformed group as unknown, and skip unknown `kind` values.

**`kind = 0`: five saved `Toggles.asm` lists.** Captures the live toggle values (`entry + 0x04`) across Smash Remix's five saved toggle submenus by walking `Toggles.block_head_table[0..4]` (`0x80469DEC` on `SmashRemix2.0.1`, `0x804697DC` on `SmashRemix2.0.0`, `0x80459B1C` on `SmashRemix1.5.2`: `block_remix`, `block_gameplay`, `block_music`, `block_stage`, `block_pokemon`, five consecutive big-endian `u32` head pointers):

1. For each list `i = 0..4`, start at `node = ReadU32(block_head_table + i * 4)`.
2. While `node != 0`: verify `node` is a 4-byte-aligned KSEG0 RDRAM address (`0x80000000 <= node <= 0x807FFFE0` and `(node & 3) == 0`) and enforce a total walked-node cap (`4096`) to guard against corrupt cycles.
3. Read `type = ReadU32(node + 0x00)`, `val = ReadU32(node + 0x04)`, and `next = ReadU32(node + 0x1C)`.
4. If `type != 0` (`Menu.type.TITLE`) and `type != 11` (`Menu.type.INPUT`), append `val`.
5. Advance `node = next`.

If any node pointer is invalid or the walk hits the `4096`-node cap before terminating at `0`, the writer logs a warning and marks `kind 0` invalid by emitting `totalCount == 0` (a single all-zero chunk) rather than writing a truncated list.

On `SmashRemix2.0.1`, this walk yields **531** elements across 9 chunks (`0..530`); on `SmashRemix2.0.0`, **525** across 9, and on `SmashRemix1.5.2`, **464** across 8. Element indices for `kind 0` are **per `goodName`** (and cross-checked by `kind 2` element `0`, `sramRevision`); a replayer does not need a name table — it verifies `sramRevision` first, performs the exact same walk on the matching ROM at the `0x16` screen switch, verifies the walked entry count equals `totalCount` (failing loudly on any mismatch, including `totalCount == 0`), and writes `values[i]` back into each entry's `+0x04` word. See §8.8 for the index-to-name reference.

**`kind = 1`: VS character-select debug menu per-port overrides.** Always emitted on Smash Remix builds. Index meanings are **fixed and append-only across builds** (only RDRAM base addresses vary per `goodName`; all three supported versions have all 19). Contains the 19 VS-applicable per-port `u32[4]` override arrays in **item-major** order (`index = item * 4 + port`, `port = 0..3`; **76** `u32` elements across 2 chunks). Every array is zero-initialized at boot and never saved to SRAM. Values are read as big-endian `u32` words (`Damage` spans `0..999`). **Write-back rule:** element `item * 4 + port` is the big-endian `u32` at `base + 4 * port`; write it back the same way at the `0x16` screen switch:

| Item | Name | 2.0.1 (`u32[4]`) | 2.0.0 | 1.5.2 | Range / Notes |
| --: | --- | --- | --- | --- | --- |
| 0 | `Shield` | `0x804E0808` | `0x804E0658` | `0x804C32B8` | `0..17` (shield bubble color) |
| 1 | `PlayerTag` | `0x8050ECCC` | `0x8050CC3C` | `0x804E4248` | `0..20` (overhead tag slot) |
| 2 | `Visibility` | `0x80506904` | `0x8050490C` | `0x804DDB4C` | `0..3` (Default, Cloaked, None, Dark) |
| 3 | `Skeleton` | `0x804EA154` | `0x804E957C` | `0x804CB724` | `0..1` |
| 4 | `ModelDisplay` | `0x80528334` | `0x80522D2C` | `0x804F4AC0` | `0..2` (Default, Hi Poly, Lo Poly) |
| 5 | `InputDisplay` | `0x8050BEAC` | `0x80509E6C` | `0x804E16FC` | `0..2` (Disabled, Top, Bottom) |
| 6 | `Size` | `0x80504F74` | `0x80502FAC` | `0x804DC204` | `0..2` (Default, Giant, Tiny) |
| 7 | `StockMode` | `0x8050CD40` | `0x8050AD00` | `0x804E2590` | `0..2` (Default, Last, Manual) |
| 8 | `Knockback` | `0x8050AB20` | `0x80508AE0` | `0x804E0370` | `0..1` (Default, Random) |
| 9 | `InputDelay` | `0x8050BE9C` | `0x80509E5C` | `0x804E16EC` | `0..12` (frames of per-port delay) |
| 10 | `Handicap` | `0x8048B178` | `0x804891A0` | `0x80477E38` | `0..40` (CPU handicap/preset override) |
| 11 | `StartWith` | `0x80453A48` | `0x80453748` | `0x804462C8` | `0..19` (starting held item / Random); on 1.5.2 `0..18`, see below |
| 12 | `TauntItem` | `0x80453CA8` | `0x804539A8` | `0x80446524` | `0..19` (taunt-spawned item / Random); on 1.5.2 `0..18`, see below |
| 13 | `TauntButton` | `0x80443424` | `0x80443150` | `0x80438D38` | `0..8` (remapped taunt button) |
| 14 | `KirbyHat` | `0x8058EF10` | `0x80584160` | `0x80546178` | `0..42` (starting Kirby copy ability); on 1.5.2 `0..36`, see below |
| 15 | `DpadFunctions` | `0x80526D0C` | `0x80521704` | `0x804F353C` | `0..3` (D-pad macro mapping) |
| 16 | `DpadControl` | `0x80527410` | `0x80521E08` | `0x804F3C40` | `0..4` (D-pad stick remap) |
| 17 | `Damage` | `0x80527438` | `0x80521E30` | `0x804F3C68` | `0..999` (initial damage % per stock) |
| 18 | `PoisonDmg` | `0x805275D4` | `0x80521FCC` | `0x804F3E04` | `0..4` (None, Low, Medium, High, Heal) |

On `SmashRemix1.5.2`, `StartWith` and `TauntItem` have no Mr. Saturn, so `18` is Random (on 2.0.x `18` is Mr. Saturn and `19` is Random). `KirbyHat` has fewer abilities, in a different order from `17` on: for example `17` is Dark Samus there and Bowser on 2.0.x, and its Random is `36` rather than `42`.

**`kind = 2`: scalar Remix mode and match globals.** Always emitted on Smash Remix builds (**22** `u32` elements in 1 chunk). Index meanings are **fixed and append-only across builds** (only RDRAM addresses vary per `goodName`), and index `0` is always `sramRevision`. A `–` marks a mode or setting that version doesn't have: it is recorded as `0`, and there is nothing to write back.

| Index | Name | 2.0.1 | 2.0.0 | 1.5.2 | Write width | Notes |
| --: | --- | --- | --- | --- | --- | --- |
| 0 | `sramRevision` | `0x80444970` | `0x8044469C` | `0x8043A25C` | **none (verify only)** | `SRAM.REVISION` ROM constant (`0x00F7` on `SmashRemix2.0.1`, `0x00F5` on `SmashRemix2.0.0`, `0x00C2` on `SmashRemix1.5.2`); check against the loaded ROM and **never write back**. |
| 1 | `vsModeFlag` | `0x804F7568` | `0x804F6318` | – | `u32` | `VsRemixMenu.vs_mode_flag` (`0` Default, `1` 12CB, `2` Tag Team, `3` KOTH, `4` Smashketball, `5` Tug of War). 2.0.0 has no `5`. 1.5.2 has only 12CB, which index `2` shows. |
| 2 | `twelveCbFlag` | `0x804F7F58` | `0x804F6D00` | `0x804D7608` | `u32` | `TwelveCharBattle.twelve_cb_flag`. |
| 3 | `kothTime` | `0x80502304` | `0x80500C28` | – | `u32` | `KingOfTheHill.time` (seconds, default `30`). |
| 4 | `kothTeams` | `0x80502308` | `0x80500C2C` | – | `u32` | `KingOfTheHill.teams`. |
| 5 | `staminaTotalHp` | `0x8050CE6C` | `0x8050AE00` | `0x804E2670` | `u32` | `Stamina.TOTAL_HP` (`HP - 1`, 0-based; default `0xC7` = `199`, meaning `200` HP). |
| 6–9 | `stockModeStockCount[0..3]` | `0x8050CD50 + p` | `0x8050AD10 + p` | `0x804E25A0 + p` | `u8` | `StockMode.stock_count_table[p]`, zero-extended to `u32` in the chunk (`0xFF` = default; on 1.5.2 it starts at `3`); write back as 1 byte (`val & 0xFF`). |
| 10–13 | `stockModePreviousStockCount[0..3]` | `0x8050CD54 + p` | `0x8050AD14 + p` | `0x804E25A4 + p` | `u8` | `StockMode.previous_stock_count_table[p]`, zero-extended to `u32` in the chunk (`0xFF` = default; on 1.5.2 it starts at `3`); write back as 1 byte (`val & 0xFF`). |
| 14 | `tagTeamStocks` | `0x804FD228` | `0x804FBB60` | – | `u32` | `TagTeam.stocks` (default `3`). |
| 15 | `smashketballType` | `0x80503804` | `0x80502128` | – | `u32` | `Smashketball.type` (`0` Basketball, `1` Soccer). |
| 16 | `smashketballSpawnGolden` | `0x80503808` | `0x8050212C` | – | `u32` | `Smashketball.spawn_golden`. |
| 17 | `smashketballWinningScore` | `0x8050380C` | `0x80502130` | – | `u32` | `Smashketball.winning_score` (default `10`). |
| 18 | `tugOfWarStocks` | `0x80504760` | – | – | `u32` | `TugOfWar.stocks` (default `3`). |
| 19 | `tugOfWarTeams` | `0x80504764` | – | – | `u32` | `TugOfWar.teams`. |
| 20 | `tugOfWarIs1v1` | `0x80504788` | – | – | `u32` | `TugOfWar.is_1v1`. |
| 21 | `isSaltyRunback` | `0x8048B174` | `0x8048919C` | `0x80477E34` | `u32` | `GameEnd.is_salty_runback` (read by `BGM.asm` when `preserve_salty_song` is enabled). |

**`kind = 2` write-back rules.** Index `0` (`sramRevision`) is a read-only schema check: compare it against the loaded ROM's `SRAM.REVISION` word (index `0` above) before writing any `RemixSettings` kind and reject on mismatch; **never write index `0` back to RDRAM**. Indices `6`–`13` are stored zero-extended to `u32` in the chunk payload, but live in byte tables in RDRAM — write each back as a single `u8` (`val & 0xFF`) at its exact byte address, **never as `u32`** (which would overwrite adjacent ports and adjacent tables). All other writable indices (`1`–`5` and `14`–`21`) are written back as big-endian `u32`.

## 6. Versioning and forward compatibility

Two independent mechanisms:

- **Field additions to an existing event:** always append new fields to the *end* of that event's payload, never insert in the middle. An old parser — which learned the event's size from that file's own `EventPayloads` event, which will correctly declare the *old*, smaller size for an old file — simply never reads the new trailing bytes. A new parser reading an old file sees the old, smaller declared size and correctly knows not to read fields that were never written.
- **New event types:** an old parser encountering a command code it doesn't recognize looks up its declared size in `EventPayloads` and skips exactly that many bytes, then continues from the next event.

`FileHeader.version` (currently `7`) is reserved for a breaking change to the header or the overall framing itself (e.g. the header layout, or the buffered/compressed structure) — not for anything the two mechanisms above already cover, and not for tracking which game/ROM produced a file or how that recorder's understanding of it has evolved either — that's `familyVersion`, `goodName` and `clientName` (§3.2).

Within a game family, every change to the event definitions, whether a new event type or a new trailing field, bumps `familyVersion`. Fields added after a family's version `1` are marked in the layout tables with the version that added them. Readers must remain backward-compatible with older `familyVersion` values within container versions `6` and `7` (for example, a `familyVersion` 4 reader must still accept `familyVersion` 3 and earlier files).

`smash64` `familyVersion` history, spanning container versions `6` and `7`:

- **Version 1:** initial `smash64` extension events (`MatchSettings` 75 bytes; see §5.1.3 for `teamColor`/`portTeam` caveats).
- **Version 2:** appended `teamAttack` to `MatchSettings` (76 bytes) and fixed `teamColor`/`portTeam`.
- **Version 3:** appended `sceneSeed`, `sceneSeedValid`, `sceneSeedDraws`, and `sceneSeedPrev` to `MatchSettings` (87 bytes) and added `RngSeed` (`0x0C`, §5.6).
- **Version 4:** added negative pre-match countdown frames (`-N`..`-1`, §4.2, §8.5; `RngSeed`'s first-recorded-frame rule moves to the first countdown frame, `InputFrame` for `frame <= 0` records raw `gSYControllerDevices`, and `MatchEnd.finalFrame` is `-1` on a pre-GO abort) and `PauseFrame` (`0x0D`, §5.7). When recording starts mid-match directly at `game_status == 1` (status `0` never seen, e.g. loading a savestate into an active match, which RMG-K builds that write `RomPatch` no longer record, §9), v4 records that first observed ongoing frame as frame `0` (whereas v3 dropped it on the open transition), shifting frame indices by 1 on that path. Readers must continue accepting version 3 (and earlier) files, which have only `frame >= 0` and no `PauseFrame` events. **Forward-compatibility caveat:** while old readers skip `PauseFrame` (`0x0D`) automatically via `EventPayloads`, negative countdown frames reuse existing event codes (`InputFrame`, `StateFrame`, `RngSeed`, `ItemUpdate`, `StageHazardUpdate`) and change their `frame` domain — old readers that assume `frame >= 0` cannot simply skip them by size and will break or shift indices. Parsers and libraries should keep their primary list of frames restricted to ongoing frames (`frame >= 0`) and expose countdown frames separately, so frame counts and frame-indexed analysis stay the same for a match whether it was written as version 3 or version 4.
- **Version 5:** appended `sceneFrameCounter` and `itemToggles` to `MatchSettings` (99 bytes, §5.1), added `RemixSettings` (`0x0F`, 268 bytes, §5.8) covering the 531 values of the five saved `Toggles.asm` lists, the 19 VS character-select debug menu per-port overrides, and 22 scalar Remix mode globals (always declared in `EventPayloads`; zero events written on non-Remix builds), and masked `StateFrame.hitstunCounter` to `0` outside hitstun on all builds (§5.2). Readers must continue accepting version 4 and earlier files (which have no `RemixSettings`, `sceneFrameCounter`, or `itemToggles`, and may carry unmasked `hitstunCounter` values outside hitstun).
- **Version 6:** `InputFrame` (§4.2) records raw controller state (`gSYControllerDevices[port]`) on every frame, including ongoing frames (`frame >= 1`), where versions 5 and earlier recorded the game's processed `FTStruct->input.pl` (human `R` expanded to `A|Z`, sticks clamped to `±80` and halved under the anti-piracy flag, CPU ports carrying AI output). CPU ports now record whatever their pad reports, normally neutral. No payload size change. The `0`→`1` transition warning of versions 4–5 no longer applies. Appended `backupErrorFlags` (1 byte) to `MatchSettings` (100 bytes, §5.1) so a reader can derive the game's processed input from the raw one (§4.2). Readers must continue accepting version 5 and earlier files and must branch on `familyVersion` for the meaning of ongoing-frame `InputFrame`s.
- **Version 7:** appended `gfxPlugin`, `rspPlugin` and `frameBufferEmulation` (65 bytes in all) to `SessionSettings` (81 bytes, §4.4), recorded for diagnosis only. Files before version 7 have the 16-byte `SessionSettings`: those three are unknown, not off. Also appended `holderPort` (1 byte) to `ItemUpdate` (34 bytes, §5.3). Held Items are now recorded (with `holderPort` = the holder's port, position not world-space) instead of being dropped by a near-origin position proxy, which missed Link's bomb. Files before version 7 may contain held items at a bogus hand-local position (Link's bomb is the known case). Readers must continue accepting version 6 and earlier files, whose `ItemUpdate` is 33 bytes and has no `holderPort`.

Container version history:

- **Version 7:** appended `fileId` (16 bytes) to the file header, growing it from 136 to 152 bytes (§3.1). Every existing header field keeps its offset.
- **Version 6:** original layout (136-byte header).

Readers must accept version `6` files, whose header is 136 bytes and has no `fileId`: the compressed block starts at offset `136`, and the file has no identifier. Choose the header size from `version`, not by assuming a constant.

The header only ever grows by appending fields at the end, so existing offsets never move. A reader must reject a container `version` it does not know rather than guess at its layout.

Tools that edit a file's metadata (for example player names) must keep its `fileId` unchanged, so the edited file is still recognised as the same file. A tool that creates a new recording rather than editing an existing one must generate a new `fileId`. When a tool rewrites a version `6` file as version `7`, it may generate a `fileId` at that point and keep it from then on.

The core events follow the same two rules, but have no version number of their own: core events are not part of any game family, so `familyVersion` (which is `0` for a file with no `gameFamily`) doesn't track them (a family may still define how core events behave in its files, as `smash64` version 4 does for `InputFrame` and `MatchEnd`, and such changes bump that family's `familyVersion`), and adding one is not a breaking header or framing change, so `FileHeader.version` does not change. A reader tells which core events a file has from that file's `EventPayloads` event.

Core event history, spanning container versions `6` and `7`:

- `SessionSettings` (§4.4) and `CheatCode` (§4.5) were added as new event types. Older files don't declare them; a reader treats their settings and cheats as unknown (not as defaults, and not as "no cheats").
- `SaveData` (§4.6) was added as a new event type, and `SessionSettings.saveLoadingDisabled` became `saveSource` (same byte; `0` and `1` keep their meaning). Older files don't declare `SaveData`; their save contents are unknown.
- `SessionSettings` (§4.4) grew from 16 to 81 bytes with the appended `gfxPlugin`, `rspPlugin` and `frameBufferEmulation` (first written by `smash64` `familyVersion` 7). A reader that sees the event declared at 16 bytes treats those fields as unknown.
- `RomPatch` (§4.7) was added as a new event type. Older files don't declare it; whether their ROM was patched is unknown.
- `playerNames` and the other string fields are specified as UTF-8 (§7), and writers must guarantee it; files from early writers may hold invalid UTF-8 or a name cut mid-character.

## 7. Byte order and encoding

Everything in this file — the header and every (decompressed) event payload — is **little-endian**. Values are read directly from emulated memory via `DebugMemRead8/16/32` (which already normalize to host byte order) and written to disk as raw native-layout structs on little-endian host platforms.

Every event payload has a fixed size, with no padding and no bitfields: the layout tables in §3–§5 list every field in order, and the field sizes add up to the payload size.

Floats are IEEE-754 single precision (32-bit), stored as the exact bit pattern the game itself holds in memory — reinterpret the 4 bytes as a `float`/`f32`, don't scale or convert.

Strings (`playerNames` in `MatchStart`, `gfxPlugin`/`rspPlugin` in `SessionSettings`, `goodName`/`gameFamily`/`clientName` in the header) are fixed-width byte arrays, NUL-padded, **not necessarily NUL-terminated** if the value fills the full field width — always read up to the declared field width and trim trailing NULs, never scan for a terminator past the field boundary.

**Every string field is UTF-8**, including `playerNames`, which can hold any Unicode text (non-ASCII names are expected). `gameFamily` is plain ASCII, which is also valid UTF-8. A field that is too long is cut at a character boundary, so it always decodes cleanly, and the writer replaces any byte of its source text that is not valid UTF-8 with `_`. Decode the bytes before the first NUL (or the whole field if it has none) as UTF-8.

## 8. Reference tables

### 8.1 Character IDs

Valid range `0x00`-`0x60`. The Remix tables are for 2.0.1 and 2.0.0, which number their characters the same. `SmashRemix1.5.2` differs from `0x48` on; see the end of this section.

**Vanilla (`0x00`-`0x1C`):**

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x00` | Mario |  | `0x0E` | Polygon Mario |
| `0x01` | Fox |  | `0x0F` | Polygon Fox |
| `0x02` | Donkey Kong |  | `0x10` | Polygon Donkey Kong |
| `0x03` | Samus |  | `0x11` | Polygon Samus |
| `0x04` | Luigi |  | `0x12` | Polygon Luigi |
| `0x05` | Link |  | `0x13` | Polygon Link |
| `0x06` | Yoshi |  | `0x14` | Polygon Yoshi |
| `0x07` | Captain Falcon |  | `0x15` | Polygon Captain Falcon |
| `0x08` | Kirby |  | `0x16` | Polygon Kirby |
| `0x09` | Pikachu |  | `0x17` | Polygon Pikachu |
| `0x0A` | Jigglypuff |  | `0x18` | Polygon Jigglypuff |
| `0x0B` | Ness |  | `0x19` | Polygon Ness |
| `0x0C` | Master Hand |  | `0x1A` | Giant DK |
| `0x0D` | Metal Mario |  | `0x1B` | Random |
|  |  |  | `0x1C` | (unused) |

**Remix fighters (`0x1D`-`0x4C`):**

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x1D` | Falco |  | `0x35` | Giga Bowser |
| `0x1E` | Ganondorf |  | `0x36` | Piano |
| `0x1F` | Young Link |  | `0x37` | Wolf |
| `0x20` | Dr. Mario |  | `0x38` | Conker |
| `0x21` | Wario |  | `0x39` | Mewtwo |
| `0x22` | Dark Samus |  | `0x3A` | Marth |
| `0x23` | Link (EU) |  | `0x3B` | Sonic |
| `0x24` | Samus (JP) |  | `0x3C` | Sandbag |
| `0x25` | Ness (JP) |  | `0x3D` | Super Sonic |
| `0x26` | Lucas |  | `0x3E` | Sheik |
| `0x27` | Link (JP) |  | `0x3F` | Marina |
| `0x28` | Falcon (JP) |  | `0x40` | King Dedede |
| `0x29` | Fox (JP) |  | `0x41` | Goemon |
| `0x2A` | Mario (JP) |  | `0x42` | Peppy |
| `0x2B` | Luigi (JP) |  | `0x43` | Slippy |
| `0x2C` | DK (JP) |  | `0x44` | Banjo |
| `0x2D` | Pikachu (EU) |  | `0x45` | Metal Luigi |
| `0x2E` | Jigglypuff (JP) |  | `0x46` | Ebisumaru |
| `0x2F` | Jigglypuff (EU) |  | `0x47` | Dragon King |
| `0x30` | Kirby (JP) |  | `0x48` | Crash |
| `0x31` | Yoshi (JP) |  | `0x49` | Peach |
| `0x32` | Pikachu (JP) |  | `0x4A` | Roy |
| `0x33` | Samus (EU) |  | `0x4B` | Dr. Luigi |
| `0x34` | Bowser |  | `0x4C` | Lanky Kong |

**Remix polygons (`0x4D`-`0x60`):**

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x4D` | Wario |  | `0x57` | Dark Samus |
| `0x4E` | Lucas |  | `0x58` | Marth |
| `0x4F` | Bowser |  | `0x59` | Mewtwo |
| `0x50` | Wolf |  | `0x5A` | Dedede |
| `0x51` | Dr. Mario |  | `0x5B` | Young Link |
| `0x52` | Sonic |  | `0x5C` | Goemon |
| `0x53` | Sheik |  | `0x5D` | Conker |
| `0x54` | Marina |  | `0x5E` | Banjo |
| `0x55` | Falco |  | `0x5F` | Peach |
| `0x56` | Ganondorf |  | `0x60` | Crash |

**`SmashRemix1.5.2`.** Its last ID is `0x59`. IDs up to `0x47` are as above, but it has no Crash, Peach, Roy, Dr. Luigi or Lanky Kong, so its polygons come five earlier: `0x48`-`0x59` are the polygons listed above as `0x4D`-`0x5E`, in the same order. It has no Polygon Peach or Polygon Crash. Check `goodName` before naming any ID from `0x48` up.

### 8.2 Stage IDs

**Vanilla:**

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x00` | Peach's Castle |  | `0x09` | Dream Land Beta 1 |
| `0x01` | Sector Z |  | `0x0A` | Dream Land Beta 2 |
| `0x02` | Congo Jungle |  | `0x0B` | How to Play |
| `0x03` | Planet Zebes |  | `0x0C` | Mini Yoshi's Island |
| `0x04` | Hyrule Castle |  | `0x0D` | Meta Crystal |
| `0x05` | Yoshi's Island |  | `0x0E` | Duel Zone |
| `0x06` | Dream Land |  | `0x0F` | Race to the Finish |
| `0x07` | Saffron City |  | `0x10` | Final Destination |
| `0x08` | Mushroom Kingdom |  |  |  |

Remix adds a very large number of additional stages (`0x29` onward, into the `0xD0`+ range) not enumerated here — see the *Known limitations* note in §9.

### 8.3 Action state IDs

`0x000`-`0x0DB` are shared across every character; `>= 0x0DC` is character-specific. Where a name ends in a numbered/lettered range (e.g. `Walk1-3`), the `Value` column's range covers that many consecutive, individually-meaningful states in that order — not one state that happens to span multiple codes.

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x000` | DeadD (KO bottom) |  | `0x054` | CliffCatch |
| `0x001` | DeadS (KO side) |  | `0x055` | CliffWait |
| `0x002` | DeadU (KO top) |  | `0x056` | CliffQuick |
| `0x003` | ScreenKO |  | `0x057-0x058` | CliffClimbQuick1-2 |
| `0x004` | ScreenKOWait |  | `0x059` | CliffSlow |
| `0x005` | Entry (spawn) |  | `0x05A-0x05B` | CliffClimbSlow1-2 |
| `0x007` | Revive1 |  | `0x05C-0x05F` | CliffAttack Quick/Slow |
| `0x008` | Revive2 |  | `0x060-0x063` | CliffEscape Quick/Slow |
| `0x009` | ReviveWait |  | `0x064-0x07D` | Item pickup/throw actions |
| `0x00A` | Idle |  | `0x07E-0x097` | Item-specific attacks |
| `0x00B-0x00D` | Walk1-3 |  | `0x098` | ShieldOn |
| `0x00F` | Dash |  | `0x099` | Shield |
| `0x010` | Run |  | `0x09A` | ShieldOff |
| `0x011` | RunBrake |  | `0x09B` | ShieldStun |
| `0x012` | Turn |  | `0x09C` | RollF |
| `0x013` | TurnRun |  | `0x09D` | RollB |
| `0x014` | JumpSquat |  | `0x09E` | ShieldBreak |
| `0x015` | ShieldJumpSquat |  | `0x09F` | ShieldBreakFall |
| `0x016` | JumpF |  | `0x0A0-0x0A3` | Stun land/start |
| `0x017` | JumpB |  | `0x0A4` | Stun |
| `0x018` | JumpAerialF |  | `0x0A5` | Sleep |
| `0x019` | JumpAerialB |  | `0x0A6` | Grab |
| `0x01A` | Fall |  | `0x0A7` | GrabPull |
| `0x01B` | FallAerial |  | `0x0A8` | GrabWait |
| `0x01C` | Crouch |  | `0x0A9` | ThrowF |
| `0x01D` | CrouchIdle |  | `0x0AA` | ThrowB |
| `0x01E` | CrouchEnd |  | `0x0AB-0x0B3` | Captured/inhaled/egg-laid |
| `0x01F` | LandingLight |  | `0x0B5-0x0BC` | Being thrown |
| `0x020` | LandingHeavy |  | `0x0BD` | Taunt |
| `0x021` | Pass (platform drop) |  | `0x0BE` | Jab1 |
| `0x022` | ShieldDrop |  | `0x0BF` | Jab2 |
| `0x023` | Teeter |  | `0x0C0` | DashAttack |
| `0x024` | TeeterStart |  | `0x0C1-0x0C5` | FTilt (High->Low) |
| `0x025-0x027` | DamageHigh1-3 |  | `0x0C7` | UTilt |
| `0x028-0x02A` | DamageMid1-3 |  | `0x0C9` | DTilt |
| `0x02B-0x02D` | DamageLow1-3 |  | `0x0CA-0x0CE` | FSmash (High->Low) |
| `0x02E-0x030` | DamageAir1-3 |  | `0x0CF` | USmash |
| `0x031-0x032` | DamageElec1-2 |  | `0x0D0` | DSmash |
| `0x033` | DamageFlyHigh |  | `0x0D1` | Nair |
| `0x034` | DamageFlyMid |  | `0x0D2` | Fair |
| `0x035` | DamageFlyLow |  | `0x0D3` | Bair |
| `0x036` | DamageFlyTop |  | `0x0D4` | Uair |
| `0x037` | DamageFlyRoll |  | `0x0D5` | Dair |
| `0x038` | WallBounce |  | `0x0D6-0x0DA` | Aerial landing lag (N/F/B/U/D) |
| `0x039` | Tumble |  | `0x0DB` | LandingAirX (Z-cancel) |
| `0x03A` | FallSpecial |  |  |  |
| `0x03B` | LandingSpecial |  |  |  |
| `0x03C` | Tornado |  |  |  |
| `0x03D` | Barrel |  |  |  |
| `0x03E-0x041` | Pipe |  |  |  |
| `0x042` | CeilingBonk |  |  |  |
| `0x043-0x048` | Knocked down/getup |  |  |  |
| `0x049-0x04A` | TechF/TechB |  |  |  |
| `0x04B-0x04E` | Getup roll fwd/back |  |  |  |
| `0x04F` | DownAttackD |  |  |  |
| `0x050` | DownAttackU |  |  |  |
| `0x051` | Tech |  |  |  |
| `0x052` | Clang |  |  |  |
| `0x053` | ClangRecoil |  |  |  |

Derived predicates a consumer may find useful: dead/being-KO'd = `actionStateId <= 0x004`; respawning = `actionStateId == 0x005` or `0x007`-`0x009`; in hitstun = `actionStateId` in `0x025`-`0x039` (or check `hitstunCounter` directly in `familyVersion` 5+); shielding = `actionStateId` in `0x098`-`0x09B`; grabbed = `actionStateId` in `0x0AB`-`0x0BC`; attacking = `actionStateId >= 0x0BE`. Airborne state should come from `groundedState`, not be inferred from `actionStateId` alone.

#### 8.3.1 Character-specific action states (`>= 0x0DC`)

**There is no cross-character ID sharing at the engine level.** Every character's status enum independently restarts at `0x0DC` in its own source file — the same numeric value means something different (or nothing) per character, entirely dependent on which character is asking. **The one exception**: Luigi's status table is byte-for-byte identical to Mario's and points at the literal same functions — not merely coincidentally same-numbered — so the two share one table below. No other pair shares code this way; every other character below has genuinely its own, independently-verified table (confirmed directly against each character's own `ftchar/ft<name>/ft<name>.h` in the decompilation, not inferred or guessed).

A handful of states in this range are **not** special moves despite sharing the block: `Attack13` (Mario/Luigi/Falcon/Link/Ness) and `Attack100Start/Loop/End` (Fox/Kirby/Jigglypuff) are jab-combo continuation states that simply live in the same numeric block as the specials in the original engine's per-character table layout.

These tables cover the original 12 characters only (by moveset, i.e. also covering their same-moveset Polygon/JP/EU-region variant IDs, but *not* any Remix-added unique character, even one that looks like a reskin, e.g. `Dr. Mario`/`Dr. Luigi`/`Dark Samus`/`Giant DK`: unlike Polygon/JP/EU variants, these are not confirmed to share the original character's code). A character-specific ID for any character not covered below has no name yet and should render as a generic placeholder (e.g. `Special 0x0DC`).

No Japanese names exist for any of the states below — like `ItemUpdate`'s `kind`, these come straight from the decompilation's English symbol names, and guessing a translation would be worse than not having one.

**Mario / Luigi** (9 states, `0x0DC`-`0x0E4`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack13 (jab-combo continuation, not a special) |  | `0x0E0` | SpecialAirN |
| `0x0DD` | AppearR |  | `0x0E1` | SpecialHi |
| `0x0DE` | AppearL |  | `0x0E2` | SpecialAirHi |
| `0x0DF` | SpecialN |  | `0x0E3` | SpecialLw |
|  |  |  | `0x0E4` | SpecialAirLw |

**Fox** (26 states, `0x0DC`-`0x0F5`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack100Start (jab-combo continuation, not a special) |  | `0x0EA` | SpecialAirHiEnd |
| `0x0DD` | Attack100Loop (jab-combo continuation, not a special) |  | `0x0EB` | SpecialAirHiBound |
| `0x0DE` | Attack100End (jab-combo continuation, not a special) |  | `0x0EC` | SpecialLwStart |
| `0x0DF` | AppearR |  | `0x0ED` | SpecialLwHit |
| `0x0E0` | AppearL |  | `0x0EE` | SpecialLwEnd |
| `0x0E1` | SpecialN |  | `0x0EF` | SpecialLwLoop |
| `0x0E2` | SpecialAirN |  | `0x0F0` | SpecialLwTurn |
| `0x0E3` | SpecialHiStart |  | `0x0F1` | SpecialAirLwStart |
| `0x0E4` | SpecialAirHiStart |  | `0x0F2` | SpecialAirLwHit |
| `0x0E5` | SpecialHiHold |  | `0x0F3` | SpecialAirLwEnd |
| `0x0E6` | SpecialAirHiHold |  | `0x0F4` | SpecialAirLwLoop |
| `0x0E7` | SpecialHi |  | `0x0F5` | SpecialAirLwTurn |
| `0x0E8` | SpecialAirHi |  |  |  |
| `0x0E9` | SpecialHiEnd |  |  |  |

**Donkey Kong** (30 states, `0x0DC`-`0x0F9`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | AppearR |  | `0x0EB` | ThrowFWait |
| `0x0DD` | AppearL |  | `0x0EC` | ThrowFWalkSlow |
| `0x0DE` | SpecialNStart |  | `0x0ED` | ThrowFWalkMiddle |
| `0x0DF` | SpecialAirNStart |  | `0x0EE` | ThrowFWalkFast |
| `0x0E0` | SpecialNLoop |  | `0x0EF` | ThrowFTurn |
| `0x0E1` | SpecialAirNLoop |  | `0x0F0` | ThrowFKneeBend |
| `0x0E2` | SpecialNEnd |  | `0x0F1` | ThrowFFall |
| `0x0E3` | SpecialAirNEnd |  | `0x0F2` | ThrowFLanding |
| `0x0E4` | SpecialNFull |  | `0x0F3` | ThrowFDamage (ThrowFEnd) |
| `0x0E5` | SpecialAirNFull |  | `0x0F4` | ThrowFF |
| `0x0E6` | SpecialHi |  | `0x0F5` | ThrowAirFF |
| `0x0E7` | SpecialAirHi |  | `0x0F6` | HeavyThrowF |
| `0x0E8` | SpecialLwStart |  | `0x0F7` | HeavyThrowB |
| `0x0E9` | SpecialLwLoop |  | `0x0F8` | HeavyThrowF4 |
| `0x0EA` | SpecialLwEnd |  | `0x0F9` | HeavyThrowB4 |

**Samus** (11 states, `0x0DC`-`0x0E6`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | AppearR |  | `0x0E2` | SpecialAirNEnd |
| `0x0DD` | AppearL |  | `0x0E3` | SpecialHi |
| `0x0DE` | SpecialNStart |  | `0x0E4` | SpecialAirHi |
| `0x0DF` | SpecialNLoop |  | `0x0E5` | SpecialLw |
| `0x0E0` | SpecialNEnd |  | `0x0E6` | SpecialAirLw |
| `0x0E1` | SpecialAirNStart |  |  |  |

**Link** (17 states, `0x0DC`-`0x0EC`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack13 (jab-combo continuation, not a special) |  | `0x0E5` | SpecialN |
| `0x0DD` | Attack100Start |  | `0x0E6` | SpecialNGet |
| `0x0DE` | Attack100Loop |  | `0x0E7` | SpecialNEmpty |
| `0x0DF` | Attack100End |  | `0x0E8` | SpecialAirN |
| `0x0E0` | AppearR |  | `0x0E9` | SpecialAirNReturn |
| `0x0E1` | AppearL |  | `0x0EA` | SpecialAirNEmpty |
| `0x0E2` | SpecialHi |  | `0x0EB` | SpecialLw |
| `0x0E3` | SpecialHiEnd |  | `0x0EC` | SpecialAirLw |
| `0x0E4` | SpecialAirHi |  |  |  |

**Yoshi** (14 states, `0x0DC`-`0x0E9`) — `SpecialHi`/`SpecialAirHi` here are the plain double-jump slot; Yoshi has no real up-B:

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | AppearR |  | `0x0E3` | SpecialAirLwLoop |
| `0x0DD` | AppearL |  | `0x0E4` | SpecialN |
| `0x0DE` | SpecialHi |  | `0x0E5` | SpecialNCatch |
| `0x0DF` | SpecialAirHi |  | `0x0E6` | SpecialNRelease |
| `0x0E0` | SpecialLwStart |  | `0x0E7` | SpecialAirN |
| `0x0E1` | SpecialLwLanding |  | `0x0E8` | SpecialAirNCatch |
| `0x0E2` | SpecialAirLwStart |  | `0x0E9` | SpecialAirNRelease |

**Captain Falcon** (19 states, `0x0DC`-`0x0EE`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack13 (jab-combo continuation, not a special) |  | `0x0E6` | SpecialLw |
| `0x0DD` | Attack100Start |  | `0x0E7` | SpecialLwAir |
| `0x0DE` | Attack100Loop |  | `0x0E8` | SpecialLwLanding |
| `0x0DF` | Attack100End |  | `0x0E9` | SpecialAirLw |
| `0x0E0` | AppearRStart |  | `0x0EA` | SpecialLwBound |
| `0x0E1` | AppearLStart |  | `0x0EB` | SpecialHi |
| `0x0E2` | AppearREnd |  | `0x0EC` | SpecialHiCatch |
| `0x0E3` | AppearLEnd |  | `0x0ED` | SpecialHiThrow |
| `0x0E4` | SpecialN |  | `0x0EE` | SpecialAirHi |
| `0x0E5` | SpecialAirN |  |  |  |

**Pikachu** (18 states, `0x0DC`-`0x0ED`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | AppearR |  | `0x0E6` | SpecialAirLwHit |
| `0x0DD` | AppearL |  | `0x0E7` | SpecialAirLwEnd |
| `0x0DE` | SpecialN |  | `0x0E8` | SpecialHiStart |
| `0x0DF` | SpecialAirN |  | `0x0E9` | SpecialHi |
| `0x0E0` | SpecialLwStart |  | `0x0EA` | SpecialHiEnd |
| `0x0E1` | SpecialLwLoop |  | `0x0EB` | SpecialAirHiStart |
| `0x0E2` | SpecialLwHit |  | `0x0EC` | SpecialAirHi |
| `0x0E3` | SpecialLwEnd |  | `0x0ED` | SpecialAirHiEnd |
| `0x0E4` | SpecialAirLwStart |  |  |  |
| `0x0E5` | SpecialAirLwLoop |  |  |  |

**Jigglypuff** (16 states, `0x0DC`-`0x0EB`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack100Start (unused) |  | `0x0E4` | AppearR |
| `0x0DD` | Attack100Loop (unused) |  | `0x0E5` | AppearL |
| `0x0DE` | Attack100End (unused) |  | `0x0E6` | SpecialN |
| `0x0DF` | JumpAerialF1 |  | `0x0E7` | SpecialAirN |
| `0x0E0` | JumpAerialF2 |  | `0x0E8` | SpecialHi |
| `0x0E1` | JumpAerialF3 |  | `0x0E9` | SpecialAirHi |
| `0x0E2` | JumpAerialF4 |  | `0x0EA` | SpecialLw |
| `0x0E3` | JumpAerialF5 |  | `0x0EB` | SpecialAirLw |

**Ness** (25 states, `0x0DC`-`0x0F4`):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack13 (jab-combo continuation, not a special) |  | `0x0E9` | SpecialAirHiHold |
| `0x0DD` | AppearRStart |  | `0x0EA` | SpecialAirHiEnd |
| `0x0DE` | AppearLStart |  | `0x0EB` | SpecialAirHiBound |
| `0x0DF` | AppearWait |  | `0x0EC` | SpecialAirHiJibaku |
| `0x0E0` | AppearREnd |  | `0x0ED` | SpecialLwStart |
| `0x0E1` | AppearLEnd |  | `0x0EE` | SpecialLwHold |
| `0x0E2` | SpecialN |  | `0x0EF` | SpecialLwHit |
| `0x0E3` | SpecialAirN |  | `0x0F0` | SpecialLwEnd |
| `0x0E4` | SpecialHiStart |  | `0x0F1` | SpecialAirLwStart |
| `0x0E5` | SpecialHiHold |  | `0x0F2` | SpecialAirLwHold |
| `0x0E6` | SpecialHiEnd |  | `0x0F3` | SpecialAirLwHit |
| `0x0E7` | SpecialHiJibaku |  | `0x0F4` | SpecialAirLwEnd |
| `0x0E8` | SpecialAirHiStart |  |  |  |

**Kirby** (83 states, `0x0DC`-`0x12E`) — by far the largest, since it includes a full duplicate move-set slot for every character whose neutral-B he can copy. `Purin` is Jigglypuff's Japanese name, used verbatim in the decompilation's own symbol names. There is no `CopyKirbySpecialN` and no Copy-DK-SpecialHi/Lw slots, since only neutral-B is copyable — matches the decompilation's own naming exactly, nothing inferred:

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x0DC` | Attack100Start (jab-combo continuation, not a special) |  | `0x101` | SpecialHiLanding |
| `0x0DD` | Attack100Loop (jab-combo continuation, not a special) |  | `0x102` | SpecialAirHi |
| `0x0DE` | Attack100End (jab-combo continuation, not a special) |  | `0x103` | SpecialAirHiFall |
| `0x0DF` | JumpAerialF1 |  | `0x104` | SpecialLwStart |
| `0x0E0` | JumpAerialF2 |  | `0x105` | SpecialLwUnk |
| `0x0E1` | JumpAerialF3 |  | `0x106` | SpecialLwHold |
| `0x0E2` | JumpAerialF4 |  | `0x107` | SpecialLwEnd |
| `0x0E3` | JumpAerialF5 |  | `0x108` | SpecialAirLwStart |
| `0x0E4` | ThrowF |  | `0x109` | SpecialAirLwHold |
| `0x0E5` | ThrowFFall |  | `0x10A` | SpecialAirLwLanding |
| `0x0E6` | ThrowFLanding |  | `0x10B` | SpecialAirLwFall |
| `0x0E7` | CopyMarioSpecialN |  | `0x10C` | SpecialAirLwEnd |
| `0x0E8` | CopyMarioSpecialAirN |  | `0x10D` | SpecialNStart |
| `0x0E9` | CopyLuigiSpecialN |  | `0x10E` | SpecialNLoop |
| `0x0EA` | CopyLuigiSpecialAirN |  | `0x10F` | SpecialNEnd |
| `0x0EB` | CopyFoxSpecialN |  | `0x110` | SpecialNCatch |
| `0x0EC` | CopyFoxSpecialAirN |  | `0x111` | SpecialNEat |
| `0x0ED` | CopySamusSpecialNStart |  | `0x112` | SpecialNThrow |
| `0x0EE` | CopySamusSpecialNLoop |  | `0x113` | SpecialNWait |
| `0x0EF` | CopySamusSpecialNEnd |  | `0x114` | SpecialNTurn |
| `0x0F0` | CopySamusSpecialAirNStart |  | `0x115` | SpecialNCopy |
| `0x0F1` | CopySamusSpecialAirNEnd |  | `0x116` | SpecialAirNStart |
| `0x0F2` | CopyDonkeySpecialNStart |  | `0x117` | SpecialAirNLoop |
| `0x0F3` | CopyDonkeySpecialAirNStart |  | `0x118` | SpecialAirNEnd |
| `0x0F4` | CopyDonkeySpecialNLoop |  | `0x119` | SpecialAirNCatch |
| `0x0F5` | CopyDonkeySpecialAirNLoop |  | `0x11A` | SpecialAirNEat |
| `0x0F6` | CopyDonkeySpecialNEnd |  | `0x11B` | SpecialAirNThrow |
| `0x0F7` | CopyDonkeySpecialAirNEnd |  | `0x11C` | SpecialAirNWait |
| `0x0F8` | CopyDonkeySpecialNFull |  | `0x11D` | SpecialAirNTurn |
| `0x0F9` | CopyDonkeySpecialAirNFull |  | `0x11E` | SpecialAirNCopy |
| `0x0FA` | AppearR |  | `0x11F` | CopyLinkSpecialN |
| `0x0FB` | AppearL |  | `0x120` | CopyLinkSpecialNGet |
| `0x0FC` | CopyPikachuSpecialN |  | `0x121` | CopyLinkSpecialNEmpty |
| `0x0FD` | CopyPikachuSpecialAirN |  | `0x122` | CopyLinkSpecialAirN |
| `0x0FE` | CopyNessSpecialN |  | `0x123` | CopyLinkSpecialAirNReturn |
| `0x0FF` | CopyNessSpecialAirN |  | `0x124` | CopyLinkSpecialAirNEmpty |
| `0x100` | SpecialHi |  | `0x125` | CopyPurinSpecialN |
|  |  |  | `0x126` | CopyPurinSpecialAirN |
|  |  |  | `0x127` | CopyCaptainSpecialN |
|  |  |  | `0x128` | CopyCaptainSpecialAirN |
|  |  |  | `0x129` | CopyYoshiSpecialN |
|  |  |  | `0x12A` | CopyYoshiSpecialNCatch |
|  |  |  | `0x12B` | CopyYoshiSpecialNRelease |
|  |  |  | `0x12C` | CopyYoshiSpecialAirN |
|  |  |  | `0x12D` | CopyYoshiSpecialAirNCatch |
|  |  |  | `0x12E` | CopyYoshiSpecialAirNRelease |

### 8.4 Controller button bits (`InputFrame.buttons`)

| Bit | Button |  | Bit | Button |
| --: | --- | --- | --: | --- |
| `0x8000` | A |  | `0x0100` | D-Right |
| `0x4000` | B |  | `0x0020` | L |
| `0x2000` | Z |  | `0x0010` | R |
| `0x1000` | Start |  | `0x0008` | C-Up |
| `0x0800` | D-Up |  | `0x0004` | C-Down |
| `0x0400` | D-Down |  | `0x0002` | C-Left |
| `0x0200` | D-Left |  | `0x0001` | C-Right |

### 8.5 `game_status` (internal, not directly exposed as an event field)

Governs the recorder's own state machine (not written to the file directly, but explains the `frame` counter's range, `PauseFrame` emission, and `MatchEnd.endReason`):

- `0` (`nSCBattleGameStatusWait`): pre-match countdown. From `smash64` `familyVersion` 4, recording begins at the first `game_status == 0` frame the recorder sees (once seated fighters exist); these frames produce normal `InputFrame`/`StateFrame`/`RngSeed`/`ItemUpdate`/`StageHazardUpdate` events, buffered and renumbered `-N`..`-1` at GO (`-M`..`-1` if emulation stops, is reset, or the session ends before GO). `N` varies (~390 frames for a full vanilla countdown, ~90 entry + 300 countdown); readers must not assume a fixed `N`. (In `familyVersion` 3 and earlier, `game_status == 0` frames were not recorded.)
- `1` (`nSCBattleGameStatusGo`): ongoing match. `frame == 0` is the first frame this state is observed ("GO"), and each ongoing frame advances `frame` by `1` (`0, 1, 2, ...`).
- `2` (`nSCBattleGameStatusPause`): paused. From `smash64` `familyVersion` 4, produces `PauseFrame` events for all 4 ports (§5.7) without advancing `frame` and without `StateFrame`/`RngSeed`/`ItemUpdate`/`StageHazardUpdate`. (Skipped in `familyVersion` 3 and earlier.)
- `3` (`nSCBattleGameStatusUnpause`): unpausing (the unpause START frame plus 20 camera-restore frames for a normal pause, or 0 extra restore frames for `nIFPauseKindPlayerNA`, while `gcRunAll()` remains halted). From `smash64` `familyVersion` 4, continues emitting `PauseFrame` events (§5.7) with `pauseIndex` incrementing until `game_status` returns to `1`.
- `5` (`nSCBattleGameStatusEnd`): normal match end. Finalizes the recording as normal end (`MatchEnd.endReason == 1`).
- `6` (`nSCBattleGameStatusBossDefeat`): post-end sequence following status `5` on every normal VS match end (transitions to status `7` via `ifCommonBattleBossDefeatUpdateInterface()`). Not recorded.
- `7` (`nSCBattleGameStatusSet`): final exit transition (3 frames running `gcRunAll()` — advancing unpaused processes and potentially drawing RNG — before leaving the VS battle screen). Reached both after every normal VS match end (`5`→`6`→`7`) and directly from a pause-menu `A+B+R+Z` reset (`2`→`7`, which sets `gSCManagerSceneData.is_reset = TRUE`; the `A+B+R+Z` frame itself reads back as `7`). Neither the `A+B+R+Z` frame nor the trailing status-`7` frames are recorded; `MatchEnd.endReason` (`0` aborted vs `1` normal) is determined by `is_reset` (or screen exit / emulator stop), not by status `7` alone.

### 8.6 `ItemUpdate.linkId` and `.kind` (`smash64` family)

`linkId` (`ItemUpdate` offset `0x08`) is `4` (Item) or `5` (Weapon) — this recorder never emits any other value. It selects which of the two enums below `kind` is a value from.

**`WPKind`** (`linkId == 5` — free-flying character special-move projectiles):

| Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- |
| `0x00` | Fireball |  | `0x10` | BulletNormal |
| `0x01` | Blaster |  | `0x11` | BulletHard |
| `0x02` | ChargeShot |  | `0x12` | ArwingLaser2D |
| `0x03` | SamusBomb |  | `0x13` | ArwingLaser3D |
| `0x04` | Cutter |  | `0x14` | LGunAmmo |
| `0x05` | EggThrow |  | `0x15` | FFlowerFlame |
| `0x06` | YoshiStar |  | `0x16` | StarRodStar |
| `0x07` | Boomerang |  | `0x17`-`0x1F` | Pokémon/monster weapons (not individually enumerated here) |
| `0x08` | SpinAttack |  |  |  |
| `0x09` | ThunderJoltAir |  |  |  |
| `0x0A` | ThunderJoltGround |  |  |  |
| `0x0B` | ThunderHead |  |  |  |
| `0x0C` | ThunderTrail |  |  |  |
| `0x0D` | PKFire |  |  |  |
| `0x0E` | PKThunderHead |  |  |  |
| `0x0F` | PKThunderTrail |  |  |  |

`0x1F` is `nWPKindMonsterEnd` — Remix's own mod-added weapon IDs continue numbering from there.

**`ITKind`** (`linkId == 4` — thrown/spawned items, stage hazard objects, and some fighter-held things like Link's pulled bomb):

| Value | Name |  | Value | Name |  | Value | Name |
| --: | --- | --- | --: | --- | --- | --: | --- |
| `0x00` | Crate |  | `0x0F` | Bob-omb |  | `0x1E` | Venusaur |
| `0x01` | Barrel |  | `0x10` | Bumper |  | `0x1F` | Porygon |
| `0x02` | Capsule |  | `0x11` | GreenShell |  | `0x20` | Onix |
| `0x03` | Egg |  | `0x12` | RedShell |  | `0x21` | Snorlax |
| `0x04` | MaximTomato |  | `0x13` | Pokéball |  | `0x22` | Goldeen |
| `0x05` | Heart |  | `0x14` | PKFirePillar |  | `0x23` | Meowth |
| `0x06` | Star |  | `0x15` | Bomb |  | `0x24` | Charizard |
| `0x07` | BeamSword |  | `0x16` | PowBlock |  | `0x25` | Beedrill |
| `0x08` | HomeRunBat |  | `0x17` | Bumper (stage) |  | `0x26` | Blastoise |
| `0x09` | Fan |  | `0x18` | PiranhaPlant |  | `0x27` | Chansey |
| `0x0A` | StarRod |  | `0x19` | Target |  | `0x28` | Starmie |
| `0x0B` | RayGun |  | `0x1A` | RTTFBomb |  | `0x29` | Hitmonlee |
| `0x0C` | FireFlower |  | `0x1B` | Chansey (stage) |  | `0x2A` | Koffing |
| `0x0D` | Hammer |  | `0x1C` | Electrode |  | `0x2B` | Clefairy |
| `0x0E` | MotionSensorBomb |  | `0x1D` | Charmander |  | `0x2C` | Mew |

Two entries repeat a name at a different value (`Bumper` at both `0x10` and `0x17`; `Chansey` at both `0x1B` and `0x27`) — that's the source enum's own structure, not a transcription error. Remix's `BOWSER_BOMB` is a custom out-of-range value (`0x011A`) specific to one stage hazard, not part of the normal `0x00`-`0x2C` span.

### 8.7 `StageHazardUpdate.hazardFlags` bits (`smash64` family)

| Bit | Meaning |
| --: | --- |
| `0x01` | Whispy Woods is currently blowing (Dream Land only). |
| `0x02` | Wind direction: `0` = blowing left, `1` = blowing right. Only meaningful when bit `0x01` is also set. |

All other bits are currently always `0`, reserved for hazards not yet tracked (Zebes' rising acid, Duel Zone's disappearing platforms, …).

### 8.8 `RemixSettings` `kind 0` indices

The tables below are for `SmashRemix2.0.1`; the other versions are at the end of this section. Dense 0-based index (`0..530`, `totalCount == 531`, `sramRevision == 0x00F7`) produced by walking `Toggles.block_head_table[0..4]` (`0x80469DEC`) on `SmashRemix2.0.1` (§5.8). A replayer does not need this table; it is for analysis tools inspecting `kind 0` values by name.

**Remix Settings (`0..31`):**

| Idx | Setting | Range / Values |  | Idx | Setting | Range / Values |
| --: | --- | --- | --- | --: | --- | --- |
| 0 | Skip Results Screen | `0` Off, `1` On, `2` On Reset |  | 16 | Salty Runback | `0` Off, `1` A+B+Z+R+Start, `2` +Dpad-L |
| 1 | Hold To Pause | `0` Off, `1` On (30-frame hold, pauses on the 31st) |  | 17 | Widescreen | `0`–`1` |
| 2 | CSS Panel Menu | `0`–`1` |  | 18 | Stereo Fix for Hit SFX | `0`–`1` |
| 3 | Color Overlays | `0`–`1` |  | 19 | Random Select | `0` Default, `1` +Bonus, `2` All, `3` Vanilla |
| 4 | Cinematic Entry | `0` Default, `1` Always, `2` Never |  | 20 | Disable HUD | `0` Off, `1` Pause, `2` All |
| 5 | Flash On Z-Cancel | `0`–`1` |  | 21 | Disable Anti-Aliasing | `0`–`1` |
| 6 | FPS Display | `0` Off, `1` Normal, `2` Overclocked |  | 22 | Always Show Full Results | `0`–`1` |
| 7 | Model Display | `0` Default, `1` Hi Poly, `2` Lo Poly |  | 23 | Skip Start Cheer | `0` Off, `1` Training, `2` +Bonus |
| 8 | Special Model Display | `0` Off, `1` Hitbox, `2` Hitbox+, `3` ECB |  | 24 | Default CPU Level (VS) | `0` Default, `1`–`10` |
| 9 | Advanced Hurtbox Display | `0`–`1` |  | 25 | Jigglypuff Sing GFX Anims | `0`–`1` |
| 10 | Hold To Exit Training | `0`–`1` |  | 26 | 'L' Selects Random Character | `0`–`1` |
| 11 | Improved Combo Meter | `0`–`1` |  | 27 | Dpad CSS Cursor Control | `0`–`1` |
| 12 | Tech Chase Combo Meter | `0`–`1` |  | 28 | PK Thunder Reflect Crash Fix | `0`–`1` |
| 13 | Combo Meter | `0`–`1` |  | 29 | Flash Guard | `0`–`1` |
| 14 | 1v1 Combo Meter Swap | `0`–`1` |  | 30 | Screenshake | `0` Default, `1` Light, `2` Off |
| 15 | Neutral Spawns | `0`–`1` |  | 31 | BlastZone GFX | `0` Default, `1` Off, `2` Reduced |

**Gameplay Settings (`32..62`):** same 31 fields and value tables as `MatchSettings` `0x24..0x42` (§5.1.1), in identical order (`32` = `hitstun` through `62` = `stopwatchItem`).

**Music Settings (`63..363`):**

| Idx | Setting | Range / Values |
| --: | --- | --- |
| 63 | Play Music | `0` Off, `1` On |
| 64 | Random Music | `0` Off, `1` On |
| 65 | Salty Runback Preserves Song | `0` Off, `1` On |
| 66 | Menu Music | `0`–`22` |
| 67 | Music Title at Match Start | `0`–`1` |
| 68 | BGM Volume | `0`–`10` |
| 69 | SFX Volume | `0`–`10` |
| 70 | Load Profile (Music) | `0`–`7` |
| 71–86 | Random Music Pool (16 vanilla tracks) | `0`–`1` each (alphabetical: `Bonus` through `Yoshi's Island`) |
| 87–363 | Random Music Pool (277 custom tracks) | `0`–`1` each (alphabetical: `7AM` through `Yoshi's Tropical Island`) |

**Stage Settings (`364..516`):**

| Idx | Setting | Range / Values |
| --: | --- | --- |
| 364–371 | Core Stage Settings (8) | Same 8 fields and value tables as `MatchSettings` `0x43..0x4A` (§5.1.2), in identical order (`364` = `stageSelectLayout` through `371` = `yoshiIslandCloudAnims`). |
| 372 | Load Profile (Stage) | `0`–`8` |
| 373–388 | Random Stage Pool (16 vanilla stages) | `0`–`1` each (alphabetical: `Congo Jungle` through `Yoshi's Island`) |
| 389–516 | Random Stage Pool (128 custom stages) | `0`–`1` each (alphabetical: `Acorn Plains` through `Yoshi's Story`) |

**Pokémon Settings (`517..530`):**

| Idx | Setting | Range / Values |  | Idx | Setting | Range / Values |
| --: | --- | --- | --- | --: | --- | --- |
| 517 | Pokémon SFX | `0` Default, `1` Japanese, `2` Random |  | 524 | Blastoise | `0`–`1` |
| 518 | Onix | `0`–`1` |  | 525 | Chansey | `0`–`1` |
| 519 | Snorlax | `0`–`1` |  | 526 | Starmie | `0`–`1` |
| 520 | Goldeen | `0`–`1` |  | 527 | Hitmonlee | `0`–`1` |
| 521 | Meowth | `0`–`1` |  | 528 | Koffing | `0`–`1` |
| 522 | Charizard | `0`–`1` |  | 529 | Clefairy | `0`–`1` |
| 523 | Beedrill | `0`–`1` |  | 530 | Mew | `0`–`1` |

**`SmashRemix2.0.0` (`0..524`, `totalCount == 525`, `sramRevision == 0x00F5`).** The same settings in the same order, without the six that 2.0.1 added: BlastZone GFX (`31` above), Japanese Stun/Sleep (`36`), BGM Volume (`68`), SFX Volume (`69`), the music track `Lost` (`230`) and the stage `Autumn How to Play` (`389`). The lists start at `0` (Remix), `31` (Gameplay), `61` (Music), `359` (Stage) and `511` (Pokémon).

**`SmashRemix1.5.2` (`0..463`, `totalCount == 464`, `sramRevision == 0x00C2`).**

| Idx | Setting |
| --: | --- |
| 0–30 | Remix Settings, as `0`–`30` above, with these differences: `0` Skip Results Screen is `0`–`1`; `16` Salty Runback's `2` is +Dpad-R; `19` is Random Select With Variants, `0`–`1`; `23` is Skip Training Start Cheer, `0`–`1` |
| 31–52 | Gameplay Settings: the 22 fields of `MatchSettings` `0x24..0x42` that this version has (§5.1.1), in the same order |
| 53–57 | Play Music, Random Music, Salty Runback Preserves Song, Menu Music, Music Title at Match Start. Menu Music is `0`–`17`: `0`–`13` as on 2.0.1, then `14`–`16` the random choices and `17` Off (`19`–`22` on 2.0.1) |
| 58 | Load Profile (Music) |
| 59–74 | Random Music Pool (16 vanilla tracks), in the same order as `71`–`86` above |
| 75–306 | Random Music Pool (232 custom tracks), not in alphabetical order |
| 307–314 | Core Stage Settings (8), as `364`–`371` above |
| 315 | Load Profile (Stage) |
| 316–331 | Random Stage Pool (16 vanilla stages), in the same order as `373`–`388` above |
| 332–449 | Random Stage Pool (118 custom stages), not in alphabetical order |
| 450–463 | Pokémon Settings, as `517`–`530` above |

The order of the 1.5.2 custom tracks and stages is that of `src/Toggles.asm` in Smash Remix's source at version 1.5.2.

## 9. Known limitations / not yet implemented

- **Hitbox/hurtbox tracking is deliberately not included.** Per-frame hitbox and hurtbox geometry is not recorded. It can be added later as a new event type if there's a concrete need.
- **Item/weapon tracking has no velocity, damage, owner/attacker port, or expiration data.** `ItemUpdate` (§5.3) records a named `kind`, position, render scale and (Items) holding port for every live Item/Weapon object, but none of those additional fields have been mapped in memory yet.
- **Stage hazard tracking covers exactly one hazard.** `StageHazardUpdate` (§5.4) currently only tracks Whispy Woods' wind on Dream Land.
- **Smash Remix items excluded from `RemixSettings` (§5.8).** `RemixSettings` captures the values of the five saved `Toggles.asm` lists (531 on 2.0.1) (`block_head_table[0..4]`, which already includes `Load Profile (Music)` at §8.8 index `70` and `Load Profile (Stage)` at index `372` on 2.0.1), the 19 VS character-select debug menu per-port overrides, and 22 scalar mode/match globals, but deliberately omits: custom **Player Tags** text strings (`head_player_tags`, 20 `Menu.type.INPUT` entries in `block_head_table[5]`, captured only if `SaveData` holds them), the **2 unsaved `Menu.type.INT` entries outside `block_head_table[0..4]`** (`Load Profile:` in `head_super_menu`, whose resulting toggle values are already captured in `kind 0`, and `View Gallery` in `head_other_screens_`), the **1 non-VS character-select debug menu item** (`Practice_1P`, 1P-only), and **Tag Team / 12-Character Battle per-port character roster queues** (`TagTeam.character_queues` and `TwelveCharBattle` — `kind 2` captures the mode flags and `tagTeamStocks`, and `MatchSettings` captures each port's starting character, not the queued replacement fighters).
- **No aggregate damage-dealt/taken breakdown or incoming-damage-this-hit field**, even though the emulator exposes them.
- **`MatchEnd.endReason` cannot currently distinguish time-out from stock-out, or either from a "no contest"/Salty Runback-triggered end** — all three collapse to `1` ("normal end"). Salty Runback (a button combination — Remix toggle `Salty Runback`, §8.8 index 16 — on the results screen that restarts the match without leaving screen `0x16`) is at least correctly recognized as its own match boundary (a runback match has no `sceneSeed`, §5.1). **Known gap**: two runbacks triggered back-to-back, with no non-runback match end between them, may not be recorded as separate matches.
- **Character-specific action states (`>= 0x0DC`) are only documented for the original 12 characters** (§8.3.1). This is a gap in this document, not in the format: the values are recorded for every character, but Remix-added characters (Bowser, Marth, Sonic, Ganondorf, Wolf, Mewtwo, Dr. Mario/Luigi, Dark Samus, and so on) don't have a named table here yet, so a reader should show a generic label (e.g. `Special 0x0DC`).
- **Remix-specific stage IDs (`0x29`+) are not enumerated** in §8.2. This is a gap in this document, not in the format: the stage ID is recorded for every match.
- **ROM identity is checked by MD5 only.** RMG-K records only ROMs whose MD5 matches one of the six recognized builds (§5), so an unrecognized ROM, or one modified on disk, is never recorded under a `smash64` header. The changes RMG-K itself makes to a recognized ROM as it boots are listed in `RomPatch` events (§4.7); matches using a custom game option pack, whose patches could move the memory the recorder reads, are not recorded. A different tool writing this format needs its own check; the format itself carries only `goodName`, not the MD5.
- **No live reading.** The file is written only at match end, so nothing can read a match in progress (spectating, stream overlays), and a crash leaves no file. `.slp` supports live reading (§2.2). Adding it would mean writing events as they happen with the header's length fields left at `0` until the end; dropping compression, or flushing the deflate stream periodically so a reader can decompress what is already written; and adding an end-of-frame marker event. A crash would then leave a truncated file, so readers would need rules for handling one.
- **Seed capture can be missed.** `sceneSeed` (§5.1) needs the recorder to observe the switch to the battle screen. Matches that begin without one (such as a Salty Runback) carry `sceneSeedValid == 0`. `rngSeed` is route-dependent and not a substitute. `.slp` avoids this by recording the seed at the start of every frame.
- **No attacker attribution.** `StateFrame` (§5.2) does not record who last hit a fighter or with which move, so damage and KOs can't be credited to an attacker. `.slp` records both (Last Hit By, Last Hitting Attack ID).
- **No stable player identity.** `playerNames` (§4.1) holds a display name only (UTF-8, §7), with no persistent ID like Slippi's connect code.
- **Input is the game's raw controller read, not the physical device, and CPU AI input is not recorded.** From `familyVersion` 6, `InputFrame` (§4.2) holds raw `gSYControllerDevices[port]` on every frame; the game's processed fighter input is derived from it (§4.2), and `.slp`-style separate physical-button/trigger values are not captured. On Smash Remix the recorded pad is already delayed by `InputDelay` and rewritten by `DpadControl` and Single Button Mode (§4.2), and the `DpadFunctions` macro mapping is not visible in it. CPU ports record their pad (normally neutral), not the AI's output, so a CPU fighter's inputs can only be recovered by re-simulating (§5.1). In `familyVersion` 5 and earlier, ongoing frames (`frame >= 1`) carry the processed buttons and stick position instead.
- **Netplay lag and unconfirmed rollback tail.** In delay-based netplay each frame reflects the final canonical state, not local lag. In GekkoNet rollback netplay, the recorder checkpoints its state and append-only event buffer on every frame (both visible and hidden re-simulation frames), rewinding and re-recording on rollback loads and holding speculatively finished matches in memory until GekkoNet confirms their frame; however, on an abrupt emulation stop or rollback session reset, up to ~10 unconfirmed trailing frames (GekkoNet's maximum prediction window) and any speculatively finished match not yet confirmed may still be flushed to disk, and if a rollback load misses its checkpoint the in-progress match is discarded (dropped entirely rather than writing duplicate or truncated frames).
- **Unbounded in-memory buffer while paused.** Because all events are buffered in memory until match end and each paused frame emits four `PauseFrame` events (60 bytes/frame at 60 fps, roughly 13 MB/hour), leaving a match paused indefinitely grows the replay buffer without bound.
- **Port swaps are not recorded.** `playerNames` holds the names from the start of the match (§4.1), so analysis by player is unreliable for a match where players swapped ports or someone joined partway.
- **A match is recorded from its start or not at all.** Loading a savestate during a match drops the recording without writing a file, and the match the state is in the middle of isn't recorded either. The same goes for the match a late joiner enters in a rollback room: it starts, for them, from a state part-way through. Recording resumes with the next match. Files from RMG-K builds before this rule can hold frames from both sides of a load, or start part-way through a match.
- **Global frame counter drift on re-simulation.** Smash Remix's King of the Hill (and any mode that reads the global frame counter `0x8003CB30`) can drift during re-simulation because the loading or countdown length can differ by one frame from the original run. This does not affect the recorded replay data itself, only exact re-simulation.
- **Classic vs Modern Sonic is not recorded.** Smash Remix's `Sonic.classic_table` (`0x80563BC0` on 2.0.1, `0x80559F90` on 2.0.0, `0x80529190` on 1.5.2) is not captured. Classic and Modern Sonic have different physics (maximum air speed `39.0` vs `37.5`), so Classic Sonic matches do not re-simulate exactly and a reader cannot tell which Sonic was played.
- **12-Character Battle state is not recorded.** Smash Remix's runtime-only `TwelveCharBattle.config` state is not captured. Re-simulation of 12-Character Battle matches diverges at frame 0, and the rosters, game number, and remaining stocks per character are not available to readers.
- **Salty Runback rematches have no `sceneSeed`.** Because the recorder does not detect the `0x16`→`0x16` reload on a Salty Runback, runback rematches carry `sceneSeedValid == 0` and cannot be re-simulated; their recorded data is complete.
- **Smashketball spawn sides are not recorded.** Smash Remix's Smashketball spawn-side table is not captured, though it follows deterministically from the teams.
