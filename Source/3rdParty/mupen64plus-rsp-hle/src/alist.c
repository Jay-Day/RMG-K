/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - alist.c                                         *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
 *   Copyright (C) 2009 Richard Goedeken                                   *
 *   Copyright (C) 2002 Hacktarux                                          *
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

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

#include "alist.h"
#include "arithmetics.h"
#include "audio.h"
#include "hle_external.h"
#include "hle_internal.h"
#include "memory.h"
#include "vector.h"

/* The task header, which some of the ucodes use as a part of their buffer. */
enum { DMEM_TASK = 0xfc0 };

/* a voice's volumes, left and right: Q16.16, one for each of 8 samples */
struct envelope_t
{
    vec_t value[2];
    vec_t frac[2];
    int16_t target[2];
    int32_t rate[2];
    int16_t dry;
    int16_t wet;
};

/* local functions */
static void swap(int16_t **a, int16_t **b)
{
    int16_t* tmp = *b;
    *b = *a;
    *a = tmp;
}

static int16_t* sample(struct hle_t* hle, unsigned pos)
{
    return (int16_t*)hle->alist_buffer + ((pos ^ S) & 0x7ff);
}

static uint8_t* alist_u8(struct hle_t* hle, uint16_t dmem)
{
    return (uint8_t*)(hle->alist_buffer + ((dmem ^ S8) & 0xfff));
}

static int16_t* alist_s16(struct hle_t* hle, uint16_t dmem)
{
    return (int16_t*)(hle->alist_buffer + ((dmem ^ S16) & 0xfff));
}

/* count bytes of the list's buffer */
static uint8_t* area(struct hle_t* hle, unsigned dmem, unsigned count)
{
    dmem &= 0xffe;
    return hle->alist_buffer + ((dmem + count > 0x1000) ? 0x1000 - count : dmem);
}

/* v as vmadh and vmadn give it. v: Q16.16 with any number of bits before the point.
 * When the lower 16 of those are what the value is clamped to, cxd4 keeps the fraction. */
static void clamp_volume(int64_t v, int16_t* value, uint16_t* frac)
{
    const int64_t high = v >> 16;

    *value = (high > INT16_MAX) ? INT16_MAX : (high < INT16_MIN) ? INT16_MIN : (int16_t)high;
    *frac = ((int16_t)high == *value) ? (uint16_t)v : (high < 0) ? 0 : 0xffff;
}

/* the first 8 volumes, on the way from volume to volume + change */
static void envelope_start(struct envelope_t* env, unsigned side, int16_t volume, int32_t change)
{
    int16_t value[8];
    uint16_t frac[8];
    unsigned k;

    for (k = 0; k < 8; ++k) {
        const uint32_t part = (k == 7) ? 0xffff : (k + 1) * 0x2000;
        const int64_t step = (int64_t)((part * (change & 0xffff)) >> 16) + (int64_t)part * (change >> 16);

        clamp_volume(((int64_t)volume * 0x10000) + step, &value[k^S], &frac[k^S]);
    }
    env->value[side] = vload(value);
    env->frac[side] = vload(frac);
}

static void envelope_load(struct envelope_t* env, const uint8_t* state)
{
    int16_t p[8];

    env->value[0] = vload(state);
    env->frac[0]  = vload(state + 0x10);
    env->value[1] = vload(state + 0x20);
    env->frac[1]  = vload(state + 0x30);
    memcpy(p, state + 0x40, sizeof(p));

    env->target[0] = p[0^S];
    env->rate[0]   = (int32_t)(((uint32_t)(uint16_t)p[1^S] << 16) | (uint16_t)p[2^S]);
    env->target[1] = p[3^S];
    env->rate[1]   = (int32_t)(((uint32_t)(uint16_t)p[4^S] << 16) | (uint16_t)p[5^S]);
    env->dry       = p[6^S];
    env->wet       = p[7^S];
}

static void envelope_save(const struct envelope_t* env, uint8_t* state)
{
    int16_t p[8];

    p[0^S] = env->target[0];
    p[1^S] = env->rate[0] >> 16;
    p[2^S] = (int16_t)env->rate[0];
    p[3^S] = env->target[1];
    p[4^S] = env->rate[1] >> 16;
    p[5^S] = (int16_t)env->rate[1];
    p[6^S] = env->dry;
    p[7^S] = env->wet;

    vstore(state,        env->value[0]);
    vstore(state + 0x10, env->frac[0]);
    vstore(state + 0x20, env->value[1]);
    vstore(state + 0x30, env->frac[1]);
    memcpy(state + 0x40, p, sizeof(p));
}

/* the input and the buses a voice is mixed into */
struct buses_t
{
    const uint8_t* in;
    uint8_t* bus[4];    /* dry left, dry right, wet left, wet right */
    unsigned n;
};

static struct buses_t get_buses(struct hle_t* hle, bool aux, uint16_t dmemi, const uint16_t dmem[4], unsigned size)
{
    struct buses_t b;
    unsigned k;

    b.in = area(hle, dmemi, size);
    for (k = 0; k < 4; ++k)
        b.bus[k] = area(hle, dmem[k], size);
    b.n = aux ? 4 : 2;
    return b;
}

static inline void envelope_gains(const struct envelope_t* env, unsigned n, gain_t gains[4])
{
    const vec_t dry = vset(env->dry);

    gains[0] = vgain(vmulf8(env->value[0], dry));
    gains[1] = vgain(vmulf8(env->value[1], dry));
    if (n == 4) {
        const vec_t wet = vset(env->wet);

        gains[2] = vgain(vmulf8(env->value[0], wet));
        gains[3] = vgain(vmulf8(env->value[1], wet));
    }
}

/* mixes 8 samples into the buses */
static inline void envelope_mix(const struct buses_t* b, const gain_t gains[4], unsigned pos)
{
    const vec_t in = vload(b->in + pos);
    const vec_t left = vmix(vload(b->bus[0] + pos), in, gains[0]);
    const vec_t right = vmix(vload(b->bus[1] + pos), in, gains[1]);

    if (b->n == 4) {
        const vec_t wet_left = vmix(vload(b->bus[2] + pos), in, gains[2]);
        const vec_t wet_right = vmix(vload(b->bus[3] + pos), in, gains[3]);

        vstore(b->bus[0] + pos, left);
        vstore(b->bus[2] + pos, wet_left);
        vstore(b->bus[1] + pos, right);
        vstore(b->bus[3] + pos, wet_right);
    } else {
        vstore(b->bus[0] + pos, left);
        vstore(b->bus[1] + pos, right);
    }
}

/* global functions */
/* data: which address in DMEM alist_buffer starts at */
void alist_process_at(struct hle_t* hle, uint16_t data, const acmd_callback_t abi[], unsigned int abi_size)
{
    uint32_t w1, w2;
    unsigned int acmd;

    const uint32_t *alist = dram_u32(hle, *dmem_u32(hle, TASK_DATA_PTR));
    const uint32_t *const alist_end = alist + (*dmem_u32(hle, TASK_DATA_SIZE) >> 2);
    uint32_t data_size = align(*dmem_u32(hle, TASK_UCODE_DATA_SIZE), 8);

    /* some lists read what the last one left. DMEM is a part of savestates, alist_buffer isn't */
    memcpy(hle->alist_buffer, hle->dmem + data, sizeof(hle->alist_buffer) - data);
    memset(hle->alist_buffer + sizeof(hle->alist_buffer) - data, 0, data);

    /* the ucode's data is loaded before the list and reaches into its buffers */
    if (data_size > DMEM_TASK)
        data_size = DMEM_TASK;
    if (data_size > data)
        memcpy(hle->alist_buffer, dram_u32(hle, (*dmem_u32(hle, TASK_UCODE_DATA) & ~7) + data), data_size - data);

    while (alist != alist_end) {
        w1 = *(alist++);
        w2 = *(alist++);

        acmd = (w1 >> 24) & 0x7f;

        if (acmd < abi_size)
            (*abi[acmd])(hle, w1, w2);
        else
            HleWarnMessage(hle->user_defined, "Invalid ABI command %u", acmd);
    }

    memcpy(hle->dmem + data, hle->alist_buffer, DMEM_TASK - data);
}

void alist_process(struct hle_t* hle, const acmd_callback_t abi[], unsigned int abi_size)
{
    alist_process_at(hle, 0, abi, abi_size);
}

uint32_t alist_get_address(struct hle_t* hle, uint32_t so, const uint32_t *segments, size_t n)
{
    uint8_t  segment = (so >> 24) & 0x3f;
    uint32_t offset  = (so & 0xffffff);

    if (segment >= n) {
        HleWarnMessage(hle->user_defined, "Invalid segment %u", segment);
        return offset;
    }

    return segments[segment] + offset;
}

void alist_set_address(struct hle_t* hle, uint32_t so, uint32_t *segments, size_t n)
{
    uint8_t  segment = (so >> 24) & 0x3f;
    uint32_t offset  = (so & 0xffffff);

    if (segment >= n) {
        HleWarnMessage(hle->user_defined, "Invalid segment %u", segment);
        return;
    }

    segments[segment] = offset;
}

void alist_clear(struct hle_t* hle, uint16_t dmem, uint16_t count)
{
    while(count != 0) {
        *alist_u8(hle, dmem++) = 0;
        --count;
    }
}

void alist_load(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    /* enforce DMA alignment constraints */
    dmem    &= ~3;
    address &= ~7;
    count = align(count, 8);
    memcpy(hle->alist_buffer + dmem, hle->dram + address, count);
}

void alist_save(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    /* enforce DMA alignment constraints */
    dmem    &= ~3;
    address &= ~7;
    count = align(count, 8);
    memcpy(hle->dram + address, hle->alist_buffer + dmem, count);
    HleDramWrote(hle->user_defined, address, count);
}

void alist_move(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    while (count != 0) {
        *alist_u8(hle, dmemo++) = *alist_u8(hle, dmemi++);
        --count;
    }
}

void alist_copy_every_other_sample(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    while (count != 0) {
        *alist_s16(hle, dmemo) = *alist_s16(hle, dmemi);
        dmemo += 2;
        dmemi += 4;
        --count;
    }
}

void alist_repeat64(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint8_t count)
{
    uint16_t buffer[64];

    memcpy(buffer, hle->alist_buffer + dmemi, 128);

    while(count != 0) {
        memcpy(hle->alist_buffer + dmemo, buffer, 128);
        dmemo += 128;
        --count;
    }
}

void alist_copy_blocks(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t block_size, uint8_t count)
{
    int block_left = count;

    do
    {
        int bytes_left = block_size;

        do
        {
            memcpy(hle->alist_buffer + dmemo, hle->alist_buffer + dmemi, 0x20);
            bytes_left -= 0x20;

            dmemi += 0x20;
            dmemo += 0x20;

        } while(bytes_left > 0);

        --block_left;
    } while(block_left > 0);
}

void alist_interleave(struct hle_t* hle, uint16_t dmemo, uint16_t left, uint16_t right, uint16_t count)
{
    uint16_t       *dst  = (uint16_t*)(hle->alist_buffer + dmemo);
    const uint16_t *srcL = (uint16_t*)(hle->alist_buffer + left);
    const uint16_t *srcR = (uint16_t*)(hle->alist_buffer + right);

    count >>= 2;

    while(count != 0) {
        uint16_t l1 = *(srcL++);
        uint16_t l2 = *(srcL++);
        uint16_t r1 = *(srcR++);
        uint16_t r2 = *(srcR++);

#ifdef M64P_BIG_ENDIAN
        *(dst++) = l1;
        *(dst++) = r1;
        *(dst++) = l2;
        *(dst++) = r2;
#else
        *(dst++) = r2;
        *(dst++) = l2;
        *(dst++) = r1;
        *(dst++) = l1;
#endif
        --count;
    }
}


/* what vcl gives here: volumes are never negative */
static vec_t envelope_limit(const struct envelope_t* env, unsigned side)
{
    const vec_t target = vset(env->target[side]);

    return (env->rate[side] >= 0x10000) ? vminu(env->value[side], target) : vmax(env->value[side], target);
}

/* the next 8 volumes: the last ones, multiplied by the rate */
static void envelope_scale(struct envelope_t* env, unsigned side)
{
    int16_t value[8];
    uint16_t frac[8];
    unsigned k;

    vstore(value, env->value[side]);
    vstore(frac, env->frac[side]);
    for (k = 0; k < 8; ++k)
        clamp_volume(((value[k] * 0x10000 + (int64_t)frac[k]) * env->rate[side]) >> 16, &value[k], &frac[k]);
    env->value[side] = vload(value);
    env->frac[side] = vload(frac);
}

/* exponential: every 8 samples the volume is multiplied by the rate, else the rate is added */
static void envmix_audio(
        struct hle_t* hle,
        bool exponential,
        bool init,
        bool aux,
        uint16_t dmemi, const uint16_t dmem[4], uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    uint8_t* const state = hle->dram + (address & ~7);
    const unsigned size = align((count > 0x1000) ? 0x1000 : (count < 16) ? 16 : count, 16) + ((init && count <= 16) ? 16 : 0);
    const struct buses_t buses = get_buses(hle, aux, dmemi, dmem, size);
    struct envelope_t env;
    gain_t gains[4];
    unsigned pos = 0, side;

    if (init) {
        env.dry = dry;
        env.wet = wet;
        for (side = 0; side < 2; ++side) {
            int32_t change = rate[side];

            env.target[side] = target[side];
            env.rate[side] = rate[side];
            if (exponential) {
                int16_t value;
                uint16_t frac;

                clamp_volume((int64_t)vol[side] * rate[side], &value, &frac);
                change = clamp_s16(value - vol[side]) * 0x10000 + frac;
            }
            envelope_start(&env, side, vol[side], change);
            env.value[side] = envelope_limit(&env, side);
        }
        envelope_gains(&env, buses.n, gains);
        envelope_mix(&buses, gains, pos);
        pos += 16;
    }
    else
        envelope_load(&env, state);

    do {
        for (side = 0; side < 2; ++side) {
            if (exponential)
                envelope_scale(&env, side);
            else
                vstep(&env.value[side], &env.frac[side], env.rate[side]);
            env.value[side] = envelope_limit(&env, side);
        }
        envelope_gains(&env, buses.n, gains);
        envelope_mix(&buses, gains, pos);
        pos += 16;
    } while (pos < size);

    envelope_save(&env, state);
    HleDramWrote(hle->user_defined, address & ~7, 80);
}

void alist_envmix_exp(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    const uint16_t dmem[4] = { dmem_dl, dmem_dr, dmem_wl, dmem_wr };

    envmix_audio(hle, true, init, aux, dmemi, dmem, count, dry, wet, vol, target, rate, address);
}

void alist_envmix_ge(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    const uint16_t dmem[4] = { dmem_dl, dmem_dr, dmem_wl, dmem_wr };

    envmix_audio(hle, false, init, aux, dmemi, dmem, count, dry, wet, vol, target, rate, address);
}

void alist_envmix_lin(
        struct hle_t* hle,
        bool init,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t *dry, int16_t *wet,
        const int16_t *vol,
        int16_t *target,
        int32_t *rate,
        uint32_t address)
{
    const uint16_t dmem[4] = { dmem_dl, dmem_dr, dmem_wl, dmem_wr };
    const struct buses_t buses = get_buses(hle, true, dmemi, dmem, count);
    uint8_t* const state = hle->dram + (address & ~7);
    struct envelope_t env;
    gain_t gains[4];
    unsigned pos, side;
    bool steady = false;

    if (init) {
        env.dry = *dry;
        env.wet = *wet;
        for (side = 0; side < 2; ++side) {
            env.target[side] = target[side];
            env.rate[side] = rate[side];
            envelope_start(&env, side, vol[side], rate[side]);
        }
    }
    else {
        /* the ucode loads it over the settings of the SETVOL commands */
        envelope_load(&env, state);
        *dry = env.dry;
        *wet = env.wet;
        for (side = 0; side < 2; ++side) {
            target[side] = env.target[side];
            rate[side] = env.rate[side];
        }
    }

    for (pos = 0; pos < count; pos += 16) {
        if (!steady) {
            /* a volume that has reached its target stays there */
            steady = true;
            for (side = 0; side < 2; ++side) {
                const vec_t limit = vset(env.target[side]);

                if (pos != 0 || !init)
                    vstep(&env.value[side], &env.frac[side], env.rate[side]);
                env.value[side] = (env.rate[side] < 0) ? vmax(env.value[side], limit) : vmin(env.value[side], limit);
                steady = steady && vsame(env.value[side], limit);
            }
            if (steady) {
                for (side = 0; side < 2; ++side)
                    env.frac[side] = vaddlow(env.frac[side], ((count - 1 - pos) / 16) * (uint32_t)env.rate[side]);
            }
            envelope_gains(&env, 4, gains);
        }
        envelope_mix(&buses, gains, pos);
    }

    envelope_save(&env, state);
    HleDramWrote(hle->user_defined, address & ~7, 80);
}

#ifdef __SSE2__
/* whether all n areas of size bytes are inside alist_buffer, and none overlap */
static bool are_separate(const uint16_t* dmem, size_t n, size_t size)
{
    size_t i, j;

    for (i = 0; i < n; ++i) {
        if (dmem[i] + size > 0x1000)
            return false;
        for (j = 0; j < i; ++j) {
            if (dmem[i] < dmem[j] + size && dmem[j] < dmem[i] + size)
                return false;
        }
    }
    return true;
}

/* (x * y) >> 16, x signed, y unsigned */
static __m128i mulhi_su_x8(__m128i x, __m128i y)
{
    return _mm_sub_epi16(_mm_mulhi_epu16(x, y), _mm_and_si128(_mm_srai_epi16(x, 15), y));
}

static void sample_add_x8(int16_t* dst, __m128i src)
{
    _mm_storeu_si128((__m128i*)dst, _mm_adds_epi16(_mm_loadu_si128((const __m128i*)dst), src));
}
#endif

void alist_envmix_nead(
        struct hle_t* hle,
        bool swap_wet_LR,
        uint16_t dmem_dl,
        uint16_t dmem_dr,
        uint16_t dmem_wl,
        uint16_t dmem_wr,
        uint16_t dmemi,
        unsigned count,
        uint16_t *env_values,
        uint16_t *env_steps,
        const int16_t *xors)
{
    int16_t *in = (int16_t*)(hle->alist_buffer + dmemi);
    int16_t *dl = (int16_t*)(hle->alist_buffer + dmem_dl);
    int16_t *dr = (int16_t*)(hle->alist_buffer + dmem_dr);
    int16_t *wl = (int16_t*)(hle->alist_buffer + dmem_wl);
    int16_t *wr = (int16_t*)(hle->alist_buffer + dmem_wr);

    /* make sure count is a multiple of 8 */
    count = align(count, 8);

    if (swap_wet_LR)
        swap(&wl, &wr);

#ifdef __SSE2__
    const uint16_t dmem[] = { dmemi, dmem_dl, dmem_dr, dmem_wl, dmem_wr };

    if (are_separate(dmem, 5, count * 2)) {
        for (; count != 0; count -= 8) {
            const __m128i src = _mm_loadu_si128((const __m128i*)in);
            const __m128i wet = _mm_set1_epi16(env_values[2]);
            const __m128i l  = _mm_xor_si128(mulhi_su_x8(src, _mm_set1_epi16(env_values[0])), _mm_set1_epi16(xors[0]));
            const __m128i r  = _mm_xor_si128(mulhi_su_x8(src, _mm_set1_epi16(env_values[1])), _mm_set1_epi16(xors[1]));
            const __m128i l2 = _mm_xor_si128(mulhi_su_x8(l, wet), _mm_set1_epi16(xors[2]));
            const __m128i r2 = _mm_xor_si128(mulhi_su_x8(r, wet), _mm_set1_epi16(xors[3]));

            sample_add_x8(dl, l);
            sample_add_x8(dr, r);
            sample_add_x8(wl, l2);
            sample_add_x8(wr, r2);

            env_values[0] += env_steps[0];
            env_values[1] += env_steps[1];
            env_values[2] += env_steps[2];

            dl += 8;
            dr += 8;
            wl += 8;
            wr += 8;
            in += 8;
        }
    }
#endif
    while (count != 0) {
        size_t i;
        for(i = 0; i < 8; ++i) {
            int16_t l  = (((int32_t)in[i^S] * (uint32_t)env_values[0]) >> 16) ^ xors[0];
            int16_t r  = (((int32_t)in[i^S] * (uint32_t)env_values[1]) >> 16) ^ xors[1];
            int16_t l2 = (((int32_t)l * (uint32_t)env_values[2]) >> 16) ^ xors[2];
            int16_t r2 = (((int32_t)r * (uint32_t)env_values[2]) >> 16) ^ xors[3];

            dl[i^S] = clamp_s16(dl[i^S] + l);
            dr[i^S] = clamp_s16(dr[i^S] + r);
            wl[i^S] = clamp_s16(wl[i^S] + l2);
            wr[i^S] = clamp_s16(wr[i^S] + r2);
        }

        env_values[0] += env_steps[0];
        env_values[1] += env_steps[1];
        env_values[2] += env_steps[2];

        dl += 8;
        dr += 8;
        wl += 8;
        wr += 8;
        in += 8;
        count -= 8;
    }
}


void alist_mix(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    const gain_t gains = vgain(vset(gain));
    const unsigned size = align((count > 0x1000) ? 0x1000 : count, 16);
    uint8_t* const dst = area(hle, dmemo, size);
    const uint8_t* const src = area(hle, dmemi, size);
    unsigned pos;

    for (pos = 0; pos < size; pos += 16)
        vstore(dst + pos, vmix(vload(dst + pos), vload(src + pos), gains));
}

void alist_multQ44(struct hle_t* hle, uint16_t dmem, uint16_t count, int8_t gain)
{
    int16_t *dst = (int16_t*)(hle->alist_buffer + dmem);

    count >>= 1;

    while(count != 0) {
        *dst = clamp_s16(*dst * gain >> 4);

        ++dst;
        --count;
    }
}

void alist_add(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    int16_t       *dst = (int16_t*)(hle->alist_buffer + dmemo);
    const int16_t *src = (int16_t*)(hle->alist_buffer + dmemi);

    count >>= 1;

    while(count != 0) {
        *dst = clamp_s16(*dst + *src);

        ++dst;
        ++src;
        --count;
    }
}

#ifdef __SSE2__
/* two samples, each as two halves of its sum. pos: Q16.16 */
static __m128i resample_x2(const int16_t* in, uint32_t* pos, uint32_t pitch)
{
    const uint32_t a = *pos, b = a + pitch;
    __m128i samples = _mm_loadl_epi64((const __m128i*)(in + (a >> 16)));
    __m128i lut = _mm_loadl_epi64((const __m128i*)(RESAMPLE_LUT + ((a & 0xfc00) >> 8)));
    __m128i rest;

    samples = _mm_unpacklo_epi64(samples, _mm_loadl_epi64((const __m128i*)(in + (b >> 16))));
    lut = _mm_unpacklo_epi64(lut, _mm_loadl_epi64((const __m128i*)(RESAMPLE_LUT + ((b & 0xfc00) >> 8))));
    *pos = b + pitch;

    /* The RSP rounds every product. So round them up here, and take away from
     * the sum what is then below the point of each. */
    rest = _mm_and_si128(_mm_add_epi16(_mm_mullo_epi16(samples, lut), _mm_set1_epi16(0x4000)), _mm_set1_epi16(0x7fff));
    return _mm_sub_epi32(_mm_madd_epi16(samples, lut), _mm_madd_epi16(rest, _mm_set1_epi16(1)));
}

static __m128i resample_x4(const int16_t* in, uint32_t* pos, uint32_t pitch)
{
    const __m128 a = _mm_castsi128_ps(resample_x2(in, pos, pitch));
    const __m128 b = _mm_castsi128_ps(resample_x2(in, pos, pitch));
    const __m128i even = _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0)));
    const __m128i odd = _mm_castps_si128(_mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 1, 3, 1)));

    return _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(even, odd), _mm_set1_epi32(4 * 0x4000)), 15);
}

/* swaps the samples of each pair */
static __m128i swap_x8(__m128i x)
{
    return _mm_or_si128(_mm_slli_epi32(x, 16), _mm_srli_epi32(x, 16));
}

/* Resamples count samples, a multiple of 8. false: not possible 8 at a time */
static bool resample_x8(struct hle_t* hle, uint16_t opos, uint16_t* ipos,
        uint16_t count, uint32_t pitch, uint32_t* pitch_accu)
{
    const unsigned begin = *ipos & ~1;
    const unsigned last = *ipos + (unsigned)((*pitch_accu + (uint64_t)pitch * count) >> 16);
    const unsigned end = begin + align(last + 4 - begin, 8);
    uint32_t pos = ((*ipos & 1) << 16) + *pitch_accu;
    int16_t in[0x800];
    int16_t* const samples = (int16_t*)hle->alist_buffer;
    unsigned k;

    if (end > 0x800 || opos + count > 0x800 || (opos & 1) != 0)
        return false;
    /* no result may be written over a sample that is still to be read: behind
     * the samples at the beginning and at the end, it is all the way */
    if ((*ipos < opos || last < opos + count) && begin < opos + count && opos < end)
        return false;

    for (k = begin; k < end; k += 8)
        _mm_storeu_si128((__m128i*)(in + k - begin), swap_x8(_mm_loadu_si128((const __m128i*)(samples + k))));

    for (k = 0; k < count; k += 8) {
        const __m128i first = resample_x4(in, &pos, pitch);
        const __m128i second = resample_x4(in, &pos, pitch);

        _mm_storeu_si128((__m128i*)(samples + opos + k), swap_x8(_mm_packs_epi32(first, second)));
    }

    *ipos = begin + (pos >> 16);
    *pitch_accu = pos & 0xffff;
    return true;
}
#endif

void alist_resample(
        struct hle_t* hle,
        enum resample_abi abi,
        uint8_t flags,
        uint16_t dmem_state,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    uint8_t* const state = hle->alist_buffer + dmem_state;
    const size_t state_size = (abi == RESAMPLE_NAUDIO) ? 16 : 32;
    int16_t last[4];
    uint32_t pitch_accu;
    unsigned k;

    uint16_t ipos = dmemi >> 1;
    uint16_t opos = dmemo >> 1;
    count >>= 1;
    address &= ~7;

    /* the last samples and the position between them */
    if (flags & A_INIT)
        memset(state, 0, 8);
    else
        memcpy(state, hle->dram + address, state_size);

    for (k = 0; k < 4; ++k)
        last[k] = *alist_s16(hle, dmem_state + 2 * k);
    pitch_accu = (flags & A_INIT) ? 0 : (uint16_t)*alist_s16(hle, dmem_state + 8);

    if (abi == RESAMPLE_NEAD && (flags & 0x2)) {
        /* going on at half the rate */
        ipos -= 2;
        *sample(hle, ipos) = last[0];
        *sample(hle, ipos + 1) = last[2];
    }
    else if (abi == RESAMPLE_NEAD && (flags & 0x4)) {
        /* going on at twice the rate */
        ipos -= 8;
        for (k = 0; k < 8; ++k)
            *sample(hle, ipos + k) = last[k >> 1];
    }
    else {
        if (abi == RESAMPLE_AUDIO && (flags & A_OUT)) {
            /* the input goes on where it was left, not at a multiple of 8 samples */
            for (k = 0; k < 8; ++k)
                *sample(hle, ipos - 8 + k) = *alist_s16(hle, dmem_state + 0x10 + 2 * k);
            ipos -= *alist_s16(hle, dmem_state + 0xa) >> 1;
        }
        ipos -= 4;
        for (k = 0; k < 4; ++k)
            *sample(hle, ipos + k) = last[k];
    }

#ifdef __SSE2__
    if (resample_x8(hle, opos, &ipos, count & ~7, pitch, &pitch_accu)) {
        opos += count & ~7;
        count &= 7;
    }
#endif
    while (count != 0) {
        const int16_t* lut = RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8);

        *sample(hle, opos++) = clamp_s16(
            vmulf(*sample(hle, ipos    ), lut[0]) +
            vmulf(*sample(hle, ipos + 1), lut[1]) +
            vmulf(*sample(hle, ipos + 2), lut[2]) +
            vmulf(*sample(hle, ipos + 3), lut[3]));

        pitch_accu += pitch;
        ipos += (pitch_accu >> 16);
        pitch_accu &= 0xffff;
        --count;
    }

    for (k = 0; k < 4; ++k)
        *alist_s16(hle, dmem_state + 2 * k) = *sample(hle, ipos + k);
    *alist_s16(hle, dmem_state + 8) = (int16_t)pitch_accu;

    if (abi == RESAMPLE_AUDIO) {
        /* the samples after them, from a multiple of 8 samples on */
        const unsigned past = (ipos + 4 - (dmemi >> 1)) & 7;

        ipos += 4 - past;
        *alist_s16(hle, dmem_state + 0xa) = 2 * ((8 - past) & 7);
        for (k = 0; k < 8; ++k)
            *alist_s16(hle, dmem_state + 0x10 + 2 * k) = *sample(hle, ipos + k);
    }
    memcpy(hle->dram + address, state, state_size);
    HleDramWrote(hle->user_defined, address, state_size);
}

void alist_resample_zoh(
        struct hle_t* hle,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,
        uint32_t pitch_accu)
{
    uint16_t ipos = dmemi >> 1;
    uint16_t opos = dmemo >> 1;
    count >>= 1;

    while(count != 0) {

        *sample(hle, opos++) = *sample(hle, ipos);

        pitch_accu += pitch;
        ipos += (pitch_accu >> 16);
        pitch_accu &= 0xffff;
        --count;
    }
}

typedef unsigned int (*adpcm_predict_frame_t)(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale);

static unsigned int adpcm_predict_frame_4bits(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale)
{
    unsigned int i;
    unsigned int rshift = (scale < 12) ? 12 - scale : 0;

#ifdef __SSE2__
    uint64_t bytes = 0;
    __m128i high, low;

    for(i = 0; i < 8; ++i)
        bytes |= (uint64_t)*alist_u8(hle, dmemi++) << (8 * i);

    high = _mm_unpacklo_epi8(_mm_setzero_si128(), _mm_loadl_epi64((const __m128i*)&bytes));
    low = _mm_sra_epi16(_mm_slli_epi16(high, 4), _mm_cvtsi32_si128(rshift));
    high = _mm_sra_epi16(_mm_and_si128(high, _mm_set1_epi16((int16_t)0xf000)), _mm_cvtsi32_si128(rshift));
    _mm_storeu_si128((__m128i*)dst, _mm_unpacklo_epi16(high, low));
    _mm_storeu_si128((__m128i*)(dst + 8), _mm_unpackhi_epi16(high, low));
#else
    for(i = 0; i < 8; ++i) {
        uint8_t byte = *alist_u8(hle, dmemi++);

        *(dst++) = adpcm_predict_sample(byte, 0xf0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0f, 12, rshift);
    }
#endif

    return 8;
}

static unsigned int adpcm_predict_frame_2bits(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale)
{
    unsigned int i;
    unsigned int rshift = (scale < 14) ? 14 - scale : 0;

    for(i = 0; i < 4; ++i) {
        uint8_t byte = *alist_u8(hle, dmemi++);

        *(dst++) = adpcm_predict_sample(byte, 0xc0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x30, 10, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0c, 12, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x03, 14, rshift);
    }

    return 4;
}

void alist_adpcm(
        struct hle_t* hle,
        bool init,
        bool loop,
        bool two_bit_per_sample,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        const int16_t* codebook,
        uint32_t loop_address,
        uint32_t last_frame_address)
{
    int16_t last_frame[16];
    size_t i;

    adpcm_predict_frame_t predict_frame = (two_bit_per_sample)
        ? adpcm_predict_frame_2bits
        : adpcm_predict_frame_4bits;

    assert((count & 0x1f) == 0);

    if (init)
        memset(last_frame, 0, 16*sizeof(last_frame[0]));
    else
        dram_load_u16(hle, (uint16_t*)last_frame, (loop) ? loop_address : last_frame_address, 16);

    for(i = 0; i < 16; ++i, dmemo += 2)
        *alist_s16(hle, dmemo) = last_frame[i];

    while (count != 0) {
        int16_t frame[16];
        uint8_t code = *alist_u8(hle, dmemi++);
        unsigned char scale = (code & 0xf0) >> 4;
        const int16_t* const cb_entry = codebook + ((code & 0xf) << 4);

        dmemi += predict_frame(hle, frame, dmemi, scale);

        adpcm_compute_residuals(last_frame    , frame    , cb_entry, last_frame + 14, 8);
        adpcm_compute_residuals(last_frame + 8, frame + 8, cb_entry, last_frame + 6 , 8);

        for(i = 0; i < 16; ++i, dmemo += 2)
            *alist_s16(hle, dmemo) = last_frame[i];

        count -= 32;
    }

    dram_store_u16(hle, (uint16_t*)last_frame, last_frame_address, 16);
}


void alist_filter_setup(struct hle_t* hle, uint16_t dmem, uint32_t address)
{
    memset(hle->alist_buffer + dmem, 0, 0x30);
    alist_load(hle, dmem + 0x10, address, 16);
}

void alist_filter(
        struct hle_t* hle,
        bool init,
        bool smooth,
        uint16_t dmem_state,
        uint16_t dmem_lut,
        uint16_t dmem,
        uint16_t count,
        uint32_t address)
{
    /* the last 8 samples of the input, then those of the block */
    int16_t in[16];
    int16_t lut[8];
    int32_t sum = 0;
    int k, n;
    const uint16_t state_size = smooth ? 32 : 16;

    if (init)
        memset(hle->alist_buffer + dmem_state, 0, state_size);
    else
        alist_load(hle, dmem_state, address, state_size);

    dmem_lut += 0x10;
    if (smooth) {
        /* halfway from the coefficients used last to the new ones */
        for (k = 0; k < 16; k += 2) {
            int16_t* const last = alist_s16(hle, dmem_state + 0x10 + k);
            int16_t* const next = alist_s16(hle, dmem_lut + k);

            *last = *next = (*last + *next + 1) >> 1;
        }
    }

    for (k = 0; k < 8; ++k) {
        lut[7 - k] = *alist_s16(hle, dmem_lut + 2 * k);
        sum += abs(lut[7 - k]);
        in[8 + k] = *alist_s16(hle, dmem_state + 2 * k);
    }

    do {
        int16_t out[8];

        memcpy(in, in + 8, 8 * sizeof(in[0]));
        for (k = 0; k < 8; ++k)
            in[8 + k] = *alist_s16(hle, dmem + 2 * k);

        if (sum < 0x10000 - 1) {
#ifdef __SSE2__
            __m128i low = _mm_set1_epi32(0x4000);
            __m128i high = low;

            for (k = 0; k < 8; k += 2) {
                const __m128i pair = _mm_unpacklo_epi16(_mm_set1_epi16(lut[k]), _mm_set1_epi16(lut[k + 1]));
                const __m128i x = vload(in + 1 + k);
                const __m128i y = vload(in + 2 + k);

                low = _mm_add_epi32(low, _mm_madd_epi16(_mm_unpacklo_epi16(x, y), pair));
                high = _mm_add_epi32(high, _mm_madd_epi16(_mm_unpackhi_epi16(x, y), pair));
            }
            vstore(out, _mm_packs_epi32(_mm_srai_epi32(low, 15), _mm_srai_epi32(high, 15)));
#else
            for (n = 0; n < 8; ++n) {
                int32_t accu = 0x4000;

                for (k = 0; k < 8; ++k)
                    accu += in[n + 1 + k] * lut[k];
                out[n] = clamp_s16(accu >> 15);
            }
#endif
        } else {
            for (n = 0; n < 8; ++n) {
                int64_t accu = 0x4000;

                for (k = 0; k < 8; ++k)
                    accu += in[n + 1 + k] * lut[k];
                accu >>= 15;
                out[n] = clamp_s16((accu > INT16_MAX) ? INT16_MAX : (accu < INT16_MIN) ? INT16_MIN : (int32_t)accu);
            }
        }

        for (k = 0; k < 8; ++k)
            *alist_s16(hle, dmem + 2 * k) = out[k];
        dmem += 16;
        count = (count > 16) ? count - 16 : 0;
    } while (count != 0);

    for (k = 0; k < 8; ++k)
        *alist_s16(hle, dmem_state + 2 * k) = in[8 + k];
    alist_save(hle, dmem_state, address, state_size);
}

void alist_polef(
        struct hle_t* hle,
        bool init,
        uint16_t dmem_state,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint16_t gain,
        int16_t* table,
        uint32_t address)
{
    int16_t *dst = (int16_t*)(hle->alist_buffer + dmemo);

    const int16_t* const h1 = table;
          int16_t* const h2 = table + 8;

    unsigned i;
    int16_t l1, l2;
    int16_t h2_before[8];

    count = align(count, 16);

    if (dmem_state != 0) {
        /* the ucode clears only the first half and starts from the second one */
        uint32_t* state = (uint32_t*)(hle->alist_buffer + dmem_state);

        state[0] = 0;
        if (!init)
            dram_load_u32(hle, state, address, 2);
        l1 = *alist_s16(hle, dmem_state + 4);
        l2 = *alist_s16(hle, dmem_state + 6);
    }
    else if (init) {
        l1 = 0;
        l2 = 0;
    }
    else {
        l1 = *dram_u16(hle, address + 4);
        l2 = *dram_u16(hle, address + 6);
    }

    for(i = 0; i < 8; ++i) {
        h2_before[i] = h2[i];
        h2[i] = (((int32_t)h2[i] * gain) >> 14);
    }

    do
    {
        int16_t frame[8];

        for(i = 0; i < 8; ++i, dmemi += 2)
            frame[i] = *alist_s16(hle, dmemi);

        for(i = 0; i < 8; ++i) {
            int32_t accu = frame[i] * gain;
            accu += h1[i]*l1 + h2_before[i]*l2 + rdot(i, h2, frame);
            dst[i^S] = clamp_s16(accu >> 14);
        }

        l1 = dst[6^S];
        l2 = dst[7^S];

        dst += 8;
        count -= 16;
    } while (count != 0);

    dram_store_u32(hle, (uint32_t*)(dst - 4), address, 2);
}

void alist_iirf(
        struct hle_t* hle,
        bool init,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        int16_t* table,
        uint32_t address)
{
    int16_t *dst = (int16_t*)(hle->alist_buffer + dmemo);
    int32_t i, prev;
    int16_t frame[8];
    int16_t ibuf[4];
    uint16_t index = 7;


    count = align(count, 16);

    if(init)
    {
        for(i = 0; i < 8; ++i)
            frame[i] = 0;
        ibuf[1] = 0;
        ibuf[2] = 0;
    }
    else
    {
        frame[6] = *dram_u16(hle, address + 4);
        frame[7] = *dram_u16(hle, address + 6);
        ibuf[1] = (int16_t)*dram_u16(hle, address + 8);
        ibuf[2] = (int16_t)*dram_u16(hle, address + 10);
    }

    prev = vmulf(table[9], frame[6]) * 2;
    do
    {
        for(i = 0; i < 8; ++i)
        {
            int32_t accu;
            ibuf[index&3] = *alist_s16(hle, dmemi);

            accu = prev + vmulf(table[0], ibuf[index&3]) + vmulf(table[1], ibuf[(index-1)&3]) + vmulf(table[0], ibuf[(index-2)&3]);
            accu += vmulf(table[8], frame[index]) * 2;
            prev = vmulf(table[9], frame[index]) * 2;
            dst[i^S] = frame[i] = accu;

            index=(index+1)&7;
            dmemi += 2;
        }
        dst += 8;
        count -= 0x10;
    } while (count > 0);

    dram_store_u16(hle, (uint16_t*)&frame[6], address + 4, 2);
    dram_store_u16(hle, (uint16_t*)&ibuf[(index-2)&3], address+8, 1);
    dram_store_u16(hle, (uint16_t*)&ibuf[(index-1)&3], address+10, 1);
}

/* Perform a clamped gain, then attenuate it back by an amount */
void alist_overload(struct hle_t* hle, uint16_t dmem, int16_t count, int16_t gain, uint16_t attenuation)
{
    int16_t accu;
    int16_t * sample = (int16_t*)(hle->alist_buffer + dmem);

    while (count != 0)
    {
        accu = clamp_s16(*sample * gain);
        *sample = (accu * attenuation) >> 16;
        sample++;
        count --;
    }
}
