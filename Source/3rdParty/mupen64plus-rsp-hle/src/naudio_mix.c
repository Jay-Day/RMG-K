/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - naudio_mix.c                                    *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/* RMG-K: Music and Reverb volumes for Super Smash Bros. (US, JP) and Smash
 * Remix, on this PC only. The game's audio list runs exactly as always; what
 * comes out with the volumes applied is mixed besides, in memory of this
 * plugin's own, and the audio plugin asks for that mix when the game plays one
 * of its buffers. RDRAM is only read, so players with different volumes stay in
 * sync.
 *
 * What a voice adds to the dry and wet buses is the difference its ENVMIXER
 * makes to them, or, where that leaves a bus at either end, what it makes on
 * silent buses of its own. It is music if its ADPCM codebook is one of the
 * sequence player's bank. Once all voices are there, the buses are the sounds
 * and the music, and everything but the sounds is scaled. The commands after
 * the voices (reverb, wet return, interleave) run again on a second DMEM. What
 * they save in RDRAM is the reverb's delay line, whose second copy is the delay
 * window below, and then the output.
 *
 * So all a subframe's mix depends on, besides what came before it, is kept as
 * it runs: its input. The subframe is mixed from it when the task saves its
 * output.
 *
 * The mix is only there while it is needed, and has to come and go unheard. The
 * window starts out as a copy of the game's delay line, which until then is the
 * same, so what still echoes goes on. Once the volumes are the game's again, the
 * mix stays until what it did to the window has faded away.
 *
 * The window is emptied whenever a subframe doesn't go on where the last one
 * ended, or the game's own delay line isn't as that one left it: after the game
 * clears or moves its audio heap, or another state is loaded.
 *
 * An output is kept with the bytes the game saved, and only stands in for RDRAM
 * while it still has those bytes.
 *
 * With a music reverb of the audio plugin's own, the music's part of the wet
 * buses, the music send, isn't left there. It is kept with the output it
 * belongs to, for the audio plugin to run through that reverb as it plays them:
 * each output is played once, whatever a rollback runs again. The music goes
 * over gradually: that reverb has to build up while the game's fades away.
 *
 * A rollback takes the game's reverb back in time, so each rollback state gets
 * a copy of this mix's state, kept here. Outputs aren't copied: they are
 * numbered, and those before the number a rollback goes back to are still as
 * they were. Each output also has a hash of all inputs up to it. A rollback
 * often runs the same again, so the copy isn't loaded right away: as long as
 * each subframe's input comes out as it was, the outputs there are stay, and if
 * it's so to the end, so does the rest. At the first that differs, the copy is
 * loaded and the inputs since then are mixed. */

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef __SSE2__
#include <emmintrin.h>
#endif

#include "m64p_types.h"

#include "alist.h"
#include "arithmetics.h"
#include "hle_internal.h"
#include "memory.h"
#include "naudio_mix.h"

enum { SUBFRAME = 0x170, SAMPLES = SUBFRAME / 2 }; /* of a bus */
enum {
    DMEM_MAIN      = 0x4f0,
    DMEM_DRY_LEFT  = 0x9d0,
    DMEM_DRY_RIGHT = 0xb40,
    DMEM_WET_LEFT  = 0xcb0,
    DMEM_WET_RIGHT = 0xe20
};
enum { DRY_LEFT, DRY_RIGHT, WET_LEFT, WET_RIGHT, BUSES }; /* as in DMEM */

enum {
    ADPCM = 1, CLEARBUFF, ENVMIXER, LOADBUFF, RESAMPLE, SAVEBUFF,
    DMEMMOVE = 10, LOADADPCM, MIXER, INTERLEAVE
};

enum {
    GAIN_ONE      = 0x8000,
    RAM_END       = 0x900000,   /* 8 MB and the most extra RAM a game option adds */
    BOOKS_SIZE    = 0x800,      /* power of 2 */
    BOOKS_MAX     = 0x400,
    BOOKS_TASKS   = 64,
    INSTRUMENTS   = 256,
    DELAY_SIZE    = 0x20000,
    COMMANDS      = 256,
    INPUTS        = 16,         /* kept while a rollback runs the same again */
    OUTPUT_SIZE   = 2 * SUBFRAME,
    OUTPUTS       = 64,         /* those to be played, and those a rollback takes back */
    PLAYED        = 24,         /* more than the game has waiting to be played */
    PLAYED_TASKS  = 8,
    MUTE_PUSHES   = 8,          /* more than there are from a task to the end of its sound */
    LOOKUP_MAX    = 0x4000,
    VOLUMES_SIZE  = 0x100,      /* power of 2 */
    SETTLE_TASKS  = 180,        /* 3 s, longer than the game's reverb is heard */
    SEND_STEP     = GAIN_ONE / 192, /* of a subframe: 1.1 s in all */
    SNAPSHOTS     = 16,
    EXTERNAL      = 1 << 16,
    FULL_VOLUMES  = 100 << 8 | 100
};

/* what is hashed with the inputs besides */
enum { HASH_ON = 1, HASH_CLEARED };

struct gains_t
{
    int32_t music;
    int32_t reverb;
    int32_t send;               /* how far the music's wet signal has gone over to its send */
};

/* the game's delay line, as a subframe leaves it */
struct delay_t
{
    uint32_t next;              /* where the next subframe begins, 0: not known */
    uint32_t last;              /* where this one is, what the game has there */
    uint32_t size;
    uint8_t  data[SUBFRAME];
};

/* all a subframe's mix depends on, besides what came before it */
struct input_t
{
    uint64_t hash;
    uint32_t task;
    struct gains_t target;
    bool     stopping;
    bool     has_sounds;
    bool     has_delay;
    bool     delay_kept;        /* its delay line goes on from the last one */
    unsigned commands;
    uint32_t output_size;
    struct delay_t delay;       /* as it leaves it */
    uint32_t list[COMMANDS][2]; /* from the first after the voices to the output */
    int16_t  buses[BUSES][SAMPLES];
    int16_t  sounds[BUSES][SAMPLES];    /* the part of them that isn't music */
    uint8_t  game[OUTPUT_SIZE];
};

/* one interleaved subframe */
struct output_t
{
    uint32_t number;
    uint32_t task;
    uint32_t address;
    uint32_t size;              /* 0: unused */
    uint64_t hash;              /* of all inputs so far */
};

struct samples_t
{
    uint8_t  mix[OUTPUT_SIZE];
    uint8_t  game[OUTPUT_SIZE];
    uint32_t send[SAMPLES];
};

/* what a rollback takes back, with the used part of the delay window */
struct state_t
{
    bool     on;
    bool     starting;          /* nothing mixed since it's on */
    uint32_t task;              /* tasks run */
    uint32_t output_task;       /* the one of the last output */
    uint32_t next_output;       /* its number */
    uint64_t hash;              /* of all inputs so far */
    struct gains_t gains;       /* reached so far */
    uint32_t delay_base;        /* RDRAM address of the window, its used part */
    uint32_t delay_begin;
    uint32_t delay_end;
    uint32_t saved_begin;       /* the part saved to since it was copied from */
    uint32_t saved_end;         /* RDRAM, 0: it is trimmed to that */
    struct delay_t delay;
};

struct snapshot_t
{
    const void*    buffer;      /* NULL: unused */
    int            frame;
    struct state_t state;
    uint8_t*       delay;
    uint32_t       capacity;
};

/* where a rollback that runs the same again is */
struct same_t
{
    uint32_t task;
    uint32_t next_output;
    uint32_t output_task;
    uint64_t hash;
    bool     on;
};

enum phase_t { PHASE_VOICES, PHASE_BUSES, PHASE_OUTPUT };

/* set by the app, from any thread */
static atomic_uint l_players;               /* gSYAudioCSPlayers, 0: not this ROM */
static atomic_uint l_volumes = FULL_VOLUMES; /* external << 16 | music << 8 | reverb */
static atomic_bool l_drop;

static struct state_t l_state;
static struct output_t l_outputs[OUTPUTS];  /* by number */
static struct samples_t l_samples[OUTPUTS];
static uint8_t l_delay[DELAY_SIZE];         /* 0 outside the used part */

static struct snapshot_t l_snapshots[SNAPSHOTS];
static unsigned l_next_snapshot;

/* a rollback running the same again: l_state is still the last task's */
static bool l_same;
static struct same_t l_where;
static const struct snapshot_t* l_from;     /* to load if it doesn't */
static struct input_t l_inputs[INPUTS];     /* since then */
static unsigned l_kept_inputs;

/* the volumes each of the last tasks ran with, so a task a rollback runs again
 * gets the same ones */
static uint32_t l_task_volumes[VOLUMES_SIZE];
static uint32_t l_last_task;

static unsigned char* l_dram;
static unsigned l_mute_pushes;              /* left that play nothing rather than RDRAM */

static uint32_t l_books[BOOKS_SIZE];        /* hash set, 0: empty */
static uint32_t l_bank;                     /* the bank it is of, 0: none */
static uint8_t l_bank_data[0xc + INSTRUMENTS * 4];
static unsigned l_bank_tasks;

/* the task being run */
static struct hle_t l_mix;                  /* the second DMEM */
static bool l_mixing;
static bool l_stopping;
static struct gains_t l_target;

/* its current subframe */
static struct input_t* l_input;
static enum phase_t l_phase;
static bool l_music_voice;
static bool l_compare_voice;
static uint32_t l_delay_rest;               /* not yet saved in the delay line */
static int16_t l_buses[BUSES][SAMPLES];     /* before the voice */
static int16_t l_send[2][SAMPLES];
static struct gains_t l_gains;              /* at the end of the one being mixed */

/* a sound's voice as its ENVMIXER began, to run it again on buses of its own */
static struct hle_t l_voice;
static bool l_voice_init;
static bool l_has_envelope;
static int16_t l_envelope[40];

/* hashing */
static uint64_t hash(uint64_t value, const void* data, size_t size)
{
    const uint64_t K = 0x9e3779b97f4a7c15u;
    const uint8_t* bytes = data;
    uint64_t lanes[4] = { value, value ^ 1, value ^ 2, value ^ 3 }, word;

    for (; size >= 32; size -= 32, bytes += 32) {
        for (int i = 0; i < 4; ++i) {
            memcpy(&word, bytes + 8 * i, 8);
            lanes[i] = (lanes[i] ^ word) * K;
            lanes[i] ^= lanes[i] >> 29;
        }
    }
    for (; size != 0; size -= (size < 8) ? size : 8, bytes += 8) {
        word = 0;
        memcpy(&word, bytes, (size < 8) ? size : 8);
        lanes[0] = (lanes[0] ^ word) * K;
        lanes[0] ^= lanes[0] >> 29;
    }
    value = lanes[0];
    for (int i = 1; i < 4; ++i)
        value = ((value ^ lanes[i]) * K) ^ (value >> 31);
    return value;
}

static void add_hash(uint64_t marker)
{
    l_state.hash = hash(l_state.hash, &marker, sizeof(marker));
}

static void clear_window(void)
{
    memset(l_delay + l_state.delay_begin, 0, l_state.delay_end - l_state.delay_begin);
    l_state.delay_base = l_state.delay_begin = l_state.delay_end = 0;
    l_state.saved_begin = l_state.saved_end = 0;
}

static void clear_delay(void)
{
    clear_window();
    l_state.delay.next = 0;
    l_state.delay.size = 0;
}

static void clear_outputs(void)
{
    for (unsigned i = 0; i < OUTPUTS; ++i)
        l_outputs[i].size = 0;
}

static void mix_kept(void);

static void drop(void)
{
    mix_kept();
    clear_delay();
    clear_outputs();
    add_hash(HASH_CLEARED);
    /* what RDRAM has waiting to be played has the music at its full volume */
    if (l_state.on || atomic_load_explicit(&l_volumes, memory_order_relaxed) != FULL_VOLUMES)
        l_mute_pushes = MUTE_PUSHES;
}

static void clear_snapshots(void)
{
    for (unsigned i = 0; i < SNAPSHOTS; ++i)
        l_snapshots[i].buffer = NULL;
}

static void handle_drop(void)
{
    if (atomic_load_explicit(&l_drop, memory_order_relaxed) && atomic_exchange(&l_drop, false)) {
        drop();
        clear_snapshots();
    }
}

/* Something unexpected in the list: the game's own sound until the next task. */
static void give_up(void)
{
    mix_kept();
    clear_delay();
    clear_outputs();
    add_hash(HASH_CLEARED);
    l_mixing = false;
    l_compare_voice = false;
}

/* music or not */
static bool ram_address(uint32_t pointer, uint32_t size, uint32_t* address)
{
    *address = pointer & 0xffffff;
    return (pointer >> 24) == 0x80 && (pointer & 3) == 0 && *address + size <= RAM_END;
}

static unsigned book_slot(uint32_t address)
{
    unsigned slot = (address >> 3) * 0x9e3779b1u >> 21;

    while (l_books[slot] != 0 && l_books[slot] != address)
        slot = (slot + 1) & (BOOKS_SIZE - 1);
    return slot;
}

static void add_sounds(struct hle_t* hle, uint32_t pointer, unsigned* count)
{
    uint32_t instrument, sound, wave, book;
    unsigned sounds;

    if (!ram_address(pointer, 0x10, &instrument))
        return;
    sounds = *dram_u16(hle, instrument + 0xe);
    /* the bank's first instrument isn't one */
    if (sounds > 128 || instrument + 0x10 + sounds * 4 > RAM_END)
        return;

    for (unsigned i = 0; i < sounds && *count < BOOKS_MAX; ++i) {
        if (ram_address(*dram_u32(hle, instrument + 0x10 + i * 4), 0x10, &sound) &&
            ram_address(*dram_u32(hle, sound + 8), 0x14, &wave) &&
            *dram_u8(hle, wave + 8) == 0 /* ADPCM */ &&
            ram_address(*dram_u32(hle, wave + 0x10), 8, &book)) {
            unsigned slot = book_slot(book + 8);
            if (l_books[slot] == 0) {
                l_books[slot] = book + 8;
                ++*count;
            }
        }
    }
}

/* The codebooks of every sound in the music sequence player's bank. */
static void find_music(struct hle_t* hle, uint32_t players)
{
    uint32_t player, bank, size;
    unsigned instruments, count = 0;

    if (!ram_address(*dram_u32(hle, players), 0x24, &player) ||
        !ram_address(*dram_u32(hle, player + 0x20), 0xc, &bank) ||
        (instruments = *dram_u16(hle, bank)) > INSTRUMENTS ||
        bank + (size = 0xc + instruments * 4) > RAM_END) {
        memset(l_books, 0, sizeof(l_books));
        l_bank = 0;
        return;
    }

    /* They change with the bank. Now and then even if that's the same: it could
     * have been seen while it was being loaded. */
    if (bank == l_bank && ++l_bank_tasks < BOOKS_TASKS && memcmp(l_bank_data, hle->dram + bank, size) == 0)
        return;
    l_bank = bank;
    l_bank_tasks = 0;
    memcpy(l_bank_data, hle->dram + bank, size);

    memset(l_books, 0, sizeof(l_books));
    add_sounds(hle, *dram_u32(hle, bank + 8), &count);
    for (unsigned i = 0; i < instruments; ++i)
        add_sounds(hle, *dram_u32(hle, bank + 0xc + i * 4), &count);
}

static bool is_music(uint32_t address)
{
    return address != 0 && l_books[book_slot(address)] == address;
}

/* voices */
static void begin_subframe(void)
{
    l_input = &l_inputs[l_same ? l_kept_inputs : 0];
    l_input->task = l_same ? l_where.task : l_state.task;
    l_input->target = l_target;
    l_input->stopping = l_stopping;
    l_input->has_sounds = false;
    l_input->has_delay = false;
    l_input->delay_kept = false;
    l_input->commands = 0;
    l_phase = PHASE_VOICES;
    l_music_voice = false;
    l_compare_voice = false;
    l_delay_rest = 0;
}

/* how the last subframe left things */
static const struct input_t* get_last_input(void)
{
    return (l_same && l_kept_inputs != 0) ? &l_inputs[l_kept_inputs - 1] : NULL;
}

static const struct delay_t* get_last_delay(void)
{
    const struct input_t* input = get_last_input();
    return (input != NULL) ? &input->delay : l_same ? &l_from->state.delay : &l_state.delay;
}

static bool is_clipped(int16_t (*buses)[SAMPLES])
{
    const int16_t* samples = buses[0];
    int clipped = 0;

    for (int k = 0; k < BUSES * SAMPLES; ++k)
        clipped |= (samples[k] == INT16_MAX) | (samples[k] == INT16_MIN);
    return clipped != 0;
}

/* The voice's ENVMIXER once more, on buses that are silent before it. Its
 * envelope is the copy taken before the game's ran, so RDRAM isn't written. */
static int16_t (*run_voice(struct hle_t* hle))[SAMPLES]
{
    memcpy(l_voice.alist_buffer + DMEM_MAIN, hle->alist_buffer + DMEM_MAIN, SUBFRAME);
    memset(l_voice.alist_buffer + DMEM_DRY_LEFT, 0, BUSES * SUBFRAME);
    l_voice.dram = (unsigned char*)l_envelope;
    alist_envmix_lin(&l_voice, l_voice_init,
                     DMEM_DRY_LEFT, DMEM_DRY_RIGHT, DMEM_WET_LEFT, DMEM_WET_RIGHT,
                     DMEM_MAIN, SUBFRAME,
                     hle->alist_naudio.dry, hle->alist_naudio.wet,
                     hle->alist_naudio.vol, hle->alist_naudio.target, hle->alist_naudio.rate, 0);
    return (int16_t (*)[SAMPLES])(l_voice.alist_buffer + DMEM_DRY_LEFT);
}

/* What a sound adds is the difference it makes to the buses, unless a bus is
 * at either end after it: what was added there may have been cut off. */
static void add_sound(struct hle_t* hle, int16_t (*buses)[SAMPLES])
{
    static const int16_t SILENCE[BUSES][SAMPLES];
    const int16_t (*before)[SAMPLES] = l_buses;

    if (!l_input->has_sounds)
        memset(l_input->sounds, 0, sizeof(l_input->sounds));
    l_input->has_sounds = true;

    if (l_has_envelope && is_clipped(buses)) {
        buses = run_voice(hle);
        before = SILENCE;
    }

    for (int bus = 0; bus < BUSES; ++bus) {
        int16_t* sounds = l_input->sounds[bus];

        for (int k = 0; k < SAMPLES; ++k)
            sounds[k] = clamp_s16(sounds[k] + buses[bus][k] - before[bus][k]);
    }
}

/* keeping the rest of the input */
static void keep_command(uint32_t w1, uint32_t w2)
{
    if (l_input->commands == COMMANDS) {
        give_up();
        return;
    }
    l_input->list[l_input->commands][0] = w1;
    l_input->list[l_input->commands][1] = w2;
    ++l_input->commands;
}

static void keep_buses(struct hle_t* hle)
{
    memcpy(l_input->buses, hle->alist_buffer + DMEM_DRY_LEFT, sizeof(l_input->buses));
}

static void keep_mixer(uint32_t w1, uint32_t w2)
{
    uint16_t dmemi = (w2 >> 16) + DMEM_MAIN;
    uint16_t dmemo = w2 + DMEM_MAIN;

    if (((dmemi | dmemo) & 1) != 0 || dmemi + SUBFRAME > 0x1000 || dmemo + SUBFRAME > 0x1000)
        give_up();
    else
        keep_command(w1, w2);
}

static void get_transfer(uint32_t w1, uint32_t w2, uint16_t* dmem, uint32_t* address, uint16_t* count)
{
    *count   = align((w1 >> 12) & 0xfff, 8);
    *dmem    = ((w1 & 0xfff) + DMEM_MAIN) & ~3;
    *address = (w2 & 0xffffff) & ~7;
}

/* The mix begins with the game's delay line. Where that begins and ends isn't
 * known yet (trim_window), so this takes all the window has room for. */
static void fill_window(struct hle_t* hle, uint32_t address)
{
    clear_window();
    l_state.delay_base = (address > DELAY_SIZE / 2) ? address - DELAY_SIZE / 2 : 0;
    l_state.delay_end = RAM_END - l_state.delay_base;
    if (l_state.delay_end > DELAY_SIZE)
        l_state.delay_end = DELAY_SIZE;
    l_state.saved_begin = l_state.saved_end = address - l_state.delay_base;
    memcpy(l_delay, hle->dram + l_state.delay_base, l_state.delay_end);
    l_state.delay.last = 0;
    l_state.hash = hash(l_state.hash, l_delay, l_state.delay_end);
}

/* The reverb's input is the first thing a subframe saves, at its own place in
 * the delay line. Where that ends, the rest of it is at the beginning. */
static void keep_delay(struct hle_t* hle, uint32_t address, uint16_t count)
{
    struct delay_t* delay = &l_input->delay;

    if (!l_input->has_delay) {
        const struct delay_t* last = get_last_delay();

        l_input->has_delay = true;
        l_input->delay_kept = (address == last->next &&
                               memcmp(hle->dram + last->last, last->data, last->size) == 0);
        if (l_state.starting && !l_same) {
            fill_window(hle, address);
            l_input->delay_kept = true;
        }
        l_delay_rest = (count < SUBFRAME) ? SUBFRAME - count : 0;
        delay->next = address + count;
        delay->size = 0;
    }
    else if (l_delay_rest != 0) {
        delay->next = address + l_delay_rest;
        l_delay_rest = 0;
    }
    else
        return;

    if (delay->size == 0) {
        delay->last = address;
        delay->size = (count < SUBFRAME) ? count : SUBFRAME;
    }
}

/* All of a subframe's saves in the delay line are done. */
static void end_delay(struct hle_t* hle)
{
    struct delay_t* delay = &l_input->delay;

    if (l_input->has_delay)
        memcpy(delay->data, hle->dram + delay->last, delay->size);
    else {
        *delay = *get_last_delay();
        delay->next = 0;
    }
}

static void keep_transfer(struct hle_t* hle, bool save, uint32_t w1, uint32_t w2)
{
    uint16_t dmem, count;
    uint32_t address;

    get_transfer(w1, w2, &dmem, &address, &count);
    if (dmem + count > 0x1000 || address + count > RAM_END) {
        give_up();
        return;
    }
    if (save)
        keep_delay(hle, address, count);
    keep_command(w1, w2);
}

static uint64_t hash_input(const struct input_t* input)
{
    uint64_t value = hash(0, &input->target, sizeof(input->target));
    const uint32_t flags = input->stopping | input->has_sounds << 1 |
        input->has_delay << 2 | input->delay_kept << 3;
    const uint32_t delay[3] = { input->delay.next, input->delay.last, input->delay.size };

    value = hash(value, &flags, sizeof(flags));
    value = hash(value, delay, sizeof(delay));
    value = hash(value, input->delay.data, input->delay.size);
    value = hash(value, input->list, input->commands * sizeof(input->list[0]));
    value = hash(value, input->buses, sizeof(input->buses));
    if (input->has_sounds)
        value = hash(value, input->sounds, sizeof(input->sounds));
    return hash(value, input->game, input->output_size);
}

/* mixing a subframe */
static int16_t* get_bus(int bus)
{
    return (int16_t*)(l_mix.alist_buffer + DMEM_DRY_LEFT + bus * SUBFRAME);
}

/* Goes from one gain to the other over a subframe, in DMEM's order. */
static void ramp(int32_t* gains, int32_t from, int32_t to)
{
    for (int k = 0; k < SAMPLES; ++k)
        gains[k ^ S] = (from == to) ? to : from + (to - from) * (k + 1) / SAMPLES;
}

static inline int32_t scale(int32_t sample, int32_t gain)
{
    return (sample * gain + GAIN_ONE / 2) >> 15;
}

static int32_t square(int32_t gain)
{
    return gain * gain / GAIN_ONE;
}

/* The buses with every voice on them, as the game had them, go to the second
 * DMEM with the volumes applied. While the music's wet signal goes over to its
 * send, the two shares add up to more than all of it: two different reverbs at
 * half level each would be quieter than either. */
static void mix_voices(const struct input_t* input)
{
    static const int16_t SILENCE[BUSES][SAMPLES];
    const int16_t (*all_sounds)[SAMPLES] = input->has_sounds ? input->sounds : SILENCE;
    const int32_t from = l_state.gains.send, to = l_gains.send;
    int32_t music[SAMPLES], sent[SAMPLES], taken[SAMPLES];

    memcpy(get_bus(0), input->buses, sizeof(input->buses));

    ramp(music, l_state.gains.music, l_gains.music);
    if (from != to) {
        ramp(sent, GAIN_ONE - square(GAIN_ONE - from), GAIN_ONE - square(GAIN_ONE - to));
        ramp(taken, square(from), square(to));
    }
    for (int i = 0; i < BUSES; ++i) {
        const int16_t* sounds = all_sounds[i];
        int16_t* bus = get_bus(i);

        if (i >= WET_LEFT && from == GAIN_ONE && to == GAIN_ONE) {
            int16_t* send = l_send[i - WET_LEFT];

            for (int k = 0; k < SAMPLES; ++k) {
                int32_t signal = scale(bus[k] - sounds[k], music[k]);

                send[k] = clamp_s16(signal);
                bus[k] = clamp_s16(sounds[k] + signal - send[k]);
            }
        }
        else if (i >= WET_LEFT && from != to) {
            int16_t* send = l_send[i - WET_LEFT];

            for (int k = 0; k < SAMPLES; ++k) {
                int32_t signal = scale(bus[k] - sounds[k], music[k]);

                send[k] = clamp_s16(scale(signal, sent[k]));
                bus[k] = clamp_s16(sounds[k] + signal - clamp_s16(scale(signal, taken[k])));
            }
        }
        else {
            for (int k = 0; k < SAMPLES; ++k)
                bus[k] = clamp_s16(sounds[k] + scale(bus[k] - sounds[k], music[k]));
            if (i >= WET_LEFT)
                memset(l_send[i - WET_LEFT], 0, SUBFRAME);
        }
    }
}

/* alist_mix, alist_clear and alist_move, quicker for what the game does with them */
static void mix(uint16_t dmemo, uint16_t dmemi, int16_t gain)
{
#ifdef __SSE2__
    int16_t* dst = (int16_t*)(l_mix.alist_buffer + dmemo);
    const int16_t* src = (const int16_t*)(l_mix.alist_buffer + dmemi);
    const __m128i gains = _mm_set1_epi16(gain);

    if (gain != INT16_MIN && (dmemo + SUBFRAME <= dmemi || dmemi + SUBFRAME <= dmemo)) {
        for (int k = 0; k < SAMPLES; k += 8) {
            __m128i sample = _mm_loadu_si128((const __m128i*)(src + k));
            __m128i high = _mm_slli_epi16(_mm_mulhi_epi16(sample, gains), 1);
            __m128i low = _mm_srli_epi16(_mm_mullo_epi16(sample, gains), 15);

            sample = _mm_adds_epi16(_mm_loadu_si128((const __m128i*)(dst + k)), _mm_or_si128(high, low));
            _mm_storeu_si128((__m128i*)(dst + k), sample);
        }
        return;
    }
#endif
    alist_mix(&l_mix, dmemo, dmemi, SUBFRAME, gain);
}

static void clear(uint16_t dmem, uint16_t count)
{
    if (((dmem | count) & 3) == 0 && dmem + count <= 0x1000)
        memset(l_mix.alist_buffer + dmem, 0, count);
    else
        alist_clear(&l_mix, dmem, count);
}

static void move(uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    if (((dmemo | dmemi | count) & 3) == 0 && dmemo + count <= 0x1000 && dmemi + count <= 0x1000 &&
        (dmemo + count <= dmemi || dmemi + count <= dmemo))
        memcpy(l_mix.alist_buffer + dmemo, l_mix.alist_buffer + dmemi, count);
    else
        alist_move(&l_mix, dmemo, dmemi, count);
}

static void mix_buses(uint32_t w1, uint32_t w2)
{
    uint16_t dmemi = (w2 >> 16) + DMEM_MAIN;
    uint16_t dmemo = w2 + DMEM_MAIN;

    /* the wet return */
    if ((dmemi == DMEM_WET_LEFT || dmemi == DMEM_WET_RIGHT) &&
        (dmemo == DMEM_DRY_LEFT || dmemo == DMEM_DRY_RIGHT) &&
        (l_state.gains.reverb != GAIN_ONE || l_gains.reverb != GAIN_ONE)) {
        int16_t* samples = (int16_t*)(l_mix.alist_buffer + dmemi);
        int32_t reverb[SAMPLES];

        ramp(reverb, l_state.gains.reverb, l_gains.reverb);
        for (int k = 0; k < SAMPLES; ++k)
            samples[k] = scale(samples[k], reverb[k]);
    }
    mix(dmemo, dmemi, w1);
}

/* delay line */
static void load_delay(uint16_t dmem, uint32_t address, uint16_t count)
{
    if (l_state.delay_end != 0 && address >= l_state.delay_base &&
        address + count <= l_state.delay_base + DELAY_SIZE)
        memcpy(l_mix.alist_buffer + dmem, l_delay + (address - l_state.delay_base), count);
    else
        memset(l_mix.alist_buffer + dmem, 0, count);
}

static void save_delay(uint16_t dmem, uint32_t address, uint16_t count)
{
    uint32_t offset;

    if (l_state.delay_end == 0 || address < l_state.delay_base ||
        address + count > l_state.delay_base + DELAY_SIZE) {
        clear_window();
        l_state.delay_base = (address > DELAY_SIZE / 2) ? address - DELAY_SIZE / 2 : 0;
        l_state.delay_begin = l_state.delay_end = address - l_state.delay_base;
    }

    offset = address - l_state.delay_base;
    memcpy(l_delay + offset, l_mix.alist_buffer + dmem, count);
    if (offset < l_state.delay_begin)
        l_state.delay_begin = offset;
    if (offset + count > l_state.delay_end)
        l_state.delay_end = offset + count;
    if (l_state.saved_end != 0) {
        if (offset < l_state.saved_begin)
            l_state.saved_begin = offset;
        if (offset + count > l_state.saved_end)
            l_state.saved_end = offset + count;
    }
}

/* Once the game's delay line has begun again from its beginning, all of it was
 * saved to: the rest of the window isn't part of it. */
static void trim_window(const struct delay_t* delay)
{
    if (l_state.saved_end == 0 || (delay->last >= l_state.delay.last && delay->next >= delay->last))
        return;
    memset(l_delay + l_state.delay_begin, 0, l_state.saved_begin - l_state.delay_begin);
    memset(l_delay + l_state.saved_end, 0, l_state.delay_end - l_state.saved_end);
    l_state.delay_begin = l_state.saved_begin;
    l_state.delay_end = l_state.saved_end;
    l_state.saved_begin = l_state.saved_end = 0;
}

/* output */
static void fade(int16_t* mix, const int16_t* game, int frames, bool to_game)
{
    for (int k = 0; k < frames * 2; ++k) {
        int32_t from = to_game ? mix[k ^ S] : game[k ^ S];
        int32_t to = to_game ? game[k ^ S] : mix[k ^ S];

        mix[k ^ S] = from + (to - from) * (k / 2 + 1) / frames;
    }
}

static void save_output(const struct input_t* input, uint32_t address)
{
    const uint32_t number = l_state.next_output++;
    struct output_t* output = &l_outputs[number % OUTPUTS];
    struct samples_t* samples = &l_samples[number % OUTPUTS];
    const uint32_t count = input->output_size;

    l_state.hash = hash(l_state.hash, &input->hash, sizeof(input->hash));
    output->number = number;
    output->task = l_state.output_task = l_state.task;
    output->address = address;
    output->size = count;
    output->hash = l_state.hash;
    memcpy(samples->mix, l_mix.alist_buffer + DMEM_MAIN, count);
    memcpy(samples->game, input->game, count);
    for (int k = 0; k < SAMPLES; ++k)
        samples->send[k] = (uint32_t)(uint16_t)l_send[0][k ^ S] << 16 | (uint16_t)l_send[1][k ^ S];

    if (l_state.starting || input->stopping)
        fade((int16_t*)samples->mix, (const int16_t*)samples->game, count / 4, input->stopping);
    l_state.starting = false;
    l_state.gains = l_gains;
    if (input->stopping) {
        clear_delay();
        l_state.on = l_mixing = false;
    }
}

static int32_t approach(int32_t from, int32_t to, int32_t step)
{
    return (to > from + step) ? from + step : (to < from - step) ? from - step : to;
}

/* Mixes a subframe from its input. */
static void mix_input(const struct input_t* input)
{
    bool saved = false;

    l_gains = input->target;
    l_gains.send = approach(l_state.gains.send, input->target.send, SEND_STEP);
    mix_voices(input);

    for (unsigned i = 0; i < input->commands; ++i) {
        const uint32_t w1 = input->list[i][0], w2 = input->list[i][1];
        uint16_t dmem, count;
        uint32_t address;

        get_transfer(w1, w2, &dmem, &address, &count);
        switch ((w1 >> 24) & 0x7f) {
        case CLEARBUFF:
            clear(w1 + DMEM_MAIN, w2 & 0xfff);
            break;

        case DMEMMOVE:
            move((w2 >> 16) + DMEM_MAIN, w1 + DMEM_MAIN, ((uint16_t)w2 + 3) & ~3);
            break;

        case MIXER:
            mix_buses(w1, w2);
            break;

        case LOADBUFF:
            load_delay(dmem, address, count);
            break;

        case SAVEBUFF:
            if (i == input->commands - 1)
                save_output(input, address);
            else {
                if (!saved && !input->delay_kept)
                    clear_delay();
                saved = true;
                save_delay(dmem, address, count);
            }
            break;

        case INTERLEAVE:
            trim_window(&input->delay);
            l_state.delay = input->delay;
            alist_interleave(&l_mix, DMEM_MAIN, DMEM_DRY_LEFT, DMEM_DRY_RIGHT, SUBFRAME);
            break;
        }
    }
}

/* running a rollback again */
static void load_snapshot(const struct snapshot_t* snapshot)
{
    if (l_state.delay_base != snapshot->state.delay_base ||
        l_state.delay_begin < snapshot->state.delay_begin || l_state.delay_end > snapshot->state.delay_end)
        clear_window();
    l_state = snapshot->state;
    if (l_state.delay_end != l_state.delay_begin)
        memcpy(l_delay + l_state.delay_begin, snapshot->delay, l_state.delay_end - l_state.delay_begin);
}

/* It doesn't run the same after all: what it did is mixed. */
static void mix_kept(void)
{
    if (!l_same)
        return;
    l_same = false;
    load_snapshot(l_from);
    for (unsigned i = 0; i < l_kept_inputs; ++i) {
        l_state.task = l_inputs[i].task;
        mix_input(&l_inputs[i]);
    }
    l_state.task = l_where.task;
    l_kept_inputs = 0;
}

/* where it ran the same, the last task's state */
static bool is_where_last(void)
{
    return l_where.task == l_state.task && l_where.next_output == l_state.next_output &&
        l_where.hash == l_state.hash && l_where.on == l_state.on;
}

/* whether a subframe a rollback runs again came out the same */
static bool is_same_output(const struct input_t* input)
{
    const struct output_t* output = &l_outputs[l_where.next_output % OUTPUTS];

    return output->number == l_where.next_output && output->size != 0 &&
        output->hash == hash(l_where.hash, &input->hash, sizeof(input->hash));
}

static void end_subframe(struct hle_t* hle, uint32_t w1, uint32_t w2)
{
    uint16_t dmem, count;
    uint32_t address;

    get_transfer(w1, w2, &dmem, &address, &count);
    if (dmem != DMEM_MAIN || count > OUTPUT_SIZE || address + count > RAM_END) {
        give_up();
        return;
    }

    keep_command(w1, w2);
    if (!l_mixing)
        return;
    memcpy(l_input->game, hle->alist_buffer + dmem, count);
    l_input->output_size = count;
    l_input->hash = hash_input(l_input);

    if (!l_same)
        mix_input(l_input);
    else if (is_same_output(l_input)) {
        l_where.hash = l_outputs[l_where.next_output % OUTPUTS].hash;
        l_where.output_task = l_where.task;
        ++l_where.next_output;
        if (++l_kept_inputs == INPUTS)
            mix_kept();
    }
    else {
        ++l_kept_inputs;
        mix_kept();
    }
    begin_subframe();
}

/* whether the volumes have been the game's for so long that the mix is the same */
static bool is_settled(uint32_t task)
{
    for (uint32_t i = 0; i < SETTLE_TASKS; ++i) {
        if (l_task_volumes[(task - i) % VOLUMES_SIZE] != FULL_VOLUMES)
            return false;
    }
    return true;
}

static void fold(uint32_t* mono, const uint8_t* stereo, uint32_t size)
{
    memcpy(mono, stereo, size);
    for (uint32_t k = 0; k < size / 4; ++k) {
        int average = ((int16_t)(mono[k] >> 16) + (int16_t)mono[k]) / 2;
        mono[k] = (uint32_t)average << 16 | (uint16_t)average;
    }
}

/* global functions */
bool naudio_mix_begin(struct hle_t* hle)
{
    uint32_t players = atomic_load_explicit(&l_players, memory_order_relaxed);
    uint32_t volumes = atomic_load_explicit(&l_volumes, memory_order_relaxed);
    uint32_t task;
    bool on;

    if (players == 0)
        return false;

    handle_drop();
    /* past the last task: it ran the same to the end, or not */
    if (l_same && (int32_t)(l_where.task - l_state.task) >= 0) {
        if (is_where_last())
            l_same = false;
        else
            mix_kept();
    }

    task = l_same ? ++l_where.task : ++l_state.task;
    if ((int32_t)(task - l_last_task) > 0) {
        l_last_task = task;
        l_task_volumes[task % VOLUMES_SIZE] = volumes;
    }
    else if (l_last_task - task < VOLUMES_SIZE)
        volumes = l_task_volumes[task % VOLUMES_SIZE];

    on = l_same ? l_where.on : l_state.on;
    l_stopping = on && is_settled(task);
    if ((!on && volumes != FULL_VOLUMES) || l_stopping)
        mix_kept();
    if (!l_state.on && !l_same && volumes != FULL_VOLUMES) {
        l_state.on = l_state.starting = true;
        l_state.gains.music = l_state.gains.reverb = GAIN_ONE;
        l_state.gains.send = 0;
        add_hash(HASH_ON);
    }
    l_mixing = l_same ? l_where.on : l_state.on;
    if (!l_mixing)
        return false;

    l_dram = hle->dram;
    l_target.music = (volumes >> 8 & 0xff) * GAIN_ONE / 100;
    l_target.reverb = (volumes & 0xff) * GAIN_ONE / 100;
    l_target.send = (volumes & EXTERNAL) ? GAIN_ONE : 0;
    find_music(hle, players);
    begin_subframe();
    return true;
}

void naudio_mix_command(struct hle_t* hle, uint32_t w1, uint32_t w2)
{
    unsigned acmd = (w1 >> 24) & 0x7f;

    if (!l_mixing)
        return;

    switch (acmd) {
    case LOADADPCM:
        l_music_voice = is_music(w2 & 0xffffff);
        break;

    case ADPCM:
    case RESAMPLE:
        if (l_phase != PHASE_VOICES)
            give_up();
        break;

    case ENVMIXER:
        if (l_phase != PHASE_VOICES)
            give_up();
        else if (!l_music_voice) {
            memcpy(l_buses, hle->alist_buffer + DMEM_DRY_LEFT, sizeof(l_buses));
            l_compare_voice = true;
            l_has_envelope = (w2 & 0xffffff) + sizeof(l_envelope) <= RAM_END;
            if (l_has_envelope) {
                l_voice_init = ((w1 >> 16) & A_INIT) != 0;
                memcpy(l_envelope, hle->dram + (w2 & 0xffffff), sizeof(l_envelope));
            }
        }
        break;

    case MIXER:
        if (l_phase == PHASE_VOICES) {
            keep_buses(hle);
            l_phase = PHASE_BUSES;
        }
        if (l_phase == PHASE_BUSES)
            keep_mixer(w1, w2);
        else
            give_up();
        break;

    case CLEARBUFF:
    case DMEMMOVE:
        if (l_phase != PHASE_VOICES)
            keep_command(w1, w2);
        break;

    case LOADBUFF:
    case SAVEBUFF:
        if (l_phase == PHASE_BUSES)
            keep_transfer(hle, acmd == SAVEBUFF, w1, w2);
        else if (l_phase == PHASE_OUTPUT && acmd == SAVEBUFF)
            end_subframe(hle, w1, w2);
        else if (l_phase == PHASE_OUTPUT)
            give_up();
        break;

    case INTERLEAVE:
        if (l_phase == PHASE_VOICES)
            keep_buses(hle);
        l_phase = PHASE_OUTPUT;
        end_delay(hle);
        keep_command(w1, w2);
        break;
    }
}

/* After the game's own ENVMIXER. */
void naudio_mix_voice(struct hle_t* hle)
{
    if (l_compare_voice)
        add_sound(hle, (int16_t (*)[SAMPLES])(hle->alist_buffer + DMEM_DRY_LEFT));
    l_compare_voice = false;
    l_music_voice = false;
}

void naudio_mix_rom_opened(void)
{
    l_same = false;
    clear_delay();
    clear_outputs();
    clear_snapshots();
    for (unsigned i = 0; i < SNAPSHOTS; ++i) {
        free(l_snapshots[i].delay);
        l_snapshots[i].delay = NULL;
        l_snapshots[i].capacity = 0;
    }
    l_state.on = false;
    l_mute_pushes = 0;
    l_bank = 0;
}

void naudio_mix_rom_closed(void)
{
    naudio_mix_rom_opened();
    atomic_store(&l_players, 0);
}

/* DLL-exported functions */

/* players: address of the game's gSYAudioCSPlayers, 0 if it has none. music,
 * reverb: 0 to 100. external: the audio plugin has a reverb of its own for the
 * music. From any thread, from the next audio task on. */
EXPORT void CALL RmgkSetGameVolumes(unsigned int players, int music, int reverb, int external)
{
    music = (music < 0) ? 0 : (music > 100) ? 100 : music;
    reverb = (reverb < 0) ? 0 : (reverb > 100) ? 100 : reverb;
    atomic_store(&l_players, players & 0x7ffffc);
    atomic_store(&l_volumes, (external ? EXTERNAL : 0) | music << 8 | reverb);
}

/* What to play in place of RDRAM, good until the next call. NULL: RDRAM. send:
 * the music send that goes with it, NULL for silence. mono: 1 if the game's
 * sound is set to Mono, 0 if not, as it was if that can't be told. silent: 1
 * if nothing is to be heard, and the sound is to fade in once it's 0 again:
 * after a state that isn't one of this match's, RDRAM has the music at its full
 * volume until the mix there is is played. */
EXPORT const void* CALL RmgkGetGameSamples(unsigned int address, unsigned int length, const void** send, int* mono, int* silent)
{
    static uint32_t samples[LOOKUP_MAX / 4];
    static uint32_t sends[LOOKUP_MAX / 4];
    bool mute, mixed = false;
    uint32_t end, task, next_output;

    *send = NULL;
    *silent = 0;
    handle_drop();
    mute = (l_mute_pushes != 0);
    address &= 0xffffff;
    task = l_same ? l_where.task : l_state.task;
    next_output = l_same ? l_where.next_output : l_state.next_output;
    if ((task - (l_same ? l_where.output_task : l_state.output_task) >= PLAYED_TASKS && !mute) || l_dram == NULL ||
        (address & 3) != 0 || length > LOOKUP_MAX || address + length > RAM_END)
        return NULL;

    end = address + (length & ~3);
    for (uint32_t number = next_output - PLAYED; number != next_output; ++number) {
        const struct output_t* output = &l_outputs[number % OUTPUTS];
        const uint8_t* mix = l_samples[number % OUTPUTS].mix;
        const uint8_t* game = l_samples[number % OUTPUTS].game;
        uint32_t folded[OUTPUT_SIZE / 4];
        uint32_t at, offset, size;

        if (output->number != number || output->size == 0 || task - output->task >= PLAYED_TASKS ||
            address >= output->address + output->size || output->address >= end)
            continue;
        at = (address > output->address) ? address : output->address;
        offset = at - output->address;
        size = output->size - offset;
        if (size > end - at)
            size = end - at;

        fold(folded, game + offset, size);
        if (memcmp(game + offset, l_dram + at, size) == 0) {
            if (memcmp(game + offset, folded, size) != 0)
                *mono = 0;
            memcpy(folded, mix + offset, size);
        }
        else if (memcmp(folded, l_dram + at, size) == 0) {
            /* Sound set to Mono: the game averages what the RSP made */
            *mono = 1;
            fold(folded, mix + offset, size);
        }
        else
            continue;

        if (!mixed) {
            if (mute)
                memset(samples, 0, length);
            else
                memcpy(samples, l_dram + address, length);
            memset(sends, 0, length);
        }
        mixed = true;
        memcpy(samples + (at - address) / 4, folded, size);
        memcpy(sends + (at - address) / 4, l_samples[number % OUTPUTS].send + offset / 4, size);
    }

    if (mute && mixed)
        l_mute_pushes = 0;
    else if (mute) {
        memset(samples, 0, length);
        --l_mute_pushes;
        *silent = 1;
        return samples;
    }
    if (!mixed)
        return NULL;
    *send = sends;
    return samples;
}

/* The console was reset, or a state was loaded that isn't one of this match's. */
EXPORT void CALL RmgkDropGameSamples(void)
{
    atomic_store(&l_drop, true);
}

static struct snapshot_t* find_snapshot(const void* buffer, int frame)
{
    for (unsigned i = 0; i < SNAPSHOTS; ++i) {
        if (l_snapshots[i].buffer == buffer && l_snapshots[i].frame == frame)
            return &l_snapshots[i];
    }
    return NULL;
}

/* A rollback state was saved in buffer. */
EXPORT void CALL RmgkGameSamplesStateSaved(const void* buffer, int frame)
{
    struct snapshot_t* snapshot;
    uint32_t size;

    if (atomic_load_explicit(&l_players, memory_order_relaxed) == 0 || buffer == NULL)
        return;

    handle_drop();
    snapshot = find_snapshot(buffer, frame);
    if (l_same && is_where_last())
        l_same = false;
    if (l_same) {
        /* the copy there is is still good */
        if (snapshot != NULL && snapshot->state.task == l_where.task &&
            snapshot->state.next_output == l_where.next_output &&
            snapshot->state.hash == l_where.hash && snapshot->state.on == l_where.on) {
            l_from = snapshot;
            l_kept_inputs = 0;
            return;
        }
        mix_kept();
    }

    if (snapshot == NULL) {
        snapshot = &l_snapshots[l_next_snapshot];
        l_next_snapshot = (l_next_snapshot + 1) % SNAPSHOTS;
    }
    snapshot->buffer = NULL;

    size = l_state.delay_end - l_state.delay_begin;
    if (snapshot->capacity < size) {
        free(snapshot->delay);
        snapshot->delay = malloc(size);
        snapshot->capacity = (snapshot->delay != NULL) ? size : 0;
        if (snapshot->delay == NULL)
            return;
    }
    if (size != 0)
        memcpy(snapshot->delay, l_delay + l_state.delay_begin, size);
    snapshot->state = l_state;
    snapshot->buffer = buffer;
    snapshot->frame = frame;
}

/* The rollback state in buffer was loaded. */
EXPORT void CALL RmgkGameSamplesStateLoaded(const void* buffer, int frame)
{
    const struct snapshot_t* snapshot;

    if (atomic_load_explicit(&l_players, memory_order_relaxed) == 0 || buffer == NULL)
        return;

    handle_drop();
    snapshot = find_snapshot(buffer, frame);
    if (snapshot == NULL) {
        drop();
        return;
    }

    /* l_state stays the last task's until it doesn't run the same */
    l_same = true;
    l_from = snapshot;
    l_kept_inputs = 0;
    l_where.task = snapshot->state.task;
    l_where.next_output = snapshot->state.next_output;
    l_where.hash = snapshot->state.hash;
    l_where.on = snapshot->state.on;
    l_where.output_task = snapshot->state.output_task;
}
