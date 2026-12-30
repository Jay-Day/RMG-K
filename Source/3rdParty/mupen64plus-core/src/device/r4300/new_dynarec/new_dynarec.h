/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - new_dynarec.h                                           *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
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

#ifndef M64P_DEVICE_R4300_NEW_DYNAREC_H
#define M64P_DEVICE_R4300_NEW_DYNAREC_H

#include "device/r4300/recomp_types.h" /* for precomp_instr */

#include <stddef.h>
#include <stdint.h>

#define NEW_DYNAREC_X86 1
#define NEW_DYNAREC_X64 2
#define NEW_DYNAREC_ARM 3
#define NEW_DYNAREC_ARM64 4

#define NEW_DYNAREC_CACHE_SIZE       (1u << 25)
#define NEW_DYNAREC_CACHE_PAGE_PAD   0x200000u

#define WRITE_PROTECT ((uintptr_t)1<<((sizeof(uintptr_t)<<3)-2))

struct r4300_core;

struct new_dynarec_rollback_stats
{
    uint64_t recompile_count;
    uint64_t recompile_us;
    uint64_t invalidate_us;
    uint64_t full_invalidate_count;
    uint64_t range_invalidate_count;
    uint64_t block_invalidate_count;
    uint64_t verify_dirty_count;
    uint64_t verify_dirty_us;
    uint64_t get_addr_count;
    uint64_t get_addr_us;
    uint64_t get_addr_ht_count;
    uint64_t get_addr_32_count;
    uint64_t dynamic_linker_count;
    uint64_t dynamic_linker_us;
    uint64_t dynamic_linker_ds_count;
    uint64_t dynamic_linker_ds_us;
};

/* This struct contains "hot" variables used by the new_dynarec
 *
 * For the ARM version, care has been taken to place struct members at offsets within LDR/STR offsets ranges.
 * TODO: add static_asserts to verify that offsets are within LDR/STR offsets ranges.
 */

struct new_dynarec_hot_state
{
#ifdef NEW_DYNAREC
    /* 0-6:   used by dynarec to push/pop caller-saved register (r0-r3, r12) and possibly lr (see invalidate_addr)
       7-15:  saved_context*/
#if (NEW_DYNAREC == NEW_DYNAREC_ARM64) || (NEW_DYNAREC == NEW_DYNAREC_X64)
    uint64_t dynarec_local[32];
#else
    uint32_t dynarec_local[16];
#endif
    int cycle_count;
    int pending_exception;
    int pcaddr;
    int stop;
    char* invc_ptr;
    uint32_t address;
    uint64_t rdword;
    uint64_t wdword;
    uint32_t wword;
    uint32_t cp1_fcr0;
    uint32_t cp1_fcr31;
    int64_t  regs[32];
    int64_t  hi;
    int64_t  lo;
    uint32_t cp0_regs[32];
    uint64_t cp0_latch;
    float* cp1_regs_simple[32];
    double* cp1_regs_double[32];
    uint64_t cp2_latch;
    uint32_t rounding_modes[4];
    int branch_target;
    struct precomp_instr* pc;
    struct precomp_instr fake_pc;
    int64_t rs;
    int64_t rt;
    int64_t rd;
    intptr_t ram_offset;
    uintptr_t mini_ht[32][2];
    uintptr_t memory_map[1048576];
#else
    char dummy;
#endif
};

extern unsigned int stop_after_jal;
extern unsigned int using_tlb;

void invalidate_cached_code_new_dynarec(struct r4300_core* r4300, uint32_t address, size_t size);
#if NEW_DYNAREC == NEW_DYNAREC_X64
/* changed_rdram_pages has a bit for each 4 KiB RDRAM page the restore changed,
 * or is NULL when that isn't known. */
void new_dynarec_rollback_invalidate_changed_code(const uint64_t* changed_rdram_pages);
/* After a rollback load that kept the TLB lookup tables: memory_map's TLB
 * pages as a full invalidation would leave them. */
void new_dynarec_rollback_remap_tlb(void);
/* RMG-K lockstep (RMGK_FBLOCK=1): the guest block and instruction a host code
 * address belongs to. Returns 0 if it is no compiled code (or the switch is off). */
struct new_dynarec_lk_where
{
  unsigned int start;  /* guest address of the block's first instruction */
  unsigned int slen;   /* instructions in the block */
  int index;           /* instruction (its code or, for a delay slot, its branch's), -1 if before the first */
  unsigned int pc;     /* start + 4 * index */
  int ccadj;           /* cycles of the block before that instruction not yet in the cycle counter */
  int ccreg;           /* the host register (its x64 number) that holds the cycle counter there, -1 none */
};
int new_dynarec_lk_resolve(uintptr_t host, struct new_dynarec_lk_where* where);
struct new_dynarec_lk_fault
{
  unsigned int pc, start, slen;   /* the load's guest pc, its block */
  uintptr_t jcc, stub;            /* the site's jcc and its target */
  signed char xreg;               /* host register to xor with xmask before resuming at the stub, -1 none */
  unsigned char xmask;
  unsigned char tlb;              /* the block was compiled with the TLB on */
  signed char areg;               /* stores: the host register the stub takes the guest address from */
};
/* A fault at rip in an unpatched inline load (fblock.c learns it there). */
int new_dynarec_lk_fault_site(uintptr_t rip, struct new_dynarec_lk_fault* f);
/* The same for an unpatched inline store (SB, SH, SW, SD; no other store has a site). */
int new_dynarec_lk_fault_store_site(uintptr_t rip, struct new_dynarec_lk_fault* f);
/* The guest pcs of the store sites of the block holding host address host (at most max). */
int new_dynarec_lk_block_store_pcs(uintptr_t host, unsigned int* pcs, int max);
int new_dynarec_lk_jcc_patched(uintptr_t jcc);
void new_dynarec_lk_patch_at(uintptr_t host);
/* 1 if host lies in the recompiler's code area (generated code, not host C code) */
int new_dynarec_lk_in_code(uintptr_t host);
/* The learned loads changed (fblock.c): patch or restore the inline memory
 * accesses of the compiled code. Emulation thread, between frames. */
void new_dynarec_lk_repatch(void);
/* TLB-mode sites put on their stubs */
unsigned int new_dynarec_lk_tlb_skipped(void);
#endif
void new_dynarec_rollback_stats_reset(void);
void new_dynarec_rollback_stats_get(struct new_dynarec_rollback_stats* stats);
void new_dynarec_init(void);
void new_dyna_start(void);
void new_dyna_resume(void);
void new_dynarec_cleanup(void);

#endif /* M64P_DEVICE_R4300_NEW_DYNAREC_H */
