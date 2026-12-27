/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - vector.h                                         *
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

#ifndef VECTOR_H
#define VECTOR_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

#include "arithmetics.h"

/* Eight samples, computed as by the RSP's vector
 * unit. The names are those of the RSP's instructions. */
#ifdef __SSE2__
typedef __m128i vec_t;

static inline vec_t vload(const void* src) { return _mm_loadu_si128((const __m128i*)src); }
static inline void vstore(void* dst, vec_t x) { _mm_storeu_si128((__m128i*)dst, x); }
static inline vec_t vset(int16_t x) { return _mm_set1_epi16(x); }
static inline vec_t vmin(vec_t x, vec_t y) { return _mm_min_epi16(x, y); }
static inline vec_t vmax(vec_t x, vec_t y) { return _mm_max_epi16(x, y); }
static inline vec_t vminu(vec_t x, vec_t y) { return _mm_sub_epi16(x, _mm_subs_epu16(x, y)); }

/* x * y, Q15, rounded */
static inline vec_t vmulf8(vec_t x, vec_t y)
{
    const __m128i high = _mm_mulhi_epi16(x, y);
    const __m128i low = _mm_srli_epi16(_mm_mullo_epi16(x, y), 14);

    return _mm_adds_epi16(_mm_adds_epi16(high, high), _mm_avg_epu16(low, _mm_setzero_si128()));
}

static inline vec_t vadds(vec_t x, vec_t y) { return _mm_adds_epi16(x, y); }

/* vmulf x, y; vmadh add, 1. The product isn't clamped, so -1 * -1 is one more than vmulf8 has. */
static inline vec_t vmulfadd(vec_t x, vec_t y, vec_t add)
{
    const __m128i lowest = _mm_set1_epi16(INT16_MIN);
    const __m128i one = _mm_srli_epi16(_mm_and_si128(_mm_cmpeq_epi16(x, lowest), _mm_cmpeq_epi16(y, lowest)), 15);

    return _mm_adds_epi16(_mm_adds_epi16(add, vmulf8(x, y)), one);
}

/* what vmix wants to know about a gain */
typedef struct { __m128i low, high; } gain_t;

static inline gain_t vgain(vec_t gain)
{
    const __m128i one = _mm_set1_epi16(0x7fff);
    const gain_t g = { _mm_unpacklo_epi16(one, gain), _mm_unpackhi_epi16(one, gain) };

    return g;
}

/* vmulf old, 0x7fff; vmacf src, gain */
static inline vec_t vmix(vec_t old, vec_t src, gain_t gain)
{
    const __m128i round = _mm_set1_epi32(0x4000);
    const __m128i low = _mm_madd_epi16(_mm_unpacklo_epi16(old, src), gain.low);
    const __m128i high = _mm_madd_epi16(_mm_unpackhi_epi16(old, src), gain.high);

    return _mm_packs_epi32(_mm_srai_epi32(_mm_add_epi32(low, round), 15),
                           _mm_srai_epi32(_mm_add_epi32(high, round), 15));
}

static inline bool vsame(vec_t x, vec_t y) { return _mm_movemask_epi8(_mm_cmpeq_epi16(x, y)) == 0xffff; }

static inline vec_t vaddlow(vec_t x, uint32_t y) { return _mm_add_epi16(x, _mm_set1_epi16((int16_t)y)); }

/* vaddc frac, low; vadd value, high */
static inline void vstep(vec_t* value, vec_t* frac, int32_t step)
{
    const __m128i sign = _mm_set1_epi16(INT16_MIN);
    const int16_t high = step >> 16;
    const __m128i sum = _mm_add_epi16(*frac, _mm_set1_epi16((int16_t)step));
    const __m128i carry = _mm_cmpgt_epi16(_mm_xor_si128(*frac, sign), _mm_xor_si128(sum, sign));

    /* the two parts of the sum have the same sign, so only the result saturates */
    *value = _mm_adds_epi16(_mm_adds_epi16(*value, _mm_set1_epi16(high > 0 ? high : 0)),
                            _mm_sub_epi16(_mm_set1_epi16(high > 0 ? 0 : high), carry));
    *frac = sum;
}
#else
typedef struct { int16_t x[8]; } vec_t;

#define VEC_EACH(expr) vec_t r; unsigned k; for (k = 0; k < 8; ++k) r.x[k] = (expr); return r
static inline vec_t vload(const void* src) { vec_t r; memcpy(r.x, src, sizeof(r.x)); return r; }
static inline void vstore(void* dst, vec_t x) { memcpy(dst, x.x, sizeof(x.x)); }
static inline vec_t vset(int16_t x) { VEC_EACH(x); }
static inline vec_t vmin(vec_t x, vec_t y) { VEC_EACH(x.x[k] < y.x[k] ? x.x[k] : y.x[k]); }
static inline vec_t vmax(vec_t x, vec_t y) { VEC_EACH(x.x[k] > y.x[k] ? x.x[k] : y.x[k]); }
static inline vec_t vminu(vec_t x, vec_t y) { VEC_EACH((uint16_t)x.x[k] < (uint16_t)y.x[k] ? x.x[k] : y.x[k]); }

static inline vec_t vaddlow(vec_t x, uint32_t y) { VEC_EACH((int16_t)(x.x[k] + y)); }

/* x * y, Q15, rounded */
static inline vec_t vmulf8(vec_t x, vec_t y) { VEC_EACH(clamp_s16(vmulf(x.x[k], y.x[k]))); }

static inline vec_t vadds(vec_t x, vec_t y) { VEC_EACH(clamp_s16(x.x[k] + y.x[k])); }

/* vmulf x, y; vmadh add, 1 */
static inline vec_t vmulfadd(vec_t x, vec_t y, vec_t add) { VEC_EACH(clamp_s16(vmulf(x.x[k], y.x[k]) + add.x[k])); }

typedef vec_t gain_t;
static inline gain_t vgain(vec_t gain) { return gain; }
static inline bool vsame(vec_t x, vec_t y) { return memcmp(x.x, y.x, sizeof(x.x)) == 0; }

/* vmulf old, 0x7fff; vmacf src, gain */
static inline vec_t vmix(vec_t old, vec_t src, gain_t gain)
{
    VEC_EACH(clamp_s16((old.x[k] * 0x7fff + src.x[k] * gain.x[k] + 0x4000) >> 15));
}

/* vaddc frac, low; vadd value, high */
static inline void vstep(vec_t* value, vec_t* frac, int32_t step)
{
    unsigned k;

    for (k = 0; k < 8; ++k) {
        const uint32_t sum = (uint16_t)frac->x[k] + (step & 0xffff);

        value->x[k] = clamp_s16(value->x[k] + (step >> 16) + (int32_t)(sum >> 16));
        frac->x[k] = (int16_t)sum;
    }
}
#undef VEC_EACH
#endif

#endif
