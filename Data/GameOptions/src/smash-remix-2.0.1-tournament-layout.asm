// Smash Remix 2.0.1: "Tournament stage layout" game option
//
// Remix's Stage Select Layout setting (Remix settings > Stage Settings)
// starts on TOURNAMENT instead of NORMAL, as in Remix's own Tournament
// profile. The stage select then shows Remix's tournament table
// (Stages.stage_table_tournament: main stages, more legal stages and Dream
// Land clones, 3 pages, R/Z switch pages), hovering a stage sets its hazard
// mode from Stages.tournament_hazard_mode_table, and Random only picks
// stages that are on in the random stage list and in the Tournament
// profile's. Nothing about the layout itself changes: this is the layout
// Remix players get from its Tournament profile.
//
// This is a default, not a lock: players can switch the layout back in
// Remix's settings during the session. The tournament-profile option leaves
// this toggle alone because the stage options own the Stage Settings
// toggles; the Remix Tournament preset turns both on.
//
// Netplay usually boots with empty save data, and Remix then starts every
// toggle at its assembled value (edit 1). A host-picked starting save that
// holds Remix settings would load its own layout over it at boot, so the
// option also carries the Stage Settings guard
// (smash-remix-2.0.1-stage-save-guard.asm, as vanilla-sss does): the save's
// Stage Settings block isn't loaded, and the layout, hazard mode and random
// stage list keep their ROM values. The save's other settings still load.
//
// It conflicts with vanilla-sss and stage-list: both own the stage select,
// stage-list writes the same toggle word, and vanilla-sss carries the same
// guard.
//
// This file and the guard are the source of the "tournament-layout" patches
// in ../smash-remix-2.0.1.json. To check or regenerate them, assemble both
// over a copy of the ROM with the bass v14 that ships with Remix
// (smashremixprivate/assembler/bass.exe), without -create:
//
//   copy Smash_Remix_2.0.1.z64 patched.z64
//   bass.exe -o patched.z64 smash-remix-2.0.1-tournament-layout.asm
//   bass.exe -o patched.z64 smash-remix-2.0.1-stage-save-guard.asm
//
// then diff patched.z64 against the original.
//
// ROM: Smash_Remix_2.0.1.z64, MD5 2B2D6B295106C54216B7FC7A2F14346E.
//
// Remix's code and data are copied from ROM 0x02C00000 to RAM 0x80400000 at
// boot, so rom = ram - 0x7D800000. Addresses are from the bass symbol log of
// a v2.0.1 rebuild.

arch n64.cpu
endian msb

// Seeks to a Remix RAM address.
macro seek(variable ram) {
    origin ram - 0x80400000 + 0x02C00000
    base ram
}

// Toggles.entry_sss_layout (src/Toggles.asm ~2552, "Stage Select Layout") is
// a Menu.entry; its current value is the word at +0x04. Values: 0 NORMAL,
// 1 TOURNAMENT (the Tournament profile's default). Stages.asm reads it
// wherever the stage select draws, moves, picks or randomizes.
constant entry_sss_layout(0x80466ED0)
constant SSS_TOURNAMENT(1)

// ---------------------------------------------------------------------------
// 1. The toggle's assembled value (what a boot without Stage Settings from a
// save keeps)
seek(entry_sss_layout + 4)
    dw SSS_TOURNAMENT                       // was: 0 (NORMAL)
