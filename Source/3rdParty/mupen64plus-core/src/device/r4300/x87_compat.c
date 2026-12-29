/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - x87_compat.c                                            *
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

/* See x87_compat.h. Tests/x87_compat_test.c compares every function here with
 * the x87 unit itself, on an x86-64 machine. */

#include "x87_compat.h"

#include <string.h>

typedef unsigned __int128 x87c_u128;

enum { RC_NEAREST = 0, RC_ZERO = 1, RC_UP = 2, RC_DOWN = 3 };
enum { CLS_ZERO, CLS_FINITE, CLS_INF, CLS_NAN };

#define SIG_TOP   UINT64_C(0x8000000000000000) /* the integer bit of a significand */
#define SIG_QUIET UINT64_C(0x4000000000000000) /* a NaN's quiet bit */

/* A number as the x87 unit holds it: (sig / 2^63) * 2^e, sig's top bit set.
 * A NaN keeps its payload in sig and whether it was a signalling one. */
struct x87c_num
{
    int cls;
    int sign;
    int snan;
    int e;
    uint64_t sig;
};

/* single and double */
struct x87c_format
{
    int p;    /* bits of precision */
    int emin; /* lowest exponent of a normal number */
    int emax;
};

static const struct x87c_format FMT_S = { 24, -126, 127 };
static const struct x87c_format FMT_D = { 53, -1022, 1023 };

static int clz64(uint64_t v)
{
    return __builtin_clzll(v);
}

static int clz128(x87c_u128 v)
{
    const uint64_t hi = (uint64_t)(v >> 64);
    return hi != 0 ? clz64(hi) : 64 + clz64((uint64_t)v);
}

/* ---- to and from bit patterns ------------------------------------------ */

static struct x87c_num unpack(uint64_t bits, const struct x87c_format* f)
{
    const int total = f->p + (f == &FMT_S ? 8 : 11); /* 32 or 64 */
    const uint64_t frac_mask = (UINT64_C(1) << (f->p - 1)) - 1;
    const uint64_t frac = bits & frac_mask;
    const int exp_field = (int)((bits >> (f->p - 1)) & (uint64_t)(2 * f->emax + 1));
    struct x87c_num n;

    n.sign = (int)((bits >> (total - 1)) & 1);
    n.snan = 0;
    n.e = 0;
    n.sig = 0;

    if (exp_field == 2 * f->emax + 1)
    {
        if (frac != 0)
        {
            n.cls = CLS_NAN;
            n.sig = SIG_TOP | (frac << (64 - f->p));
            n.snan = (n.sig & SIG_QUIET) == 0;
        }
        else
        {
            n.cls = CLS_INF;
        }
    }
    else if (exp_field == 0)
    {
        if (frac != 0)
        {
            /* a subnormal: frac * 2^(emin - (p - 1)) */
            const int lz = clz64(frac);
            n.cls = CLS_FINITE;
            n.sig = frac << lz;
            n.e = 63 - lz + f->emin - (f->p - 1);
        }
        else
        {
            n.cls = CLS_ZERO;
        }
    }
    else
    {
        n.cls = CLS_FINITE;
        n.sig = SIG_TOP | (frac << (64 - f->p));
        n.e = exp_field - f->emax;
    }
    return n;
}

/* -1, 0 or 1: the bits a shift drops are less than, exactly or more than half
 * of the last bit kept. *nonzero says whether any were set. */
static int dropped(uint64_t sig, int shift, uint64_t* kept, int* nonzero)
{
    if (shift <= 0)
    {
        *kept = sig;
        *nonzero = 0;
        return -1;
    }
    if (shift >= 65)
    {
        *kept = 0;
        *nonzero = sig != 0;
        return -1;
    }
    if (shift == 64)
    {
        *kept = 0;
        *nonzero = sig != 0;
        return sig > SIG_TOP ? 1 : (sig == SIG_TOP ? 0 : -1);
    }
    {
        const uint64_t rem = sig & ((UINT64_C(1) << shift) - 1);
        const uint64_t half = UINT64_C(1) << (shift - 1);
        *kept = sig >> shift;
        *nonzero = rem != 0;
        return rem > half ? 1 : (rem == half ? 0 : -1);
    }
}

static int rounds_up(unsigned int rc, int sign, int half, int nonzero, int odd)
{
    switch (rc)
    {
    case RC_NEAREST: return half > 0 || (half == 0 && odd);
    case RC_UP:      return !sign && nonzero;
    case RC_DOWN:    return sign && nonzero;
    default:         return 0;
    }
}

/* The store: an x87 number rounded once more, into a single or a double. */
static uint64_t pack(const struct x87c_num* n, unsigned int rc, const struct x87c_format* f)
{
    const int total = f->p + (f == &FMT_S ? 8 : 11);
    const uint64_t sign_bit = (uint64_t)n->sign << (total - 1);
    const uint64_t exp_all = (uint64_t)(2 * f->emax + 1) << (f->p - 1);
    const uint64_t frac_mask = (UINT64_C(1) << (f->p - 1)) - 1;
    uint64_t m;
    int e = n->e;
    int half, nonzero;
    int shift;

    switch (n->cls)
    {
    case CLS_ZERO:
        return sign_bit;
    case CLS_INF:
        return sign_bit | exp_all;
    case CLS_NAN:
        /* the top of the payload, always quiet by now */
        return sign_bit | exp_all | ((n->sig >> (64 - f->p)) & frac_mask);
    default:
        break;
    }

    shift = 64 - f->p;
    if (e < f->emin)
    {
        shift += f->emin - e;
    }
    half = dropped(n->sig, shift, &m, &nonzero);
    if (rounds_up(rc, n->sign, half, nonzero, (int)(m & 1)))
    {
        m++;
    }

    if (e < f->emin)
    {
        /* a subnormal, or the smallest normal number when it rounded up to it:
         * the bit above the fraction is then the exponent field's 1 */
        return sign_bit | m;
    }
    if (m == (UINT64_C(1) << f->p))
    {
        m >>= 1;
        e++;
    }
    if (e > f->emax)
    {
        /* too large: infinity, or the largest number when rounding away from it */
        const int to_inf = rc == RC_NEAREST || (rc == RC_UP && !n->sign) || (rc == RC_DOWN && n->sign);
        return to_inf ? (sign_bit | exp_all) : (sign_bit | (exp_all - 1));
    }
    return sign_bit | ((uint64_t)(e + f->emax) << (f->p - 1)) | (m & frac_mask);
}

/* ---- the x87 unit's own rounding, to 64 bits --------------------------- */

/* s is the exact result with its top bit at bit 127, which stands for 2^e;
 * sticky says that the exact result has more below s. */
static void round_to_64(struct x87c_num* r, x87c_u128 s, int sticky, int e, unsigned int rc)
{
    uint64_t hi = (uint64_t)(s >> 64);
    const uint64_t lo = (uint64_t)s;
    int half;

    if (lo > SIG_TOP || (lo == SIG_TOP && sticky))
        half = 1;
    else if (lo == SIG_TOP)
        half = 0;
    else
        half = -1;

    if (rounds_up(rc, r->sign, half, lo != 0 || sticky, (int)(hi & 1)))
    {
        hi++;
        if (hi == 0)
        {
            hi = SIG_TOP;
            e++;
        }
    }
    r->cls = CLS_FINITE;
    r->sig = hi;
    r->e = e;
}

/* ---- NaNs --------------------------------------------------------------- */

static struct x87c_num default_nan(void)
{
    struct x87c_num n;
    n.cls = CLS_NAN;
    n.sign = 1;
    n.snan = 0;
    n.e = 0;
    n.sig = SIG_TOP | SIG_QUIET;
    return n;
}

static struct x87c_num quieted(struct x87c_num n)
{
    n.sig |= SIG_QUIET;
    n.snan = 0;
    return n;
}

/* The NaN of an instruction with two operands, at least one of them a NaN.
 * a is the one loaded first, which made it quiet. */
static struct x87c_num nan_of_two(const struct x87c_num* a, const struct x87c_num* b)
{
    if (a->cls != CLS_NAN)
    {
        return quieted(*b);
    }
    if (b->cls != CLS_NAN)
    {
        return quieted(*a);
    }
    /* a quiet one wins over a signalling one */
    if (!a->snan && b->snan)
    {
        return quieted(*a);
    }
    if (a->snan && !b->snan)
    {
        return quieted(*b);
    }
    /* then the larger payload, then the positive one */
    {
        const uint64_t as = a->sig | SIG_QUIET, bs = b->sig | SIG_QUIET;
        if (as != bs)
        {
            return quieted(as > bs ? *a : *b);
        }
        return quieted(a->sign < b->sign ? *a : *b);
    }
}

/* ---- arithmetic ---------------------------------------------------------- */

static struct x87c_num make(int cls, int sign)
{
    struct x87c_num n;
    n.cls = cls;
    n.sign = sign;
    n.snan = 0;
    n.e = 0;
    n.sig = 0;
    return n;
}

static struct x87c_num add(const struct x87c_num* a, const struct x87c_num* b, int b_sign, unsigned int rc)
{
    struct x87c_num r;
    x87c_u128 big, small, s;
    int e, d, sticky = 0, lz;

    if (a->cls == CLS_INF || b->cls == CLS_INF)
    {
        if (a->cls == CLS_INF && b->cls == CLS_INF && a->sign != b_sign)
        {
            return default_nan();
        }
        return make(CLS_INF, a->cls == CLS_INF ? a->sign : b_sign);
    }
    if (a->cls == CLS_ZERO && b->cls == CLS_ZERO)
    {
        /* the same sign keeps it; +0 and -0 give +0, or -0 when rounding down */
        return make(CLS_ZERO, a->sign == b_sign ? a->sign : rc == RC_DOWN);
    }
    if (a->cls == CLS_ZERO)
    {
        r = *b;
        r.sign = b_sign;
        return r;
    }
    if (b->cls == CLS_ZERO)
    {
        return *a;
    }

    /* the larger exponent first, both with their top bit at bit 126 */
    if (a->e > b->e || (a->e == b->e && a->sig >= b->sig))
    {
        big = (x87c_u128)a->sig << 63;
        small = (x87c_u128)b->sig << 63;
        e = a->e;
        d = a->e - b->e;
        r.sign = a->sign;
    }
    else
    {
        big = (x87c_u128)b->sig << 63;
        small = (x87c_u128)a->sig << 63;
        e = b->e;
        d = b->e - a->e;
        r.sign = b_sign;
    }
    r.snan = 0;

    if (d >= 128)
    {
        small = 0;
        sticky = 1;
    }
    else if (d > 0)
    {
        const x87c_u128 shifted = small >> d;
        sticky = (shifted << d) != small;
        small = shifted;
    }

    if (a->sign == b_sign)
    {
        s = big + small;
    }
    else
    {
        s = big - small;
        if (sticky)
        {
            /* the exact difference lies just below s */
            s -= 1;
        }
        else if (s == 0)
        {
            return make(CLS_ZERO, rc == RC_DOWN);
        }
    }

    /* bit 126 stood for 2^e */
    lz = clz128(s);
    round_to_64(&r, s << lz, sticky, e + 1 - lz, rc);
    return r;
}

static struct x87c_num mul(const struct x87c_num* a, const struct x87c_num* b, unsigned int rc)
{
    struct x87c_num r;
    x87c_u128 s;
    int lz;

    r = make(CLS_ZERO, a->sign ^ b->sign);
    if (a->cls == CLS_INF || b->cls == CLS_INF)
    {
        if (a->cls == CLS_ZERO || b->cls == CLS_ZERO)
        {
            return default_nan();
        }
        r.cls = CLS_INF;
        return r;
    }
    if (a->cls == CLS_ZERO || b->cls == CLS_ZERO)
    {
        return r;
    }

    s = (x87c_u128)a->sig * b->sig; /* its top bit is bit 127 or 126 */
    lz = clz128(s);
    round_to_64(&r, s << lz, 0, a->e + b->e + 1 - lz, rc);
    return r;
}

static struct x87c_num divide(const struct x87c_num* a, const struct x87c_num* b, unsigned int rc)
{
    struct x87c_num r;
    x87c_u128 n, q;
    uint64_t ma, mb;
    int lz;

    r = make(CLS_ZERO, a->sign ^ b->sign);
    if (a->cls == CLS_INF)
    {
        if (b->cls == CLS_INF)
        {
            return default_nan();
        }
        r.cls = CLS_INF;
        return r;
    }
    if (b->cls == CLS_INF)
    {
        return r;
    }
    if (b->cls == CLS_ZERO)
    {
        if (a->cls == CLS_ZERO)
        {
            return default_nan();
        }
        r.cls = CLS_INF;
        return r;
    }
    if (a->cls == CLS_ZERO)
    {
        return r;
    }

    /* operands come from doubles at most: 53 bits each. The quotient of the
     * two as whole numbers, with 75 bits after the point. */
    ma = a->sig >> 11;
    mb = b->sig >> 11;
    n = (x87c_u128)ma << 75;
    q = n / mb;
    lz = clz128(q);
    round_to_64(&r, q << lz, q * mb != n, a->e - b->e + 52 - lz, rc);
    return r;
}

static struct x87c_num square_root(const struct x87c_num* a, unsigned int rc)
{
    struct x87c_num r;
    x87c_u128 n, rem, root, bit;
    int scale, up;

    if (a->cls == CLS_ZERO)
    {
        return *a;
    }
    if (a->sign)
    {
        return default_nan();
    }
    if (a->cls == CLS_INF)
    {
        return *a;
    }

    /* a = m * 2^(e - 52), m of 53 bits. n = m * 2^74 or 2^75, whichever
     * leaves an even power of two, so that n is between 2^126 and 2^128
     * and its root has exactly 64 bits. */
    scale = (a->e & 1) ? 75 : 74;
    n = (x87c_u128)(a->sig >> 11) << scale;

    root = 0;
    rem = n;
    for (bit = (x87c_u128)1 << 126; bit != 0; bit >>= 2)
    {
        const x87c_u128 trial = root + bit;
        root >>= 1;
        if (rem >= trial)
        {
            rem -= trial;
            root += bit;
        }
    }

    /* n is whole, so it never lies exactly halfway between two roots */
    r = make(CLS_FINITE, 0);
    r.sig = (uint64_t)root;
    r.e = 63 + (a->e - 52 - scale) / 2;
    up = rc == RC_NEAREST ? rem > root : (rc == RC_UP ? rem != 0 : 0);
    if (up)
    {
        r.sig++;
        if (r.sig == 0)
        {
            r.sig = SIG_TOP;
            r.e++;
        }
    }
    return r;
}

static struct x87c_num arith(unsigned int op, unsigned int rc, const struct x87c_num* a, const struct x87c_num* b)
{
    struct x87c_num r;

    switch (op)
    {
    case X87C_ADD:
    case X87C_SUB:
    case X87C_MUL:
    case X87C_DIV:
        if (a->cls == CLS_NAN || b->cls == CLS_NAN)
        {
            /* the first operand was loaded before the instruction ran */
            struct x87c_num loaded = *a;
            loaded.snan = 0;
            return nan_of_two(&loaded, b);
        }
        if (op == X87C_ADD) return add(a, b, b->sign, rc);
        if (op == X87C_SUB) return add(a, b, !b->sign, rc);
        if (op == X87C_MUL) return mul(a, b, rc);
        return divide(a, b, rc);
    case X87C_SQRT:
        if (a->cls == CLS_NAN)
        {
            return quieted(*a);
        }
        return square_root(a, rc);
    default:
        /* abs, mov and neg: a load, which makes a NaN quiet, and the sign */
        r = a->cls == CLS_NAN ? quieted(*a) : *a;
        if (op == X87C_ABS) r.sign = 0;
        if (op == X87C_NEG) r.sign = !r.sign;
        return r;
    }
}

/* An operand or result the processor's own single precision arithmetic gets
 * right whatever its mode for tiny numbers is: a normal number. */
static int plain_s(uint32_t bits)
{
    const uint32_t exp_field = (bits >> 23) & 0xff;
    return exp_field != 0 && exp_field != 0xff;
}

void x87c_arith_s(unsigned int op, unsigned int rc, const uint32_t* a, const uint32_t* b, uint32_t* dst)
{
    const uint32_t abits = *a;
    const uint32_t bbits = op <= X87C_DIV ? *b : 0;
    struct x87c_num na, nb, r;

    /* abs, mov and neg only touch the sign, unless a NaN has to turn quiet */
    if (op >= X87C_ABS && (abits & UINT32_C(0x7fffffff)) <= UINT32_C(0x7f800000))
    {
        *dst = op == X87C_ABS ? (abits & UINT32_C(0x7fffffff))
             : op == X87C_NEG ? (abits ^ UINT32_C(0x80000000))
             : abits;
        return;
    }

    /* Nearly every operation: normal numbers in and out, rounding to nearest.
     * 64 bits in between are enough for the second rounding never to change
     * a single precision result, so the processor's own is the same. */
    if (rc == RC_NEAREST && op <= X87C_DIV && plain_s(abits) && plain_s(bbits))
    {
        float fa, fb, fr;
        uint32_t rbits;
        memcpy(&fa, &abits, sizeof(fa));
        memcpy(&fb, &bbits, sizeof(fb));
        switch (op)
        {
        case X87C_ADD: fr = fa + fb; break;
        case X87C_SUB: fr = fa - fb; break;
        case X87C_MUL: fr = fa * fb; break;
        default:       fr = fa / fb; break;
        }
        memcpy(&rbits, &fr, sizeof(rbits));
        /* x - x is an exact zero; a product or quotient that comes out as
         * zero was too small, and goes the long way like other tiny results */
        if (plain_s(rbits) || ((rbits << 1) == 0 && op <= X87C_SUB))
        {
            *dst = rbits;
            return;
        }
    }
    else if (rc == RC_NEAREST && op == X87C_SQRT && plain_s(abits) && (abits >> 31) == 0)
    {
        /* the root of a normal number is one too */
        float fa, fr;
        memcpy(&fa, &abits, sizeof(fa));
        fr = __builtin_sqrtf(fa);
        memcpy(dst, &fr, sizeof(fr));
        return;
    }

    na = unpack(abits, &FMT_S);
    nb = unpack(bbits, &FMT_S);
    r = arith(op, rc, &na, &nb);
    *dst = (uint32_t)pack(&r, rc, &FMT_S);
}

void x87c_arith_d(unsigned int op, unsigned int rc, const uint64_t* a, const uint64_t* b, uint64_t* dst)
{
    const uint64_t abits = *a;
    const uint64_t bbits = op <= X87C_DIV ? *b : 0;
    struct x87c_num na, nb, r;

    if (op >= X87C_ABS && (abits & UINT64_C(0x7fffffffffffffff)) <= UINT64_C(0x7ff0000000000000))
    {
        *dst = op == X87C_ABS ? (abits & UINT64_C(0x7fffffffffffffff))
             : op == X87C_NEG ? (abits ^ UINT64_C(0x8000000000000000))
             : abits;
        return;
    }

    /* The rest always goes the long way: it is where x87 rounds twice. */
    na = unpack(abits, &FMT_D);
    nb = unpack(bbits, &FMT_D);
    r = arith(op, rc, &na, &nb);
    *dst = pack(&r, rc, &FMT_D);
}

/* ---- conversions --------------------------------------------------------- */

static struct x87c_num from_int(int64_t value)
{
    struct x87c_num n = make(CLS_ZERO, value < 0);
    const uint64_t magnitude = value < 0 ? UINT64_C(0) - (uint64_t)value : (uint64_t)value;

    if (magnitude != 0)
    {
        const int lz = clz64(magnitude);
        n.cls = CLS_FINITE;
        n.sig = magnitude << lz;
        n.e = 63 - lz;
    }
    return n;
}

/* To a whole number of 32 or 64 bits. One that doesn't fit, an infinity and a
 * NaN all give the "integer indefinite", the lowest number there is. */
static uint64_t to_int(const struct x87c_num* n, unsigned int rc, int bits)
{
    const uint64_t indefinite = UINT64_C(1) << (bits - 1);
    uint64_t m;
    int half, nonzero;

    if (n->cls == CLS_ZERO)
    {
        return 0;
    }
    if (n->cls != CLS_FINITE || n->e > 63)
    {
        return indefinite;
    }

    half = dropped(n->sig, 63 - n->e, &m, &nonzero);
    if (rounds_up(rc, n->sign, half, nonzero, (int)(m & 1)))
    {
        m++;
    }
    if (m > indefinite || (m == indefinite && !n->sign))
    {
        return indefinite;
    }
    m = n->sign ? UINT64_C(0) - m : m;
    return bits == 32 ? (m & UINT64_C(0xffffffff)) : m;
}

void x87c_conv(unsigned int fmt, unsigned int funct, unsigned int rc, const void* src, void* dst)
{
    struct x87c_num n;
    uint32_t w;
    uint64_t l;

    switch (fmt)
    {
    case 0x10:
        memcpy(&w, src, sizeof(w));
        n = unpack(w, &FMT_S);
        break;
    case 0x11:
        memcpy(&l, src, sizeof(l));
        n = unpack(l, &FMT_D);
        break;
    case 0x14:
        memcpy(&w, src, sizeof(w));
        n = from_int((int32_t)w);
        break;
    case 0x15:
        memcpy(&l, src, sizeof(l));
        n = from_int((int64_t)l);
        break;
    default:
        return;
    }

    if (funct == 0x20 || funct == 0x21)
    {
        /* to single or double. From a floating point number, the load makes
         * a NaN quiet. To its own format is no instruction. */
        if ((funct == 0x20 && fmt == 0x10) || (funct == 0x21 && fmt == 0x11))
        {
            return;
        }
        if (n.cls == CLS_NAN)
        {
            n = quieted(n);
        }
        if (funct == 0x20)
        {
            w = (uint32_t)pack(&n, rc, &FMT_S);
            memcpy(dst, &w, sizeof(w));
        }
        else
        {
            l = pack(&n, rc, &FMT_D);
            memcpy(dst, &l, sizeof(l));
        }
        return;
    }

    if (fmt != 0x10 && fmt != 0x11)
    {
        return;
    }
    if (funct >= 0x08 && funct <= 0x0f)
    {
        /* round, trunc, ceil, floor: in the order of the rounding modes */
        rc = funct & 3;
    }
    else if (funct != 0x24 && funct != 0x25)
    {
        return;
    }

    if (funct == 0x25 || (funct >= 0x08 && funct <= 0x0b))
    {
        l = to_int(&n, rc, 64);
        memcpy(dst, &l, sizeof(l));
    }
    else
    {
        w = (uint32_t)to_int(&n, rc, 32);
        memcpy(dst, &w, sizeof(w));
    }
}
