/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - x87_compat.h                                            *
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

#ifndef M64P_DEVICE_R4300_X87_COMPAT_H
#define M64P_DEVICE_R4300_X87_COMPAT_H

#include <stdint.h>

/* The COP1 instructions, with the results the x86-64 dynamic recompiler gives.
 *
 * That recompiler does its floating point on the x87 unit: 64 bits of
 * precision in between, the x87 rules for which NaN comes out, and the
 * "integer indefinite" for a conversion that doesn't fit. Netplay peers have
 * to agree to the bit, so a recompiler for another processor calls these
 * instead of using its own floating point instructions, which round a double
 * once where x87 rounds it twice and treat NaNs differently.
 *
 * Everything works on bit patterns and whole numbers, apart from a fast path
 * for single precision that is only taken where the processor's own result
 * is known to be the same. The floating point environment of the caller
 * is expected to round to nearest.
 *
 * rc is the rounding mode, FCR31's two lowest bits:
 * 0 to nearest, 1 toward zero, 2 up, 3 down. */

enum
{
    X87C_ADD  = 0,
    X87C_SUB  = 1,
    X87C_MUL  = 2,
    X87C_DIV  = 3,
    X87C_SQRT = 4,
    X87C_ABS  = 5,
    X87C_MOV  = 6,
    X87C_NEG  = 7
};

/* op is one of the above, which are the instructions' function codes.
 * b is only read by the first four. a, b and dst may be the same. */
void x87c_arith_s(unsigned int op, unsigned int rc, const uint32_t* a, const uint32_t* b, uint32_t* dst);
void x87c_arith_d(unsigned int op, unsigned int rc, const uint64_t* a, const uint64_t* b, uint64_t* dst);

/* A conversion: fmt is the instruction's format field (0x10 single, 0x11
 * double, 0x14 word, 0x15 long) and funct its function code (0x08-0x0f round,
 * trunc, ceil and floor to long and word, 0x20 to single, 0x21 to double,
 * 0x24 to word, 0x25 to long). src and dst point at 4 or 8 bytes as the
 * formats ask, and may be the same. Other combinations leave dst alone. */
void x87c_conv(unsigned int fmt, unsigned int funct, unsigned int rc, const void* src, void* dst);

#endif /* M64P_DEVICE_R4300_X87_COMPAT_H */
