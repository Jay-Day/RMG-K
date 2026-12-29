// Smash Remix 2.0.1: the source of two game fixes (../GameFixes.hpp)
//
//   CoreGameFixRemixCargoStale   part 1
//   CoreGameFixRemixJapanese     part 2
//
// Oversights in Remix 2.0.1 that are planned to be fixed in 2.0.2. The
// patches in ../GameFixesSmashRemix.inc come from this file: gen.py assembles
// it with the bass v14 that ships with Remix and writes them. Once a fix is
// released its patches never change (see GameFixes.hpp).
//
// ROM: Smash Remix 2.0.1, MD5 2B2D6B295106C54216B7FC7A2F14346E. Remix's code
// is copied from ROM 0x02C00000 to RAM 0x80400000 at boot, so there
// rom = ram - 0x7D800000. "was" is the instruction each edit replaces.
// The Japanese values are from the Japanese release's ROM and ssb-decomp-re.

arch n64.cpu
endian msb

constant r0(0)
constant at(1)
constant a0(4)
constant a2(6)
constant t0(8)
constant t1(9)
constant t2(10)
constant t4(12)
constant t6(14)
constant t7(15)
constant t8(24)
constant f8(8)
constant f10(10)
constant s0(16)
constant s1(17)
constant v1(3)
constant ra(31)

// Seeks to a Remix RAM address.
macro seek(variable ram) {
    origin ram - 0x80400000 + 0x02C00000
    base ram
}

// Seeks to an address in the game's own code.
macro seek_game(variable rom, variable ram) {
    origin rom
    base ram
}

constant ID_JNESS(0x25)
constant ID_JLINK(0x27)
constant ID_JPIKA(0x32)

// ===========================================================================
// 1. CoreGameFixRemixCargoStale: DK's cargo pick-up damage goes stale
//
// ftCommonCaptureShoulderedSetStatus: Remix's Marina hook replays the
// original "lw a2, 0x288(s1)" (the attack id the staling lookup takes) as
// lwc1, so the id was whatever a2 held and the hit almost never went stale.
// The line is shared, so Marina's cargo pick-up goes stale too.
seek_game(0x000C9004, 0x8014E5C4)
    lw      a2, 0x0288(s1)                  // was: lwc1 f6, 0x0288(s1)

// ===========================================================================
// 2. CoreGameFixRemixJapanese: the Japanese characters and rules
fix_japanese:

// Shield Stun: Japanese. 1.75 * damage + 4, not + 3
// (Japan.japanese_shieldstun_)
seek(0x804E7CFC)
    lui     at, 0x4080                      // was: lui at, 0x4040

// J Fox's rapid jab: the first hit of each loop (two hitboxes) plays the
// medium hit sound, as hits 2 to 5 do (src/JFox/Moveset/NEUTRAL_INF.bin, the
// hitboxes' last word)
seek(0x8054BEC4)
    dw      0x00220500                      // was: 0x00020500
seek(0x8054BED8)
    dw      0x00220500                      // was: 0x00020500

// J Link's down smash (sword tip hitbox at z 240, not 260) and up air (sword
// hitbox size 360, not 300). Remix has no J version of either, but it does
// carry copies of his neutral, forward and back air that are byte for byte
// the original scripts. Those three moves go back to the originals (offsets
// in Link's moveset file) and the new scripts take the copies' place.
// Character.JLINK_param_array: {animation, moveset, flags}
seek(0x804AE378)
    dw      jlink_dsmash                    // was: 0x00001898
seek(0x804AE384)
    dw      0x00001984                      // was: 0x8054BAA4, JLink.NAIR
seek(0x804AE390)
    dw      0x00001A1C                      // was: 0x8054BA08, JLink.FAIR
seek(0x804AE39C)
    dw      0x00001AB8                      // was: 0x8054B880, JLink.BAIR
seek(0x804AE3A8)
    dw      jlink_uair                      // was: 0x00001B6C

seek(0x8054B880)                            // JLink.BAIR, 0xB4 bytes
jlink_uair:
    dw      0x08000004, 0xCC000000, 0x08000005, 0x58000014
    dw      0x98587C00, 0x00000000, 0x00B4005A, 0x005A005A
    dw      0x0C016213, 0x01680000, 0x00000064, 0x11864003, 0x004A0280 // size 0x168 = 360 (US 0x12C)
    dw      0x0C814213, 0x00C80000, 0x00000000, 0x11864003, 0x004A0280
    dw      0x4C000102, 0x0400002C, 0x18000000, 0x04000002
    dw      0xCC03FFFF, 0x04000008, 0x58000000, 0x00000000

seek(0x8054BA08)                            // JLink.FAIR and NAIR, 0x134 bytes
jlink_dsmash:
    dw      0xBC000003, 0x08000006, 0xBC000004, 0x08000008
    dw      0xCC000000, 0x08000009
    dw      0x98587C00, 0x00000000, 0x00B4005A, 0x005A005A
    dw      0x98003C00, 0x00000000, 0x00960000, 0x00000000
    dw      0x50000000, 0x4C000102
    dw      0x0C016213, 0x00DC0000, 0x000000F0, 0x0A064003, 0x004A1180 // z 0xF0 = 240 (US 0x104)
    dw      0x0C814213, 0x00960000, 0x00000000, 0x12C64003, 0x004A1180
    dw      0x04000005, 0x18000000, 0x04000002, 0xCC03FFFF
    dw      0x08000014, 0xCC000000, 0x08000015
    dw      0x98004000, 0x00000000, 0xFF6A0000, 0x00000000
    dw      0x98587C00, 0x00000000, 0x00B4005A, 0x005A005A
    dw      0x4C000102
    dw      0x0C016213, 0x00DC0000, 0x000000F0, 0x0A064003, 0x004A1180 // z 0xF0 = 240 (US 0x104)
    dw      0x0C814213, 0x00960000, 0x00000000, 0x12C64003, 0x004A1180
    dw      0x04000003, 0x18000000, 0x04000002, 0xCC03FFFF
    dw      0x0800002A, 0xBC000003, 0x00000000

// J Link's Spin Attack hit sound: wpLinkSpinAttackMakeWeapon, the new weapon
// in s0 and Link in s1
seek_game(0x000E75C4, 0x8016CB84)
    jal     jlink_spin_sound                // was: lui at, 0x4220
    lui     at, 0x4220                      // was: mtc1 at, f10

// J Ness's landing lag after PK Thunder 2 bounces off a wall or ceiling:
// ftNessSpecialAirHiJibakuBoundProcUpdate
seek_game(0x000CFAC8, 0x80155088)
    jal     jness_bounce_landing            // was: lwc1 f8, 0xC604(at); delay slot kept

// J Ness's PSI Magnet box: the end of Lucas.dsp_absorption_position_fix_
seek(0x8054B804)
    j       jness_magnet                    // was: j 0x80155740; delay slot (nop) kept

// J Pikachu's Thunder Jolt when it's reflected, in the air and on the ground:
// wpPikachuThunderJoltAirProcReflector, wpPikachuThunderJoltGroundProcReflector
seek_game(0x000E3FFC, 0x801695BC)
    jal     jolt_lifetime                   // was: addiu t7, r0, 100; delay slot kept
seek_game(0x000E4DF4, 0x8016A3B4)
    jal     jolt_lifetime                   // was: addiu t7, r0, 100; delay slot kept

// Two grounded attacks that clank rebound for 1.75 * damage + 4 frames, not
// 1.62 * damage + 4, with Shield Stun: Japanese: ftMainSetHitRebound
seek_game(0x0005E0B4, 0x800E28B4)
    j       clank_rebound                   // was: lui at, 0x8013
    lui     at, 0x8013                      // was: lwc1 f8, 0xFE34(at)

// A reflected item's damage goes up by 1.5, not 1.8, when a Japanese
// character reflects it, as Remix's Japan.reflect_ does for projectiles:
// itProcessProcHitCollisions, the item in v1
seek_game(0x000EBD58, 0x80171318)
    jal     item_reflect                    // was: lwc1 f8, 0xCC60(at); delay slot kept

// The code these call sits in functions that nothing in Remix 2.0.1 calls or
// points to, and always in the overlay of the code that calls it. An offline
// save state holds the game's code as it was in RAM, with or without this fix,
// and each match then loads its overlays from the ROM: with a hook in one and
// its code in the other, a state from before the fix would crash.

// func_ovl3_8016830C, 0x11C bytes
seek_game(0x000E2D4C, 0x8016830C)

jlink_spin_sound:
    mtc1    at, f10                         // the instruction the call replaced
    lw      t1, 0x0008(s1)                  // t1 = character id
    addiu   t2, r0, ID_JLINK
    bne     t1, t2, jlink_spin_sound_end
    nop
    lhu     t2, 0x0146(s0)                  // the large kick: 0x1F, or 0x8E if Remix made it the
    addiu   t2, t2, 0x0001                  // Japanese sound. The medium one comes next in both:
    sh      t2, 0x0146(s0)                  // 0x20 or 0x8F
jlink_spin_sound_end:
    jr      ra
    nop

jness_bounce_landing:
    lwc1    f8, 0xC604(at)                  // the instruction the call replaced: 0.17
    lw      t7, 0x0084(a0)                  // t7 = player struct
    lw      t7, 0x0008(t7)                  // t7 = character id
    addiu   t8, r0, ID_JNESS
    bne     t7, t8, jness_bounce_landing_end
    lui     at, 0x3E75
    ori     at, at, 0xC28F                  // 0.24
    mtc1    at, f8
jness_bounce_landing_end:
    jr      ra
    nop

jolt_lifetime:                              // a0 = the jolt
    lw      t7, 0x0078(a0)                  // the character that fired it: Remix keeps the id here
    addiu   t8, r0, ID_JPIKA
    beq     t7, t8, jolt_lifetime_end
    addiu   t7, r0, 120
    addiu   t7, r0, 100
jolt_lifetime_end:
    jr      ra
    nop

item_reflect:
    lwc1    f8, 0xCC60(at)                  // the instruction the call replaced: 1.8
    lw      t0, 0x0288(v1)                  // reflect_gobj: who reflected it. Not the item's
                                            // owner: bumpers and shells have cleared it by now
    lw      t0, 0x0084(t0)                  // t0 = player struct
    lw      t0, 0x0008(t0)                  // t0 = character id
    lui     at, 0x804A
    addu    at, at, t0
    lbu     at, 0xC890(at)                  // Character.sound_type.table
    addiu   t0, r0, 0x0001                  // Character.sound_type.J
    bne     at, t0, item_reflect_end
    lui     at, 0x3FC0                      // 1.5
    mtc1    at, f8
item_reflect_end:
    jr      ra
    nop

if pc() > 0x80168428 {
    error "the code doesn't fit"
}

// mpCollisionCheckProjectCeil, 0x474 bytes
seek_game(0x00074FBC, 0x800F97BC)

clank_rebound:
    lwc1    f8, 0xFE34(at)                  // the instruction the jump replaced: 1.62
    lui     t6, 0x800A                      // as Remix's other Japanese rules
    lw      t6, 0x50E8(t6)                  // (Toggles.single_player_guard),
    lbu     t6, 0x0000(t6)                  // not in 1P and bonus games
    addiu   t7, r0, 0x0002
    beq     t6, t7, clank_rebound_end
    addiu   t7, r0, 0x0005
    beq     t6, t7, clank_rebound_end
    lui     t6, 0x8046
    lw      t6, 0x2530(t6)                  // Toggles.entry_shieldstun's value
    addiu   t7, r0, 0x0001                  // SHIELDSTUN_JAPANESE
    bne     t6, t7, clank_rebound_end
    lui     at, 0x3FE0                      // 1.75
    mtc1    at, f8
clank_rebound_end:
    j       0x800E28BC
    nop

if pc() > 0x800F9C30 {
    error "the code doesn't fit"
}

// KingOfTheHill.get_surface_center_coords_, 0x150 bytes: loaded once, at boot,
// as the hook in Lucas.dsp_absorption_position_fix_ is
seek(0x80502B60)

jness_magnet:                               // t4 = character id, v1 = player struct
    addiu   t7, r0, ID_JNESS
    bne     t4, t7, jness_magnet_end
    lui     t7, jness_magnet_box >> 16
    ori     t7, t7, jness_magnet_box & 0xFFFF
    sw      t7, 0x0850(v1)
jness_magnet_end:
    j       0x80155740
    nop

jness_magnet_box:                           // the US one is 430 in size
    dw      0x00000001, 0x00000000
    dw      0x43960000, 0x43430000, 0x00000000  // at 300, 195, 0
    dw      0x43C80000, 0x43C80000, 0x43C80000  // size 400, 400, 400
    dw      0x00000000

if pc() > 0x80502CB0 {
    error "the code doesn't fit"
}
