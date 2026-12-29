/*
 * Compares x87_compat.c with the x87 unit itself: the same instructions, in
 * the same order, as the x86-64 dynamic recompiler emits for COP1
 * (Source/3rdParty/mupen64plus-core/src/device/r4300/new_dynarec/x64/assem_x64.c).
 * Only runs on x86-64, which is where the reference is.
 *
 * usage: x87_compat_test [cases per kind, default 2000000] [seed]
 */
#include "x87_compat.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the control words the recompiler loads for FCR31's rounding modes */
static const uint16_t l_cw[4] = { 0x33F, 0xF3F, 0xB3F, 0x73F };

/* ---- the reference ------------------------------------------------------ */

static void ref_arith_s(unsigned op, unsigned rc, const uint32_t* a, const uint32_t* b, uint32_t* dst)
{
    uint16_t old;
    __asm__ volatile ("fnstcw %0" : "=m"(old));
    __asm__ volatile ("fldcw %0" : : "m"(l_cw[rc]));
    if (op <= 3 && a != b)
    {
        switch (op)
        {
        case 0: __asm__ volatile ("flds (%0)\n fadds (%1)\n fstps (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        case 1: __asm__ volatile ("flds (%0)\n fsubs (%1)\n fstps (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        case 2: __asm__ volatile ("flds (%0)\n fmuls (%1)\n fstps (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        case 3: __asm__ volatile ("flds (%0)\n fdivs (%1)\n fstps (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        }
    }
    else
    {
        switch (op)
        {
        case 0: __asm__ volatile ("flds (%0)\n .byte 0xd8, 0xc0\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 1: __asm__ volatile ("flds (%0)\n .byte 0xd8, 0xe0\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 2: __asm__ volatile ("flds (%0)\n .byte 0xd8, 0xc8\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 3: __asm__ volatile ("flds (%0)\n .byte 0xd8, 0xf0\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 4: __asm__ volatile ("flds (%0)\n fsqrt\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 5: __asm__ volatile ("flds (%0)\n fabs\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 6: __asm__ volatile ("flds (%0)\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 7: __asm__ volatile ("flds (%0)\n fchs\n fstps (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        }
    }
    __asm__ volatile ("fnclex\n fldcw %0" : : "m"(old));
}

static void ref_arith_d(unsigned op, unsigned rc, const uint64_t* a, const uint64_t* b, uint64_t* dst)
{
    uint16_t old;
    __asm__ volatile ("fnstcw %0" : "=m"(old));
    __asm__ volatile ("fldcw %0" : : "m"(l_cw[rc]));
    if (op <= 3 && a != b)
    {
        switch (op)
        {
        case 0: __asm__ volatile ("fldl (%0)\n faddl (%1)\n fstpl (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        case 1: __asm__ volatile ("fldl (%0)\n fsubl (%1)\n fstpl (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        case 2: __asm__ volatile ("fldl (%0)\n fmull (%1)\n fstpl (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        case 3: __asm__ volatile ("fldl (%0)\n fdivl (%1)\n fstpl (%2)" : : "r"(a), "r"(b), "r"(dst) : "memory"); break;
        }
    }
    else
    {
        switch (op)
        {
        case 0: __asm__ volatile ("fldl (%0)\n .byte 0xd8, 0xc0\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 1: __asm__ volatile ("fldl (%0)\n .byte 0xd8, 0xe0\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 2: __asm__ volatile ("fldl (%0)\n .byte 0xd8, 0xc8\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 3: __asm__ volatile ("fldl (%0)\n .byte 0xd8, 0xf0\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 4: __asm__ volatile ("fldl (%0)\n fsqrt\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 5: __asm__ volatile ("fldl (%0)\n fabs\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 6: __asm__ volatile ("fldl (%0)\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        case 7: __asm__ volatile ("fldl (%0)\n fchs\n fstpl (%1)" : : "r"(a), "r"(dst) : "memory"); break;
        }
    }
    __asm__ volatile ("fnclex\n fldcw %0" : : "m"(old));
}

/* returns 0 for a combination the recompiler has no instructions for */
static int ref_conv(unsigned fmt, unsigned funct, unsigned rc, const void* src, void* dst)
{
    uint16_t old;
    int known = 1;
    __asm__ volatile ("fnstcw %0" : "=m"(old));
    __asm__ volatile ("fldcw %0" : : "m"(l_cw[rc]));

    if (fmt == 0x10 && funct == 0x0d)
        __asm__ volatile ("movss (%0), %%xmm0\n cvttps2dq %%xmm0, %%xmm0\n movd %%xmm0, (%1)" : : "r"(src), "r"(dst) : "memory", "xmm0");
    else if (fmt == 0x11 && funct == 0x0d)
        __asm__ volatile ("movsd (%0), %%xmm0\n cvttpd2dq %%xmm0, %%xmm0\n movd %%xmm0, (%1)" : : "r"(src), "r"(dst) : "memory", "xmm0");
    else if (fmt == 0x14 && funct == 0x20)
        __asm__ volatile ("fildl (%0)\n fstps (%1)" : : "r"(src), "r"(dst) : "memory");
    else if (fmt == 0x14 && funct == 0x21)
        __asm__ volatile ("fildl (%0)\n fstpl (%1)" : : "r"(src), "r"(dst) : "memory");
    else if (fmt == 0x15 && funct == 0x20)
        __asm__ volatile ("fildll (%0)\n fstps (%1)" : : "r"(src), "r"(dst) : "memory");
    else if (fmt == 0x15 && funct == 0x21)
        __asm__ volatile ("fildll (%0)\n fstpl (%1)" : : "r"(src), "r"(dst) : "memory");
    else if (fmt == 0x10 && funct == 0x21)
        __asm__ volatile ("flds (%0)\n fstpl (%1)" : : "r"(src), "r"(dst) : "memory");
    else if (fmt == 0x11 && funct == 0x20)
        __asm__ volatile ("fldl (%0)\n fstps (%1)" : : "r"(src), "r"(dst) : "memory");
    else if ((fmt == 0x10 || fmt == 0x11) && ((funct >= 0x08 && funct <= 0x0f) || funct == 0x24 || funct == 0x25))
    {
        const int to_long = funct == 0x25 || (funct & 0x3c) == 0x08;
        uint16_t saved;
        if (fmt == 0x10)
            __asm__ volatile ("flds (%0)" : : "r"(src));
        else
            __asm__ volatile ("fldl (%0)" : : "r"(src));
        if (funct < 0x10)
        {
            __asm__ volatile ("fnstcw %0" : "=m"(saved));
            __asm__ volatile ("fldcw %0" : : "m"(l_cw[funct & 3]));
        }
        if (to_long)
            __asm__ volatile ("fistpll (%0)" : : "r"(dst) : "memory");
        else
            __asm__ volatile ("fistpl (%0)" : : "r"(dst) : "memory");
        if (funct < 0x10)
            __asm__ volatile ("fldcw %0" : : "m"(saved));
    }
    else
        known = 0;

    __asm__ volatile ("fnclex\n fldcw %0" : : "m"(old));
    return known;
}

/* ---- inputs ------------------------------------------------------------- */

static uint64_t l_state = UINT64_C(0x9E3779B97F4A7C15);

static uint64_t rnd(void)
{
    /* xorshift64* */
    l_state ^= l_state >> 12;
    l_state ^= l_state << 25;
    l_state ^= l_state >> 27;
    return l_state * UINT64_C(0x2545F4914F6CDD1D);
}

/* a pattern of `bits` bits with a fraction of `fbits`, leaning toward the edges */
static uint64_t pattern(int fbits, int ebits)
{
    const uint64_t fmask = (UINT64_C(1) << fbits) - 1;
    const uint64_t emax = (UINT64_C(1) << ebits) - 1;
    const uint64_t sign = (rnd() & 1) << (fbits + ebits);
    uint64_t frac = rnd() & fmask;
    uint64_t e;

    switch (rnd() % 8)
    {
    case 0: frac = 0; break;
    case 1: frac = fmask; break;
    case 2: frac = UINT64_C(1) << (rnd() % fbits); break;
    case 3: frac &= ~((UINT64_C(1) << (rnd() % fbits)) - 1); break;
    case 4: frac = (rnd() % 4); break;
    default: break;
    }
    switch (rnd() % 16)
    {
    case 0: e = 0; break;                                   /* zero, subnormal */
    case 1: e = emax; break;                                /* infinity, NaN */
    case 2: e = 1 + rnd() % 3; break;
    case 3: e = emax - 1 - rnd() % 3; break;
    case 4: case 5: case 6: e = emax / 2 - 40 + rnd() % 80; break; /* around 1 */
    default: e = rnd() % (emax + 1); break;
    }
    return sign | (e << fbits) | frac;
}

/* b near a: a close exponent, sometimes the same or the opposite number */
static uint64_t related(uint64_t a, int fbits, int ebits)
{
    const uint64_t fmask = (UINT64_C(1) << fbits) - 1;
    const uint64_t emax = (UINT64_C(1) << ebits) - 1;
    const uint64_t sign_bit = UINT64_C(1) << (fbits + ebits);
    int64_t e = (int64_t)((a >> fbits) & emax);

    switch (rnd() % 8)
    {
    case 0: return a;
    case 1: return a ^ sign_bit;
    case 2: return a + 1;
    case 3: return (a ^ sign_bit) - 1;
    default: break;
    }
    e += (int64_t)(rnd() % (2 * (uint64_t)fbits + 20)) - fbits - 10;
    if (e < 0) e = 0;
    if (e > (int64_t)emax) e = (int64_t)emax;
    return (rnd() & sign_bit) | ((uint64_t)e << fbits) | (rnd() & fmask);
}

static long l_failures = 0;

static void failed(const char* what, unsigned op, unsigned rc, uint64_t a, uint64_t b, uint64_t got, uint64_t want)
{
    if (l_failures++ < 40)
    {
        printf("FAIL %s op=%#x rc=%u a=%016" PRIx64 " b=%016" PRIx64 " got=%016" PRIx64 " want=%016" PRIx64 "\n",
               what, op, rc, a, b, got, want);
    }
}

int main(int argc, char** argv)
{
    const long count = argc > 1 ? atol(argv[1]) : 2000000;
    long i;
    static const unsigned to_int_functs[] = { 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x24, 0x25 };

    if (argc > 2)
    {
        l_state = strtoull(argv[2], NULL, 0) | 1;
    }

    for (i = 0; i < count; i++)
    {
        const unsigned op = (unsigned)(rnd() % 8), rc = (unsigned)(rnd() % 4);
        const int same = (rnd() % 16) == 0;

        /* single precision */
        {
            uint32_t a = (uint32_t)pattern(23, 8);
            uint32_t b = (rnd() & 1) ? (uint32_t)pattern(23, 8) : (uint32_t)related(a, 23, 8);
            uint32_t got = 0x5a5a5a5a, want = 0x5a5a5a5a;
            const uint32_t* pb = same ? &a : &b;
            ref_arith_s(op, rc, &a, pb, &want);
            x87c_arith_s(op, rc, &a, pb, &got);
            if (got != want) failed("arith_s", op, rc, a, *pb, got, want);
        }
        /* double precision */
        {
            uint64_t a = pattern(52, 11);
            uint64_t b = (rnd() & 1) ? pattern(52, 11) : related(a, 52, 11);
            uint64_t got = 0, want = 0;
            const uint64_t* pb = same ? &a : &b;
            ref_arith_d(op, rc, &a, pb, &want);
            x87c_arith_d(op, rc, &a, pb, &got);
            if (got != want) failed("arith_d", op, rc, a, *pb, got, want);
        }
        /* to a whole number, from values around the limits too */
        {
            const unsigned funct = to_int_functs[rnd() % 10];
            uint32_t s = (uint32_t)pattern(23, 8);
            uint64_t d = pattern(52, 11);
            uint64_t got = 0, want = 0;
            if (rnd() & 1)
            {
                /* near 2^31 or 2^63, or a small number with a fraction */
                static const int exps[] = { 30, 31, 32, 62, 63, 64, 0, -1, -2, 1, 10, 23, 24, 52, 53 };
                const int e = exps[rnd() % 15];
                s = (s & 0x807fffff) | ((uint32_t)(e + 127) << 23);
                d = (d & UINT64_C(0x800fffffffffffff)) | ((uint64_t)(e + 1023) << 52);
            }
            ref_conv(0x10, funct, rc, &s, &want);
            x87c_conv(0x10, funct, rc, &s, &got);
            if (got != want) failed("conv from s", funct, rc, s, 0, got, want);
            got = want = 0;
            ref_conv(0x11, funct, rc, &d, &want);
            x87c_conv(0x11, funct, rc, &d, &got);
            if (got != want) failed("conv from d", funct, rc, d, 0, got, want);
        }
        /* between the formats */
        {
            uint32_t s = (uint32_t)pattern(23, 8), w = (uint32_t)rnd();
            uint64_t d = pattern(52, 11), l = rnd();
            uint64_t got, want;
            if (rnd() & 1) { w >>= rnd() % 32; l >>= rnd() % 64; }
            if (rnd() & 1) { w = 0u - w; l = UINT64_C(0) - l; }

            got = want = 0; ref_conv(0x10, 0x21, rc, &s, &want); x87c_conv(0x10, 0x21, rc, &s, &got);
            if (got != want) failed("cvt.d.s", 0x21, rc, s, 0, got, want);
            got = want = 0; ref_conv(0x11, 0x20, rc, &d, &want); x87c_conv(0x11, 0x20, rc, &d, &got);
            if (got != want) failed("cvt.s.d", 0x20, rc, d, 0, got, want);
            got = want = 0; ref_conv(0x14, 0x20, rc, &w, &want); x87c_conv(0x14, 0x20, rc, &w, &got);
            if (got != want) failed("cvt.s.w", 0x20, rc, w, 0, got, want);
            got = want = 0; ref_conv(0x14, 0x21, rc, &w, &want); x87c_conv(0x14, 0x21, rc, &w, &got);
            if (got != want) failed("cvt.d.w", 0x21, rc, w, 0, got, want);
            got = want = 0; ref_conv(0x15, 0x20, rc, &l, &want); x87c_conv(0x15, 0x20, rc, &l, &got);
            if (got != want) failed("cvt.s.l", 0x20, rc, l, 0, got, want);
            got = want = 0; ref_conv(0x15, 0x21, rc, &l, &want); x87c_conv(0x15, 0x21, rc, &l, &got);
            if (got != want) failed("cvt.d.l", 0x21, rc, l, 0, got, want);
        }
    }

    printf("%ld cases of each kind, %ld failures\n", count, l_failures);
    return l_failures != 0;
}
