// Smash Remix 2.0.1: "32 audio voices" game option (id voices-32)
//
// The game's synthesizer plays up to 32 sounds at once instead of 16, so
// fewer of the music's notes and the sound effects are cut off or left out.
//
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
// Works with or without the other options; it touches no byte that any of
// them writes. It uses no save data.
//
// This file is the source of the "voices-32" patches. To check or regenerate
// them, assemble it over a copy of the ROM with the bass v14 that ships with
// Remix (smashremixprivate/assembler/bass.exe), without -create:
//
//   copy Smash_Remix_2.0.1.z64 patched.z64
//   bass.exe -o patched.z64 smash-remix-2.0.1-voices-32.asm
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
// 5). Names from ssb-decomp-re. None of it is code Remix hooks.

arch n64.cpu
endian msb

constant r0(0)
constant v0(2)
constant t0(8)
constant t5(13)
constant s1(17)
constant ra(31)

// Seeks to a RAM address in the main code and data.
macro seek(variable ram) {
    origin ram - 0x80000400 + 0x1000
    base ram
}

// alHeapDBAlloc, the audio heap's allocator.
constant alHeapDBAlloc(0x8001E5F4)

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
// 5. The ROM header's CRCs (0x10-0x17)
//
// The boot code (CIC-6103) checks ROM 0x1000-0x101000 against them and stops
// the game on a mismatch. Any change above needs new ones.
origin 0x10
    dw      0x27F73FC5, 0x17A200DE          // was: 0x34EE4749, 0x1833C64C
