// Smash Remix 2.0.1: "Audio enhancements" game option (id audio-enhancements)
//
// 1. The game's synthesizer plays up to 32 sounds at once instead of 16, so
//    fewer of the music's notes and the sound effects are cut off or left out
//    (patches 1-4).
// 2. Notes that are dying away follow the music's volume, so fades and pauses
//    reach them too (patches 5-8).
//
// 32 sounds
// ---------
// Remix's music and effects want more than 16 voices in a busy match. The
// audio heap has room for 16 more voices, but not for their sample buffers
// (4 of 1 KB each, 64 KB in all), and Remix has no other RAM that's free. So
// those go past the end of the N64's 8 MB, in RAM the emulator adds for
// matches with this option (the option's "extraRam", 0x11000):
//
//   0x80800000-0x8080FFFF  sample buffers of voices 17-32
//   0x80810000-0x80810FFF  DMA messages (patch 4)
//
// Everything else the new voices need comes from the audio heap, which is
// rebuilt once at boot with Remix's effect settings and not added to later:
// of its 352,256 bytes, 23,008 are free on the unpatched game and 10,304 with
// this option.
//
// Fades and pauses
// ----------------
// A note's level moves in ramps: each has a target and a time to get there.
// When the music's volume changes, the game gives every note's current ramp a
// new target, the old one at the new volume. A note that dies away has 0 as
// its target, and that's 0 at any volume: it goes on as loud as it was. So a
// held one stays loud when the game is paused, and one that starts during the
// pause stays quiet after it.
//
// The fix also scales the level each note has at that moment, by how much the
// volume changed. The synthesizer squares volumes, so by (new / old) ^ 2. A
// new ramp starts from there.
//
// The game's sound effects and the songs' own volume changes work as before.
//
// The option works with or without the other ones; it touches no byte that any of
// them writes. It uses no save data.
//
// This file is the source of the "audio-enhancements" patches. To check or regenerate
// them, assemble it over a copy of the ROM with the bass v14 that ships with
// Remix (smashremixprivate/assembler/bass.exe), without -create:
//
//   copy Smash_Remix_2.0.1.z64 patched.z64
//   bass.exe -o patched.z64 smash-remix-2.0.1-audio-enhancements.asm
//
// then diff patched.z64 against the original.
//
// ROM: Smash_Remix_2.0.1.z64, MD5 2B2D6B295106C54216B7FC7A2F14346E.
//
// Where the edits land
// --------------------
// The original game's main code and data: ROM 0x1000 up, loaded to RAM
// 0x80000400 at boot, so rom = ram - 0x7FFFF400. That's inside the CIC
// checksum range (0x1000-0x101000), so the ROM header's CRCs change too (patch
// 9). Names from ssb-decomp-re. None of it is code Remix hooks.

arch n64.cpu
endian msb

constant r0(0)
constant v0(2)
constant v1(3)
constant a0(4)
constant t0(8)
constant t1(9)
constant t2(10)
constant t3(11)
constant t4(12)
constant t5(13)
constant t6(14)
constant s1(17)
constant s4(20)
constant sp(29)
constant fp(30)
constant ra(31)
constant f4(4)
constant f6(6)
constant f8(8)

// Seeks to a RAM address in the main code and data.
macro seek(variable ram) {
    origin ram - 0x80000400 + 0x1000
    base ram
}

// alHeapDBAlloc, the audio heap's allocator.
constant alHeapDBAlloc(0x8001E5F4)

// n_alSynSetVol(voice, volume, time): queues a new target for a voice.
constant n_alSynSetVol(0x8002FF60)

// ---------------------------------------------------------------------------
// 1. dSYAudioPublicSettings: the synthesizer's sizes
//
// Physical voices and the music player's voices go to 32; parameter updates
// and the music player's events are the queues those draw from, and grow with
// them. All of them are read as unsigned bytes.
seek(0x8003CB46)
    db      32                              // was: 16; physical voices
    db      24                              // unchanged; virtual voices
    db      255                             // was: 128; parameter updates
    db      128                             // was: 64; events
    db      24                              // unchanged; sounds
    db      32                              // was: 24; music player 0's voices

// ---------------------------------------------------------------------------
// 2. syAudioDmaNew (0x8001EAC8): the voice's sample buffers
//
// The synthesizer calls it for each voice it makes; it takes 4 buffers of
// 1 KB from the heap (s1 = 0-3, which one). Take them from patch 3 instead.
seek(0x8001EB40)
    jal     voice_buffer                    // was: jal 0x8001E5F4, alHeapDBAlloc (0x0C00797D)

// ---------------------------------------------------------------------------
// 3. The new buffer routine, over a routine nothing calls (0x8002106C)
//
// Voices 0-15 get theirs from the heap as before, voices 16-31 from RAM past
// 8 MB, 4 KB each. Which voice it is: the voices the synthesizer has made so
// far, n_syn->auxBus->sourceCount (counted up once the voice is made). The
// same boot makes them twice, and both times they land in the same place.
// Takes alHeapDBAlloc's arguments, returns the buffer, changes t0 and v0.
seek(0x8002106C)
voice_buffer:
    lui     t0, 0x8004                      // was: addiu sp, sp, -0x18 (0x27BDFFE8)
    lw      t0, 0xD314(t0)                  // n_syn (0x8003D314)
    lw      t0, 0x0040(t0)                  // auxBus
    lw      t0, 0x0014(t0)                  // sourceCount: this voice
    addiu   t0, t0, -16                     // the new voice it is
    bltz    t0, _heap                       // one of the first 16: from the heap
    sll     t0, t0, 2                       // 4 buffers per voice
    addu    t0, t0, s1                      // + this buffer
    sll     t0, t0, 10                      // 1 KB each
    lui     v0, 0x8080                      // from the end of the 8 MB
    jr      ra
    addu    v0, v0, t0
    _heap:
    j       alHeapDBAlloc
    nop

// ---------------------------------------------------------------------------
// 4. syAudioDma (0x8001E99C): the DMA messages
//
// Each sample load in a frame takes the next of 50 DMA messages (0x18 bytes
// each, from 0x8009D410; the count starts over every frame), without checking
// that there's one left. Twice the voices can load twice as much, so keep them
// past the new buffers, with room for 170.
seek(0x8001EA4C)
    lui     t5, 0x8081                      // was: lui t5, 0x800A (0x3C0D800A)
    addiu   t5, t5, 0x0000                  // was: addiu t5, t5, 0xD410 (0x25ADD410)

// ---------------------------------------------------------------------------
// 5. __n_CSPVoiceHandler, the music's volume change (0x8002C12C)
//
// On AL_SEQP_VOL_EVT, the music player (fp) takes its new volume and calls
// n_alSynSetVol for each of its notes. Keep the volume it had.
seek(0x8002C12C)
    jal     keep_volume                     // was: lw s1, 0x006C(fp) (0x8FD1006C)

// 6. The same, for each note
seek(0x8002C168)
    jal     set_volume                      // was: jal 0x8002FF60, n_alSynSetVol (0x0C00BFD8)

// ---------------------------------------------------------------------------
// 7. n_alEnvmixerPull, a voice's new target (0x8002A6C4)
//
// On AL_FILTER_SET_VOLUME, the synthesizer works out the voice's level at that
// moment (em_cvolL, em_cvolR), then starts a ramp to the target from there.
// Scale the level in between.
seek(0x8002A6C4)
    jal     scale_level                     // was: sw r0, 0x0070(s4) (0xAE800070)

// ---------------------------------------------------------------------------
// 8. The new routines, over a routine nothing calls (0x80021958, 55 words)
seek(0x80021958)

// The old volume goes in the half of the event's volume word that isn't used.
// Changes t6.
keep_volume:
    lh      t6, 0x003A(fp)                  // the music's volume so far
    lw      s1, 0x006C(fp)                  // original line: the first note
    jr      ra
    sh      t6, 0x0046(fp)                  // nextEvent.msg, after spvol.vol

// n_alSynSetVol, then the old and the new volume go with what it queued. It
// queues nothing for a voice that another sound took, or when the queue is full.
// Takes n_alSynSetVol's arguments.
set_volume:
    addiu   sp, sp, -0x0020
    lw      t0, 0x0008(a0)                  // pvoice
    sw      ra, 0x0014(sp)
    beqz    t0, _set_end                    // another sound has the voice
    sw      t0, 0x0018(sp)
    lw      t1, 0x0080(t0)                  // em_ctrlTail: the last one queued
    jal     n_alSynSetVol
    sw      t1, 0x001C(sp)
    lw      t0, 0x0018(sp)
    lw      t1, 0x001C(sp)
    lw      t2, 0x0080(t0)                  // what it queued
    beq     t2, t1, _set_end                // nothing
    lh      t3, 0x0046(fp)                  // the old volume (keep_volume)
    lh      t4, 0x003A(fp)                  // the new one
    sh      t3, 0x000C(t2)                  // data's upper half: 0 for any other volume
    sw      t4, 0x0014(t2)                  // stillmoredata, not used for a volume
    _set_end:
    lw      ra, 0x0014(sp)
    jr      ra
    addiu   sp, sp, 0x0020

// s4: the voice, v1: what was queued, v0: its data. Returns the data without
// the old volume; changes t0-t3, f4, f6 and f8.
scale_level:
    sra     t0, v0, 16                      // the old volume
    blez    t0, _scale_end                  // not from set_volume, or it was 0
    sw      r0, 0x0070(s4)                  // original line: em_delta = 0
    lw      t1, 0x0014(v1)                  // the new volume
    mtc1    t0, f6
    mtc1    t1, f4
    lh      t2, 0x005C(s4)                  // em_cvolL
    lh      t3, 0x005E(s4)                  // em_cvolR
    cvt.s.w f6, f6
    cvt.s.w f4, f4
    div.s   f4, f4, f6                      // new / old
    mtc1    t2, f6
    mtc1    t3, f8
    cvt.s.w f6, f6
    mul.s   f4, f4, f4                      // squared
    cvt.s.w f8, f8
    mul.s   f6, f6, f4
    mul.s   f8, f8, f4
    round.w.s f6, f6
    round.w.s f8, f8
    andi    v0, v0, 0xFFFF                  // the target alone
    mfc1    t2, f6
    mfc1    t3, f8
    sh      t2, 0x005C(s4)
    sh      t3, 0x005E(s4)
    _scale_end:
    jr      ra
    nop

// ---------------------------------------------------------------------------
// 9. The ROM header's CRCs (0x10-0x17)
//
// The boot code (CIC-6103) checks ROM 0x1000-0x101000 against them and stops
// the game on a mismatch. Any change above needs new ones.
origin 0x10
    dw      0x628CEDD3, 0x42CB476B          // was: 0x34EE4749, 0x1833C64C
