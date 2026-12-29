/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - memory.h                                                *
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

#ifndef M64P_DEVICE_MEMORY_MEMORY_H
#define M64P_DEVICE_MEMORY_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#include "osal/preproc.h"

enum { RDRAM_MAX_SIZE = 0x800000 };
/* The most RAM a game can have past that (M64CMD_ROM_EXTRA_RAM). Under an RDRAM
 * module's 2 MB, so it never looks like another one. */
enum { RDRAM_EXTRA_MAX_SIZE = 0x100000 };
enum { CART_ROM_MAX_SIZE = 0x100000000 };
enum { DD_ROM_MAX_SIZE = 0x400000 };

typedef void (*read32fn)(void*,uint32_t,uint32_t*);
typedef void (*write32fn)(void*,uint32_t,uint32_t,uint32_t);

struct mem_handler
{
    void* opaque;
    read32fn read32;
    write32fn write32;
};

struct mem_mapping
{
    uint32_t begin;
    uint32_t end;       /* inclusive */
    int type;
    struct mem_handler handler;
};

struct memory
{
    struct mem_handler handlers[0x10000];
    void* base;

#ifdef DBG
    int memtype[0x10000];
    unsigned char bp_checks[0x10000];
    struct mem_handler saved_handlers[0x10000];
    struct mem_handler dbg_handler;
#endif
};

static osal_inline void masked_write(uint32_t* dst, uint32_t value, uint32_t mask)
{
    *dst = (*dst & ~mask) | (value & mask);
}

void init_memory(struct memory* mem,
                 struct mem_mapping* mappings, size_t mappings_count,
                 void* base,
                 struct mem_handler* dbg_handler);

static osal_inline const struct mem_handler* mem_get_handler(const struct memory* mem, uint32_t address)
{
    return &mem->handlers[address >> 16];
}

static osal_inline void mem_read32(const struct mem_handler* handler, uint32_t address, uint32_t* value)
{
    handler->read32(handler->opaque, address, value);
}

static osal_inline void mem_write32(const struct mem_handler* handler, uint32_t address, uint32_t value, uint32_t mask)
{
    handler->write32(handler->opaque, address, value, mask);
}

void apply_mem_mapping(struct memory* mem, const struct mem_mapping* mapping);

void* init_mem_base(void);
void release_mem_base(void* mem_base);
void* init_mem_rom(uint32_t size);
void release_mem_rom(void);
uint32_t* mem_base_u32(void* mem_base, uint32_t address);

/* Whether RDRAM can go past RDRAM_MAX_SIZE: only in the full mem base. */
int mem_base_has_extra_rdram(void* mem_base);

/* RDRAM write tracking (Windows and Linux 6.7, full mem base only), for rollback delta saves.
 * mem_base_rdram_written_pages fills pages[] with the indexes of the 4 KB RDRAM
 * pages written since the last reset (and some that were not: pages written nearly
 * always are listed without a check) and returns how many there are, or -1 when
 * tracking is unavailable or failed; reset != 0 also starts a new period. */
int mem_base_rdram_tracked(void* mem_base);
int mem_base_rdram_written_pages(void* mem_base, uint16_t* pages, int reset);
/* The caller compared a page from that list and found it changed. Pages listed in nearly
 * every period but not reported here for a while are tracked by the OS again. */
void mem_base_rdram_page_changed(uint32_t page);
int mem_base_rdram_reset_written(void* mem_base);

/* Per-page write stamps for the graphics plugin (picture only; RmgkPagesWrittenSince).
 * Off until the first call: then every page counts as written once. Each reset
 * above (whose calls and order are unchanged) stamps the pages it fetched; a call
 * stamps the pages of its range written since the last reset that no call saw yet,
 * then sets out[i] (if out) to whether page first + i has a stamp newer than
 * since. Returns the stamp for "now", 0 when RDRAM writes are not tracked. */
uint32_t mem_base_pages_written_since(void* mem_base, uint32_t first, uint32_t count, uint32_t since, unsigned char* out);
/* As mem_base_pages_written_since without out, for a stamp the plugin compares later
 * writes with (when the chip drew): it also takes the range's written pages out of the
 * OS tracking, so a write after it in the same frame gets a newer stamp. Those pages
 * stay owed to mem_base_rdram_written_pages until its next reset (same pages, same
 * order for the delta saves as without marks). */
uint32_t mem_base_pages_mark(void* mem_base, uint32_t first, uint32_t count);
/* Both in one: as mem_base_pages_mark (a later write gets a newer stamp), and out[i] as
 * mem_base_pages_written_since sets it (for the plugin's per-list check of its buffers). */
uint32_t mem_base_pages_check(void* mem_base, uint32_t first, uint32_t count, uint32_t since, unsigned char* out);
/* Windows: once the stamps are in use, RDRAM stays locked in memory (see mb_lock_pages). Making pages
 * inaccessible unlocks them, and an all-zero one then counts as written at its next read: call
 * this on the emulation thread once they are open again, before anything reads them. */
void mem_base_rdram_relock(void* mem_base, uint32_t first, uint32_t count);

void read_with_bp_checks(void* opaque, uint32_t address, uint32_t* value);
void write_with_bp_checks(void* opaque, uint32_t address, uint32_t value, uint32_t mask);

#ifdef DBG
void activate_memory_break_read(struct memory* mem, uint32_t address);
void deactivate_memory_break_read(struct memory* mem, uint32_t address);
void activate_memory_break_write(struct memory* mem, uint32_t address);
void deactivate_memory_break_write(struct memory* mem, uint32_t address);
int get_memory_type(struct memory* mem, uint32_t address);
#endif

/* Host code that reads RDRAM pages (rollback saves, state hashes) reads page
 * `page` (4 KB) through this hook when it is set and returns non-NULL: code
 * that keeps RDRAM pages inaccessible returns a copy of the page's bytes. */
extern const uint8_t* (*g_rdram_page_view)(uint32_t page);

#endif

