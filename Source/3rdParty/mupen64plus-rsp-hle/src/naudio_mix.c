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
 * Remix, on this PC only. The game's audio list runs exactly as always; next
 * to it, the same list is mixed a second time with the volumes applied, in
 * memory of this plugin's own, and the audio plugin asks for that mix when the
 * game plays one of its buffers. RDRAM is only read, so players with different
 * volumes stay in sync.
 *
 * A voice's samples are decoded once, by the game's own commands. What the
 * ENVMIXER adds to the dry and wet buses goes to a second DMEM too, scaled if
 * the voice is music: if its ADPCM codebook is one of the sequence player's
 * bank. The commands after the voices (reverb, wet return, interleave) run on
 * the second DMEM as well. What they save in RDRAM is the reverb's delay line,
 * whose second copy is the delay window below, and then the output.
 *
 * Both copies are kept with the bytes the game saved at the same place, and
 * only stand in for RDRAM while it still has those bytes. So nothing stale is
 * used after the game clears or moves its audio heap, or another state is
 * loaded.
 *
 * With a music reverb of the audio plugin's own, the music voices' wet signal
 * goes to a bus apart, the music send, instead of the wet buses. It is kept
 * with the output it belongs to, for the audio plugin to run through that
 * reverb as it plays them: each output is played once, whatever a rollback
 * runs again.
 *
 * A rollback takes the game's reverb back in time, so each rollback state gets
 * a copy of this mix's state, kept here. */

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "m64p_types.h"

#include "alist.h"
#include "arithmetics.h"
#include "hle_internal.h"
#include "memory.h"
#include "naudio_mix.h"

enum { SUBFRAME = 0x170 }; /* bytes of a bus, 184 samples */
enum {
    DMEM_MAIN      = 0x4f0,
    DMEM_DRY_LEFT  = 0x9d0,
    DMEM_DRY_RIGHT = 0xb40,
    DMEM_WET_LEFT  = 0xcb0,
    DMEM_WET_RIGHT = 0xe20,
    /* the music send, in a part of the second DMEM the commands don't reach */
    DMEM_SEND_LEFT  = 0x000,
    DMEM_SEND_RIGHT = 0x170
};

enum {
    GAIN_ONE      = 0x10000,
    RAM_END       = 0x900000,   /* 8 MB and the most extra RAM a game option adds */
    BOOKS_SIZE    = 0x800,      /* power of 2 */
    BOOKS_MAX     = 0x400,
    DELAY_SIZE    = 0x20000,
    OUTPUT_SIZE   = 2 * SUBFRAME,
    OUTPUTS       = 24,
    LOOKUP_MAX    = 0x4000,
    VOLUMES_SIZE  = 0x100,      /* power of 2 */
    SNAPSHOTS     = 16,
    EXTERNAL      = 1 << 16,
    FULL_VOLUMES  = 100 << 8 | 100
};

/* one interleaved subframe */
struct output_t
{
    uint32_t address;
    uint32_t size;              /* 0: unused */
    uint8_t  mix[OUTPUT_SIZE];
    uint8_t  game[OUTPUT_SIZE];
    uint32_t send[OUTPUT_SIZE / 4];
};

/* what a rollback takes back, with the outputs and the used part of the delay window */
struct state_t
{
    bool     on;
    uint32_t task;              /* tasks run */
    int32_t  music;             /* gains reached so far */
    int32_t  reverb;
    int32_t  send;              /* how much of the music's wet signal goes to its send */
    uint32_t delay_base;        /* RDRAM address of the window, its used part */
    uint32_t delay_begin;
    uint32_t delay_end;
    unsigned outputs;           /* number of used ones */
    unsigned next_output;
};

struct snapshot_t
{
    const void*    buffer;      /* NULL: unused */
    int            frame;
    struct state_t state;
    uint8_t*       data;        /* delay window, then the outputs if there are any */
    uint32_t       capacity;
};

enum phase_t { PHASE_VOICES, PHASE_BUSES, PHASE_OUTPUT };

/* set by the app, from any thread */
static atomic_uint l_players;               /* gSYAudioCSPlayers, 0: not this ROM */
static atomic_uint l_volumes = FULL_VOLUMES; /* external << 16 | music << 8 | reverb */
static atomic_bool l_drop;

static struct state_t l_state;
static struct output_t l_outputs[OUTPUTS];
static uint8_t l_delay_mix[DELAY_SIZE];
static uint8_t l_delay_game[DELAY_SIZE];

static struct snapshot_t l_snapshots[SNAPSHOTS];
static unsigned l_next_snapshot;

/* the volumes each of the last tasks ran with, so a task a rollback runs again
 * gets the same ones */
static uint32_t l_task_volumes[VOLUMES_SIZE];
static uint32_t l_last_task;

static unsigned char* l_dram;
static uint32_t l_books[BOOKS_SIZE];        /* hash set, 0: empty */

/* the task being run */
static struct hle_t l_mix;                  /* the second DMEM */
static bool l_mixing;
static bool l_stopping;
static enum phase_t l_phase;
static bool l_music_voice;
static int32_t l_music_target;
static int32_t l_reverb_target;
static int32_t l_send_target;

static void clear_delay(void)
{
    memset(l_delay_mix + l_state.delay_begin, 0, l_state.delay_end - l_state.delay_begin);
    memset(l_delay_game + l_state.delay_begin, 0, l_state.delay_end - l_state.delay_begin);
    l_state.delay_base = l_state.delay_begin = l_state.delay_end = 0;
}

static void clear_outputs(void)
{
    if (l_state.outputs == 0)
        return;
    for (unsigned i = 0; i < OUTPUTS; ++i)
        l_outputs[i].size = 0;
    l_state.outputs = 0;
}

static void clear_snapshots(void)
{
    for (unsigned i = 0; i < SNAPSHOTS; ++i)
        l_snapshots[i].buffer = NULL;
}

static void handle_drop(void)
{
    if (atomic_load_explicit(&l_drop, memory_order_relaxed) && atomic_exchange(&l_drop, false)) {
        clear_delay();
        clear_outputs();
        clear_snapshots();
    }
}

/* Something unexpected in the list: the game's own sound until the next task. */
static void give_up(void)
{
    clear_delay();
    clear_outputs();
    l_mixing = false;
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
    uint32_t player, bank;
    unsigned instruments, count = 0;

    memset(l_books, 0, sizeof(l_books));
    if (!ram_address(*dram_u32(hle, players), 0x24, &player) ||
        !ram_address(*dram_u32(hle, player + 0x20), 0xc, &bank))
        return;
    instruments = *dram_u16(hle, bank);
    if (instruments > 256 || bank + 0xc + instruments * 4 > RAM_END)
        return;

    add_sounds(hle, *dram_u32(hle, bank + 8), &count);
    for (unsigned i = 0; i < instruments; ++i)
        add_sounds(hle, *dram_u32(hle, bank + 0xc + i * 4), &count);
}

static bool is_music(uint32_t address)
{
    return address != 0 && l_books[book_slot(address)] == address;
}

/* Goes from one gain to the other over a subframe. */
static void scale(int16_t* samples, int32_t from, int32_t to)
{
    if (from == GAIN_ONE && to == GAIN_ONE)
        return;

    for (int k = 0; k < SUBFRAME / 2; ++k) {
        int32_t gain = from + (to - from) * (k + 1) / (SUBFRAME / 2);
        samples[k ^ S] = (int16_t)(((int64_t)samples[k ^ S] * gain + 0x8000) >> 16);
    }
}

static void mix_voice(struct hle_t* hle, uint32_t w1, uint32_t w2)
{
    uint32_t address = w2 & 0xffffff;
    const int16_t vol[2] = { hle->alist_naudio.vol[0], (int16_t)w1 };
    uint16_t wet_left = DMEM_WET_LEFT, wet_right = DMEM_WET_RIGHT;
    uint32_t envelope[20];

    if (address + sizeof(envelope) > RAM_END) {
        give_up();
        return;
    }

    memcpy(l_mix.alist_buffer + DMEM_MAIN, hle->alist_buffer + DMEM_MAIN, SUBFRAME);
    if (l_music_voice) {
        scale((int16_t*)(l_mix.alist_buffer + DMEM_MAIN), l_state.music, l_music_target);
        if (l_state.send != 0 || l_send_target != 0) {
            wet_left = DMEM_SEND_LEFT;
            wet_right = DMEM_SEND_RIGHT;
        }
    }

    /* the game's handler is the one that moves the envelope on */
    memcpy(envelope, hle->dram + address, sizeof(envelope));
    l_mix.dram = (unsigned char*)envelope;
    alist_envmix_lin(&l_mix, (w1 >> 16) & A_INIT,
                     DMEM_DRY_LEFT, DMEM_DRY_RIGHT, wet_left, wet_right,
                     DMEM_MAIN, SUBFRAME,
                     hle->alist_naudio.dry, hle->alist_naudio.wet,
                     vol, hle->alist_naudio.target, hle->alist_naudio.rate, 0);
    l_music_voice = false;
}

/* The music's wet signal is all in its send. While that is being turned on or
 * off, what isn't to be there goes to the wet buses. */
static void split_send(void)
{
    if (l_state.send == l_send_target)
        return;

    for (int k = 0; k < SUBFRAME / 2; ++k) {
        int32_t part = l_state.send + (l_send_target - l_state.send) * (k + 1) / (SUBFRAME / 2);

        for (int channel = 0; channel < 2; ++channel) {
            int16_t* send = (int16_t*)(l_mix.alist_buffer + DMEM_SEND_LEFT + channel * SUBFRAME) + (k ^ S);
            int16_t* wet = (int16_t*)(l_mix.alist_buffer + DMEM_WET_LEFT + channel * SUBFRAME) + (k ^ S);
            int16_t sent = (int16_t)(((int64_t)*send * part + 0x8000) >> 16);

            *wet = clamp_s16(*wet + *send - sent);
            *send = sent;
        }
    }
}

static void mix_buses(uint32_t w1, uint32_t w2)
{
    uint16_t dmemi = (w2 >> 16) + DMEM_MAIN;
    uint16_t dmemo = w2 + DMEM_MAIN;

    if (((dmemi | dmemo) & 1) != 0 || dmemi + SUBFRAME > 0x1000 || dmemo + SUBFRAME > 0x1000) {
        give_up();
        return;
    }

    /* the wet return */
    if ((dmemi == DMEM_WET_LEFT || dmemi == DMEM_WET_RIGHT) &&
        (dmemo == DMEM_DRY_LEFT || dmemo == DMEM_DRY_RIGHT))
        scale((int16_t*)(l_mix.alist_buffer + dmemi), l_state.reverb, l_reverb_target);

    alist_mix(&l_mix, dmemo, dmemi, SUBFRAME, w1);
}

/* delay line */
static void load_delay(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    for (; count != 0; count -= 8, dmem += 8, address += 8) {
        const uint8_t* source = hle->dram + address;
        uint32_t offset = address - l_state.delay_base;

        if (address >= l_state.delay_base && offset >= l_state.delay_begin && offset < l_state.delay_end &&
            memcmp(l_delay_game + offset, source, 8) == 0)
            source = l_delay_mix + offset;
        memcpy(l_mix.alist_buffer + dmem, source, 8);
    }
}

static void save_delay(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    uint32_t offset;

    if (l_state.delay_end == 0 || address < l_state.delay_base ||
        address + count > l_state.delay_base + DELAY_SIZE) {
        clear_delay();
        l_state.delay_base = (address > DELAY_SIZE / 2) ? address - DELAY_SIZE / 2 : 0;
        l_state.delay_begin = l_state.delay_end = address - l_state.delay_base;
    }

    offset = address - l_state.delay_base;
    memcpy(l_delay_mix + offset, l_mix.alist_buffer + dmem, count);
    memcpy(l_delay_game + offset, hle->alist_buffer + dmem, count);
    if (offset < l_state.delay_begin)
        l_state.delay_begin = offset;
    if (offset + count > l_state.delay_end)
        l_state.delay_end = offset + count;
}

/* output */
static void drop_outputs(uint32_t address, uint32_t count)
{
    for (unsigned i = 0; i < OUTPUTS; ++i) {
        struct output_t* output = &l_outputs[i];
        if (output->size != 0 && address < output->address + output->size && output->address < address + count) {
            output->size = 0;
            --l_state.outputs;
        }
    }
}

static void save_output(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    const uint8_t* game = hle->alist_buffer + dmem;
    uint8_t* mix = l_mix.alist_buffer + dmem;
    struct output_t* output;

    if (dmem != DMEM_MAIN || count > OUTPUT_SIZE) {
        give_up();
        return;
    }

    if (l_stopping) {
        /* the game's own sound by the end of this subframe */
        int frames = count / 4;
        for (int k = 0; k < frames * 2; ++k) {
            int16_t* sample = (int16_t*)mix + (k ^ S);
            *sample += (((const int16_t*)game)[k ^ S] - *sample) * (k / 2 + 1) / frames;
        }
    }

    for (unsigned i = 0; l_outputs[l_state.next_output].size != 0 && i < OUTPUTS; ++i)
        l_state.next_output = (l_state.next_output + 1) % OUTPUTS;
    output = &l_outputs[l_state.next_output];
    if (output->size == 0)
        ++l_state.outputs;
    output->address = address;
    output->size = count;
    memcpy(output->mix, mix, count);
    memcpy(output->game, game, count);
    for (int k = 0; k < SUBFRAME / 2; ++k) {
        output->send[k] = (uint32_t)((const uint16_t*)(l_mix.alist_buffer + DMEM_SEND_LEFT))[k ^ S] << 16 |
            ((const uint16_t*)(l_mix.alist_buffer + DMEM_SEND_RIGHT))[k ^ S];
    }
    memset(l_mix.alist_buffer + DMEM_SEND_LEFT, 0, 2 * SUBFRAME);
    l_state.next_output = (l_state.next_output + 1) % OUTPUTS;

    l_state.music = l_music_target;
    l_state.reverb = l_reverb_target;
    l_state.send = l_send_target;
    if (l_stopping) {
        clear_delay();
        l_state.on = l_mixing = false;
    }
}

static void transfer(struct hle_t* hle, bool save, uint32_t w1, uint32_t w2)
{
    uint16_t count   = align((w1 >> 12) & 0xfff, 8);
    uint16_t dmem    = ((w1 & 0xfff) + DMEM_MAIN) & ~3;
    uint32_t address = (w2 & 0xffffff) & ~7;

    if (save && l_state.outputs != 0)
        drop_outputs(address, count);
    if (!l_mixing || l_phase == PHASE_VOICES)
        return;

    if (dmem + count > 0x1000 || address + count > RAM_END)
        give_up();
    else if (!save)
        load_delay(hle, dmem, address, count);
    else if (l_phase == PHASE_BUSES)
        save_delay(hle, dmem, address, count);
    else {
        save_output(hle, dmem, address, count);
        l_phase = PHASE_VOICES;
    }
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

    if (players == 0)
        return false;

    handle_drop();
    ++l_state.task;
    if ((int32_t)(l_state.task - l_last_task) > 0) {
        l_last_task = l_state.task;
        l_task_volumes[l_state.task % VOLUMES_SIZE] = volumes;
    }
    else if (l_last_task - l_state.task < VOLUMES_SIZE)
        volumes = l_task_volumes[l_state.task % VOLUMES_SIZE];

    if (!l_state.on && volumes != FULL_VOLUMES) {
        l_state.on = true;
        l_state.music = l_state.reverb = GAIN_ONE;
        l_state.send = 0;
    }
    l_mixing = l_state.on;
    if (!l_mixing)
        return l_state.outputs != 0;

    l_dram = hle->dram;
    l_stopping = (volumes == FULL_VOLUMES);
    l_music_target = (volumes >> 8 & 0xff) * GAIN_ONE / 100;
    l_reverb_target = (volumes & 0xff) * GAIN_ONE / 100;
    l_send_target = (volumes & EXTERNAL) ? GAIN_ONE : 0;
    l_phase = PHASE_VOICES;
    l_music_voice = false;
    memcpy(l_mix.alist_buffer, hle->alist_buffer, sizeof(l_mix.alist_buffer));
    memset(l_mix.alist_buffer + DMEM_SEND_LEFT, 0, 2 * SUBFRAME);
    find_music(hle, players);
    return true;
}

void naudio_mix_command(struct hle_t* hle, uint32_t w1, uint32_t w2)
{
    enum {
        ADPCM = 1, CLEARBUFF, ENVMIXER, LOADBUFF, RESAMPLE, SAVEBUFF,
        DMEMMOVE = 10, LOADADPCM, MIXER, INTERLEAVE
    };
    unsigned acmd = (w1 >> 24) & 0x7f;

    if (acmd == LOADBUFF || acmd == SAVEBUFF) {
        transfer(hle, acmd == SAVEBUFF, w1, w2);
        return;
    }
    if (!l_mixing)
        return;

    switch (acmd) {
    case CLEARBUFF:
        alist_clear(&l_mix, w1 + DMEM_MAIN, w2 & 0xfff);
        break;

    case LOADADPCM:
        l_music_voice = is_music(w2 & 0xffffff);
        break;

    case ENVMIXER:
        if (l_phase == PHASE_VOICES)
            mix_voice(hle, w1, w2);
        else
            give_up();
        break;

    case ADPCM:
    case RESAMPLE:
        if (l_phase != PHASE_VOICES)
            give_up();
        break;

    case MIXER:
        if (l_phase == PHASE_VOICES)
            split_send();
        l_phase = PHASE_BUSES;
        mix_buses(w1, w2);
        break;

    case DMEMMOVE:
        if (l_phase != PHASE_VOICES)
            alist_move(&l_mix, (w2 >> 16) + DMEM_MAIN, w1 + DMEM_MAIN, ((uint16_t)w2 + 3) & ~3);
        break;

    case INTERLEAVE:
        l_phase = PHASE_OUTPUT;
        alist_interleave(&l_mix, DMEM_MAIN, DMEM_DRY_LEFT, DMEM_DRY_RIGHT, SUBFRAME);
        break;
    }
}

void naudio_mix_rom_opened(void)
{
    clear_delay();
    clear_outputs();
    clear_snapshots();
    for (unsigned i = 0; i < SNAPSHOTS; ++i) {
        free(l_snapshots[i].data);
        l_snapshots[i].data = NULL;
        l_snapshots[i].capacity = 0;
    }
    l_state.on = false;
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
 * sound is set to Mono, 0 if not, as it was if that can't be told. */
EXPORT const void* CALL RmgkGetGameSamples(unsigned int address, unsigned int length, const void** send, int* mono)
{
    static uint32_t samples[LOOKUP_MAX / 4];
    static uint32_t sends[LOOKUP_MAX / 4];
    bool mixed = false;

    *send = NULL;
    handle_drop();
    address &= 0xffffff;
    if (l_state.outputs == 0 || (address & 3) != 0 || length > LOOKUP_MAX || address + length > RAM_END)
        return NULL;

    for (unsigned i = 0; i < OUTPUTS; ++i) {
        const struct output_t* output = &l_outputs[i];
        uint32_t begin = (address > output->address) ? address : output->address;
        uint32_t end = output->address + output->size;
        uint32_t folded[OUTPUT_SIZE / 4];
        const uint8_t* mix;
        const uint8_t* game;

        if (end > address + length)
            end = address + length;
        end &= ~3;
        if (output->size == 0 || begin >= end)
            continue;

        mix = output->mix + (begin - output->address);
        game = output->game + (begin - output->address);
        fold(folded, game, end - begin);
        if (memcmp(game, l_dram + begin, end - begin) == 0) {
            if (memcmp(folded, game, end - begin) != 0)
                *mono = 0;
        }
        else {
            /* Sound set to Mono: the game averages what the RSP made */
            if (memcmp(folded, l_dram + begin, end - begin) != 0)
                continue;
            *mono = 1;
            fold(folded, mix, end - begin);
            mix = (const uint8_t*)folded;
        }

        if (!mixed) {
            memcpy(samples, l_dram + address, length);
            memset(sends, 0, length);
        }
        mixed = true;
        memcpy((uint8_t*)samples + (begin - address), mix, end - begin);
        memcpy((uint8_t*)sends + (begin - address),
               (const uint8_t*)output->send + (begin - output->address), end - begin);
    }
    if (mixed)
        *send = sends;
    return mixed ? samples : NULL;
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
    uint32_t delay, outputs;

    if (atomic_load_explicit(&l_players, memory_order_relaxed) == 0 || buffer == NULL)
        return;

    handle_drop();
    snapshot = find_snapshot(buffer, frame);
    if (snapshot == NULL) {
        snapshot = &l_snapshots[l_next_snapshot];
        l_next_snapshot = (l_next_snapshot + 1) % SNAPSHOTS;
    }
    snapshot->buffer = NULL;

    delay = l_state.delay_end - l_state.delay_begin;
    outputs = (l_state.outputs != 0) ? sizeof(l_outputs) : 0;
    if (snapshot->capacity < 2 * delay + outputs) {
        free(snapshot->data);
        snapshot->capacity = 2 * delay + outputs;
        snapshot->data = malloc(snapshot->capacity);
        if (snapshot->data == NULL) {
            snapshot->capacity = 0;
            return;
        }
    }
    if (delay != 0) {
        memcpy(snapshot->data, l_delay_mix + l_state.delay_begin, delay);
        memcpy(snapshot->data + delay, l_delay_game + l_state.delay_begin, delay);
    }
    if (outputs != 0)
        memcpy(snapshot->data + 2 * delay, l_outputs, outputs);
    snapshot->state = l_state;
    snapshot->buffer = buffer;
    snapshot->frame = frame;
}

/* The rollback state in buffer was loaded. */
EXPORT void CALL RmgkGameSamplesStateLoaded(const void* buffer, int frame)
{
    const struct snapshot_t* snapshot;
    uint32_t delay;

    if (atomic_load_explicit(&l_players, memory_order_relaxed) == 0 || buffer == NULL)
        return;

    handle_drop();
    snapshot = find_snapshot(buffer, frame);
    clear_delay();
    clear_outputs();
    if (snapshot == NULL)
        return;

    l_state = snapshot->state;
    delay = l_state.delay_end - l_state.delay_begin;
    if (delay != 0) {
        memcpy(l_delay_mix + l_state.delay_begin, snapshot->data, delay);
        memcpy(l_delay_game + l_state.delay_begin, snapshot->data + delay, delay);
    }
    if (l_state.outputs != 0)
        memcpy(l_outputs, snapshot->data + 2 * delay, sizeof(l_outputs));
}
