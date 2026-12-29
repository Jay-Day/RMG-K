/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - memory.c                                                *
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

#include "memory.h"

#include "api/callbacks.h"
#include "api/m64p_types.h"

#include "device/device.h"
#include "device/rcp/rsp/rsp_core.h"
#include "device/pif/pif.h"

#ifdef DBG
#include <string.h>

#include "device/r4300/r4300_core.h"

#include "debugger/dbg_breakpoints.h"
#include "debugger/dbg_memory.h"
#endif

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef _WIN32
#include <malloc.h>
#include <string.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/* Set when the full mem base was allocated with MEM_WRITE_WATCH: the OS then
 * notes every page of it that any code in this process writes (CPU stores,
 * DMA copies, plugins, state loads). Rollback delta saves rely on that. A GPU
 * writing an imported RDRAM is not seen (see CorePluginsGfxRdramWritesTracked). */
static int l_mem_base_write_watch = 0;

/* Write stamps (mem_base_pages_written_since): picture only, never part of a
 * saved state. l_stamp_seq 0 = off (nothing to do at resets). A page whose stamp
 * is newer than l_stamp_reset was stamped since the newest reset. */
enum { MB_STAMP_PAGES = RDRAM_MAX_SIZE / 4096 };
static uint32_t l_page_stamp[MB_STAMP_PAGES];
static uint32_t l_stamp_seq = 0;
static uint32_t l_stamp_reset = 0;
/* Pages a mark (mem_base_pages_mark) took out of the OS tracking since the newest reset.
 * l_owed: the delta saves and loads still get them (mem_base_rdram_written_pages), so they
 * see the same pages as without marks. l_rearmed: the OS tracking sees the page again only
 * when something writes it after the mark, so its next sighting gets a new stamp. */
static uint8_t l_owed[MB_STAMP_PAGES];
static uint8_t l_rearmed[MB_STAMP_PAGES];
static uint32_t l_owed_count = 0;

static void mb_owed_clear(void)
{
    if (l_owed_count == 0)
        return;
    memset(l_owed, 0, sizeof(l_owed));
    memset(l_rearmed, 0, sizeof(l_rearmed));
    l_owed_count = 0;
}

/* The first write to a page after a tracking reset takes a fault, which costs several times as
 * much as comparing the page. Pages written in nearly every period (between two resets) are
 * therefore left out of the resets, and count as written in each period until a delta save
 * found them unchanged for a while. Never pages the plugin asked stamps for. */
enum { MB_BUSY_NEAR = 4, MB_BUSY_QUIET = 8, MB_BUSY_GAP = 4 };
static uint32_t l_period = MB_BUSY_NEAR + 1;
static uint32_t l_written_in[MB_STAMP_PAGES]; /* newest period with a (known) write */
static uint8_t l_busy[MB_STAMP_PAGES];
static uint8_t l_asked[MB_STAMP_PAGES];

/* First page from `page` on that is busy (or not), at most MB_STAMP_PAGES. */
static uint32_t mb_busy_run_end(uint32_t page, int busy)
{
    while (page < MB_STAMP_PAGES && l_busy[page] == busy)
        ++page;
    return page;
}

/* Lists the pages written since the last call (all busy ones included), in ascending order, and
 * starts a new period. Returns 0 on failure, with those listed so far. */
static int mb_fetch_written(uint8_t* rdram, void** addresses, ULONG_PTR* count)
{
    ULONG_PTR total = 0;
    uint32_t page, end;
    ++l_period;
    for (page = 0; page < MB_STAMP_PAGES; ++page)
        if (l_busy[page] && l_period - l_written_in[page] > MB_BUSY_QUIET)
            l_busy[page] = 0;
    for (page = 0; page < MB_STAMP_PAGES; page = end)
    {
        ULONG_PTR found, i;
        DWORD granularity = 0;
        int listed = l_busy[page];
        end = mb_busy_run_end(page, listed);
        if (!listed && page > 0 && end < MB_STAMP_PAGES && end - page < MB_BUSY_GAP)
        {
            /* A few pages between busy ones: listing them is cheaper than asking the OS. */
            listed = 1;
            for (i = page; i < end; ++i)
                if (l_asked[i])
                    listed = 0;
        }
        if (listed)
        {
            for (i = page; i < end; ++i)
                addresses[total++] = rdram + i * 4096;
            continue;
        }
        found = end - page;
        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, rdram + (size_t)page * 4096, (SIZE_T)(end - page) * 4096,
                          addresses + total, &found, &granularity) != 0 ||
            granularity != 4096 || found > end - page)
        {
            *count = total;
            return 0;
        }
        for (i = total; i < total + found; ++i)
        {
            const size_t written = (size_t)((uint8_t*)addresses[i] - rdram) / 4096;
            l_busy[written] = !l_asked[written] && l_period - l_written_in[written] <= MB_BUSY_NEAR;
            l_written_in[written] = l_period;
        }
        total += found;
    }
    *count = total;
    return 1;
}

/* RDRAM is locked in memory while the stamps are in use. The OS reports an all-zero page it took
 * out of the working set as written as soon as something reads it, so without the lock a page
 * nothing wrote could get a new stamp at any time. */
enum { MB_UNLOCKED = 0, MB_LOCKED, MB_LOCK_FAILED };
static int l_rdram_locked = MB_UNLOCKED;

static void mb_lock_failed(const char* what)
{
    DebugMessage(M64MSG_WARNING, "Could not keep RDRAM locked in memory: %s failed (error %u)", what, (unsigned)GetLastError());
    l_rdram_locked = MB_LOCK_FAILED;
}

/* Locks accessible pages (after a failure: only reads them). Either reads them in, which can
 * report them as written: pages not reported before are taken out of the tracking again.
 * Emulation thread only (nothing writes RDRAM meanwhile). */
static void mb_lock_pages(uint8_t* rdram, uint32_t first, uint32_t count)
{
    static void* addresses[MB_STAMP_PAGES];
    static uint8_t before[MB_STAMP_PAGES];
    uint8_t* start = rdram + (size_t)first * 4096;
    ULONG_PTR found = count;
    ULONG_PTR i;
    DWORD granularity = 0;
    if (GetWriteWatch(0, start, (SIZE_T)count * 4096, addresses, &found, &granularity) != 0 ||
        granularity != 4096)
    {
        if (l_rdram_locked == MB_LOCKED)
            mb_lock_failed("GetWriteWatch");
        return;
    }
    memset(before, 0, sizeof(before));
    for (i = 0; i < found; ++i)
        before[(size_t)((uint8_t*)addresses[i] - rdram) / 4096] = 1;
    if (l_rdram_locked == MB_LOCKED && !VirtualLock(start, (SIZE_T)count * 4096))
        mb_lock_failed("VirtualLock");
    if (l_rdram_locked == MB_LOCK_FAILED)
        for (i = 0; i < count; ++i)
            (void)*(volatile uint8_t*)(start + i * 4096);
    found = count;
    if (GetWriteWatch(0, start, (SIZE_T)count * 4096, addresses, &found, &granularity) != 0)
        return;
    for (i = 0; i < found; ++i)
        if (!before[(size_t)((uint8_t*)addresses[i] - rdram) / 4096])
            ResetWriteWatch(addresses[i], 4096);
}

static void mb_lock_rdram(uint8_t* rdram)
{
    static int raised = 0;   /* once per process */
    const SIZE_T room = RDRAM_MAX_SIZE + 0x100000;
    SIZE_T low, high;
    size_t at = 0;
    l_rdram_locked = MB_LOCKED;
    /* a process can lock about as much as its smallest working set */
    if (!raised && GetProcessWorkingSetSize(GetCurrentProcess(), &low, &high))
        raised = SetProcessWorkingSetSize(GetCurrentProcess(), low + room, high + room) != 0;
    while (at < RDRAM_MAX_SIZE)
    {
        MEMORY_BASIC_INFORMATION info;
        size_t size;
        if (VirtualQuery(rdram + at, &info, sizeof(info)) == 0)
            return;
        size = info.RegionSize < RDRAM_MAX_SIZE - at ? info.RegionSize : RDRAM_MAX_SIZE - at;
        if (info.Protect == PAGE_READWRITE)
            mb_lock_pages(rdram, (uint32_t)(at / 4096), (uint32_t)(size / 4096));
        at += size;
    }
}

static void mb_stamp_reset_pages(const uint8_t* rdram, void* const* addresses, ULONG_PTR count)
{
    ULONG_PTR i;
    ++l_stamp_seq;
    for (i = 0; i < count; ++i)
    {
        const size_t page = (size_t)((const uint8_t*)addresses[i] - rdram) / 4096;
        if (page < MB_STAMP_PAGES && (l_page_stamp[page] <= l_stamp_reset || l_rearmed[page]))
            l_page_stamp[page] = l_stamp_seq;
    }
    l_stamp_reset = l_stamp_seq;
}
#endif

#ifdef DBG
enum
{
    BP_CHECK_READ  = 0x1,
    BP_CHECK_WRITE = 0x2,
};

void read_with_bp_checks(void* opaque, uint32_t address, uint32_t* value)
{
    struct r4300_core* r4300 = (struct r4300_core*)opaque;
    uint16_t region = address >> 16;

    /* only check bp if active */
    if (r4300->mem->bp_checks[region] & BP_CHECK_READ) {
        check_breakpoints_on_mem_access(*r4300_pc(r4300)-0x4, address, 4,
                M64P_BKP_FLAG_ENABLED | M64P_BKP_FLAG_READ);
    }

    mem_read32(&r4300->mem->saved_handlers[region], address, value);
}

void write_with_bp_checks(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct r4300_core* r4300 = (struct r4300_core*)opaque;
    uint16_t region = address >> 16;

    /* only check bp if active */
    if (r4300->mem->bp_checks[region] & BP_CHECK_WRITE) {
        check_breakpoints_on_mem_access(*r4300_pc(r4300)-0x4, address, 4,
                M64P_BKP_FLAG_ENABLED | M64P_BKP_FLAG_WRITE);
    }

    mem_write32(&r4300->mem->saved_handlers[region], address, value, mask);
}

void activate_memory_break_read(struct memory* mem, uint32_t address)
{
    uint16_t region = address >> 16;
    struct mem_handler* dbg_handler = &mem->dbg_handler;
    struct mem_handler* handler = &mem->handlers[region];
    struct mem_handler* saved_handler = &mem->saved_handlers[region];
    unsigned char* bp_check = &mem->bp_checks[region];

    /* if neither read nor write bp is active, set dbg_handler */
    if (!(*bp_check & (BP_CHECK_READ | BP_CHECK_WRITE))) {
        *saved_handler = *handler;
        *handler = *dbg_handler;
    }

    /* activate bp read */
    *bp_check |= BP_CHECK_READ;
}

void deactivate_memory_break_read(struct memory* mem, uint32_t address)
{
    uint16_t region = address >> 16;
    struct mem_handler* handler = &mem->handlers[region];
    struct mem_handler* saved_handler = &mem->saved_handlers[region];
    unsigned char* bp_check = &mem->bp_checks[region];

    /* desactivate bp read */
    *bp_check &= ~BP_CHECK_READ;

    /* if neither read nor write bp is active, restore handler */
    if (!(*bp_check & (BP_CHECK_READ | BP_CHECK_WRITE))) {
        *handler = *saved_handler;
    }
}

void activate_memory_break_write(struct memory* mem, uint32_t address)
{
    uint16_t region = address >> 16;
    struct mem_handler* dbg_handler = &mem->dbg_handler;
    struct mem_handler* handler = &mem->handlers[region];
    struct mem_handler* saved_handler = &mem->saved_handlers[region];
    unsigned char* bp_check = &mem->bp_checks[region];

    /* if neither read nor write bp is active, set dbg_handler */
    if (!(*bp_check & (BP_CHECK_READ | BP_CHECK_WRITE))) {
        *saved_handler = *handler;
        *handler = *dbg_handler;
    }

    /* activate bp write */
    *bp_check |= BP_CHECK_WRITE;
}

void deactivate_memory_break_write(struct memory* mem, uint32_t address)
{
    uint16_t region = address >> 16;
    struct mem_handler* handler = &mem->handlers[region];
    struct mem_handler* saved_handler = &mem->saved_handlers[region];
    unsigned char* bp_check = &mem->bp_checks[region];

    /* desactivate bp write */
    *bp_check &= ~BP_CHECK_WRITE;

    /* if neither read nor write bp is active, restore handler */
    if (!(*bp_check & (BP_CHECK_READ | BP_CHECK_WRITE))) {
        *handler = *saved_handler;
    }
}

int get_memory_type(struct memory* mem, uint32_t address)
{
    return mem->memtype[address >> 16];
}
#else
void read_with_bp_checks(void* opaque, uint32_t address, uint32_t* value)
{
}

void write_with_bp_checks(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
}
#endif

void init_memory(struct memory* mem,
                 struct mem_mapping* mappings, size_t mappings_count,
                 void* base,
                 struct mem_handler* dbg_handler)
{
    size_t m;

#ifdef DBG
    memset(mem->bp_checks, 0, 0x10000*sizeof(mem->bp_checks[0]));
    memcpy(&mem->dbg_handler, dbg_handler, sizeof(*dbg_handler));
#endif

    mem->base = base;

    for(m = 0; m < mappings_count; ++m) {
        apply_mem_mapping(mem, &mappings[m]);
    }
}

static void map_region(struct memory* mem,
                       uint16_t region,
                       int type,
                       const struct mem_handler* handler)
{
#ifdef DBG
    /* set region type */
    mem->memtype[region] = type;

    /* set handler */
    if (lookup_breakpoint(((uint32_t)region << 16), 0x10000,
                          M64P_BKP_FLAG_ENABLED) != -1)
    {
        mem->saved_handlers[region] = *handler;
        mem->handlers[region] = mem->dbg_handler;
    }
    else
#endif
    {
        (void)type;
        mem->handlers[region] = *handler;
    }
}

void apply_mem_mapping(struct memory* mem, const struct mem_mapping* mapping)
{
    size_t i;
    uint16_t begin = mapping->begin >> 16;
    uint16_t end   = mapping->end   >> 16;

    for (i = begin; i <= end; ++i) {
        map_region(mem, i, mapping->type, &mapping->handler);
    }
}

/* For paraLLEl-RDP which needs to import RDRAM as a host pointer with potentially 64k of alignment. */
enum { MB_RDRAM_DRAM_ALIGNMENT_REQUIREMENT = 64 * 1024 };

enum {
    MB_RDRAM_DRAM = 0,
    /* The HLE RSP plugin and 64DD transfers add up two 24-bit values without
     * knowing how much RAM there is, so keep that whole range inside the block */
    MB_RSP_MEM  = MB_RDRAM_DRAM + 0x2000000,
    MB_DD_ROM   = MB_RSP_MEM    + SP_MEM_SIZE,
    MB_PIF_MEM  = MB_DD_ROM     + DD_ROM_MAX_SIZE,
    MB_MAX_SIZE = MB_PIF_MEM    + PIF_ROM_SIZE + PIF_RAM_SIZE,
    MB_MAX_SIZE_FULL = 0x20000000
};

/* Use LSB of mem_base pointer to encode mem_base mode
 * 1: compressed, 0: full
 */
#define MEM_BASE_MODE(mem_base) ((uintptr_t)(mem_base) & 0x1)
#define MEM_BASE_PTR(mem_base)  ((void*)((uintptr_t)(mem_base) & ~0x1))
#define SET_MEM_BASE_MODE(mem_base) (mem_base = (void*)((uintptr_t)(mem_base) | 0x1))

static void*    mem_rom = NULL;
static uint32_t mem_rom_size = 0;

void* init_mem_base(void)
{
    void* mem_base;

    /* First try the full mem base alloc */
#ifdef _WIN32
    /* With write tracking, for delta rollback saves. VirtualAlloc memory is
     * 64 KB aligned. Untracked pages cost nothing extra: only a write after a
     * tracking reset (rollback sessions) takes a fault. */
    mem_base = VirtualAlloc(NULL, MB_MAX_SIZE_FULL, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    l_mem_base_write_watch = mem_base != NULL;
    if (mem_base == NULL)
        mem_base = _aligned_malloc(MB_MAX_SIZE_FULL, MB_RDRAM_DRAM_ALIGNMENT_REQUIREMENT);
#else
    if (posix_memalign(&mem_base, MB_RDRAM_DRAM_ALIGNMENT_REQUIREMENT, MB_MAX_SIZE_FULL) != 0)
        mem_base = NULL;
#endif
    if (mem_base == NULL) {
        /* if it failed, try the compressed mem base alloc */
        mem_base = malloc(MB_MAX_SIZE);
        if (mem_base != NULL) {
            /* Compressed mem base mode has LSB = 1 */
            assert(MEM_BASE_MODE(mem_base) == 0);
            SET_MEM_BASE_MODE(mem_base);
            DebugMessage(M64MSG_INFO, "Using compressed mem base");
        }
    }
    else {
        /* Full mem base mode has LSB = 0 */
        assert(MEM_BASE_MODE(mem_base) == 0);
        DebugMessage(M64MSG_INFO, "Using full mem base");
    }

    return mem_base;
}

void release_mem_base(void* mem_base)
{
#ifdef _WIN32
    if (MEM_BASE_MODE(mem_base) == 0 && l_mem_base_write_watch)
    {
        VirtualFree(MEM_BASE_PTR(mem_base), 0, MEM_RELEASE);
        l_mem_base_write_watch = 0;
        l_rdram_locked = MB_UNLOCKED;
        memset(l_busy, 0, sizeof(l_busy));
        memset(l_asked, 0, sizeof(l_asked));
    }
    else if (MEM_BASE_MODE(mem_base) == 0)
        _aligned_free(MEM_BASE_PTR(mem_base));
    else
#endif
        free(MEM_BASE_PTR(mem_base));
}

int mem_base_has_extra_rdram(void* mem_base)
{
    return MEM_BASE_MODE(mem_base) == 0;
}

int mem_base_rdram_tracked(void* mem_base)
{
#ifdef _WIN32
    return l_mem_base_write_watch && MEM_BASE_MODE(mem_base) == 0;
#else
    (void)mem_base;
    return 0;
#endif
}

int mem_base_rdram_written_pages(void* mem_base, uint16_t* pages, int reset)
{
#ifdef _WIN32
    enum { PAGES = RDRAM_MAX_SIZE / 4096 };
    static void* addresses[PAGES];
    ULONG_PTR count = PAGES;
    DWORD granularity = 0;
    uint8_t* rdram;
    ULONG_PTR i;
    if (!mem_base_rdram_tracked(mem_base))
        return -1;
    rdram = (uint8_t*)MEM_BASE_PTR(mem_base) + MB_RDRAM_DRAM;
    if (reset)
    {
        if (!mb_fetch_written(rdram, addresses, &count))
        {
            if (l_stamp_seq != 0)
                mb_stamp_reset_pages(rdram, addresses, count);
            return -1;
        }
    }
    else if (GetWriteWatch(0, rdram, RDRAM_MAX_SIZE, addresses, &count, &granularity) != 0 ||
             granularity != 4096 || count > PAGES)
        return -1;
    if (l_owed_count == 0)
    {
        for (i = 0; i < count; ++i)
            pages[i] = (uint16_t)(((const uint8_t*)addresses[i] - rdram) / 4096);
    }
    else
    {
        /* with the pages marks took out of the tracking: the same set, in the same
         * (ascending) order, as the tracking alone would give without marks */
        static uint8_t any[PAGES];
        ULONG_PTR n = 0;
        memcpy(any, l_owed, sizeof(any));
        for (i = 0; i < count; ++i)
        {
            const size_t page = (size_t)((const uint8_t*)addresses[i] - rdram) / 4096;
            if (page < PAGES)
                any[page] = 1;
        }
        for (i = 0; i < PAGES; ++i)
            if (any[i])
                pages[n++] = (uint16_t)i;
        if (reset && l_stamp_seq != 0)
            mb_stamp_reset_pages(rdram, addresses, count);
        if (reset)
            mb_owed_clear();
        return (int)n;
    }
    if (reset && l_stamp_seq != 0)
        mb_stamp_reset_pages(rdram, addresses, count);
    return (int)count;
#else
    (void)mem_base;
    (void)pages;
    (void)reset;
    return -1;
#endif
}

void mem_base_rdram_page_changed(uint32_t page)
{
#ifdef _WIN32
    l_written_in[page] = l_period;
#else
    (void)page;
#endif
}

int mem_base_rdram_reset_written(void* mem_base)
{
#ifdef _WIN32
    if (!mem_base_rdram_tracked(mem_base))
        return 0;
    memset(l_busy, 0, sizeof(l_busy));
    if (l_stamp_seq != 0)
    {
        /* write stamps: the pages this reset forgets, read without a reset first */
        static void* addresses[MB_STAMP_PAGES];
        ULONG_PTR count = MB_STAMP_PAGES;
        DWORD granularity = 0;
        const uint8_t* rdram = (const uint8_t*)MEM_BASE_PTR(mem_base) + MB_RDRAM_DRAM;
        if (GetWriteWatch(0, (PVOID)rdram, RDRAM_MAX_SIZE, addresses, &count, &granularity) == 0 &&
            granularity == 4096 && count <= MB_STAMP_PAGES)
            mb_stamp_reset_pages(rdram, addresses, count);
        else
        {
            int i;
            ++l_stamp_seq;
            for (i = 0; i < MB_STAMP_PAGES; ++i)
                l_page_stamp[i] = l_stamp_seq;
            l_stamp_reset = l_stamp_seq;
        }
    }
    mb_owed_clear();
    return ResetWriteWatch((uint8_t*)MEM_BASE_PTR(mem_base) + MB_RDRAM_DRAM, RDRAM_MAX_SIZE) == 0;
#else
    (void)mem_base;
    return 0;
#endif
}

static uint32_t mb_pages_stamp(void* mem_base, uint32_t first, uint32_t count, uint32_t since, unsigned char* out, int mark)
{
#ifdef _WIN32
    static void* addresses[MB_STAMP_PAGES];
    ULONG_PTR found;
    DWORD granularity = 0;
    const uint8_t* rdram;
    uint32_t now, i;
    if (!mem_base_rdram_tracked(mem_base) || first >= MB_STAMP_PAGES || count == 0)
        return 0;
    if (count > MB_STAMP_PAGES - first)
        count = MB_STAMP_PAGES - first;
    for (i = first; i < first + count; ++i)
    {
        l_asked[i] = 1;
        l_busy[i] = 0;
    }
    if (l_stamp_seq == 0)
    {
        /* first use: what was written before is unknown, so every page was */
        for (i = 0; i < MB_STAMP_PAGES; ++i)
            l_page_stamp[i] = 1;
        l_stamp_reset = 1;
        l_stamp_seq = 1;
    }
    rdram = (const uint8_t*)MEM_BASE_PTR(mem_base) + MB_RDRAM_DRAM;
    if (l_rdram_locked == MB_UNLOCKED)
        mb_lock_rdram((uint8_t*)MEM_BASE_PTR(mem_base) + MB_RDRAM_DRAM);
    found = count;
    /* a mark reads and resets the range's tracking in one call (nothing writes RDRAM between the two):
     * the pages it finds are owed to the next delta save, and a write after the mark shows again */
    if (GetWriteWatch(mark ? WRITE_WATCH_FLAG_RESET : 0, (PVOID)(rdram + (size_t)first * 4096), (SIZE_T)count * 4096,
                      addresses, &found, &granularity) != 0 ||
        granularity != 4096 || found > count)
        return 0;
    now = ++l_stamp_seq;
    for (i = 0; i < (uint32_t)found; ++i)
    {
        const size_t page = (size_t)((const uint8_t*)addresses[i] - rdram) / 4096;
        if (page >= MB_STAMP_PAGES)
            continue;
        /* first sighting since the newest reset, or since a mark took the page out of the tracking */
        if (l_page_stamp[page] <= l_stamp_reset || l_rearmed[page])
            l_page_stamp[page] = now;
        if (mark)
        {
            if (!l_owed[page])
            {
                l_owed[page] = 1;
                ++l_owed_count;
            }
            l_rearmed[page] = 1;
        }
        else
            l_rearmed[page] = 0;
    }
    if (out != NULL)
        for (i = 0; i < count; ++i)
            out[i] = l_page_stamp[first + i] > since;
    return now;
#else
    (void)mem_base;
    (void)first;
    (void)count;
    (void)since;
    (void)out;
    (void)mark;
    return 0;
#endif
}

uint32_t mem_base_pages_written_since(void* mem_base, uint32_t first, uint32_t count, uint32_t since, unsigned char* out)
{
    return mb_pages_stamp(mem_base, first, count, since, out, 0);
}

uint32_t mem_base_pages_mark(void* mem_base, uint32_t first, uint32_t count)
{
    return mb_pages_stamp(mem_base, first, count, 0, NULL, 1);
}

uint32_t mem_base_pages_check(void* mem_base, uint32_t first, uint32_t count, uint32_t since, unsigned char* out)
{
    return mb_pages_stamp(mem_base, first, count, since, out, 1);
}

void mem_base_rdram_relock(void* mem_base, uint32_t first, uint32_t count)
{
#ifdef _WIN32
    if (l_rdram_locked != MB_UNLOCKED && mem_base_rdram_tracked(mem_base) && first < MB_STAMP_PAGES && count <= MB_STAMP_PAGES - first)
        mb_lock_pages((uint8_t*)MEM_BASE_PTR(mem_base) + MB_RDRAM_DRAM, first, count);
#else
    (void)mem_base;
    (void)first;
    (void)count;
#endif
}

void* init_mem_rom(uint32_t size)
{
    if (size > mem_rom_size) {
        mem_rom = realloc(mem_rom, size);
        if (mem_rom == NULL)
            mem_rom_size = 0;
        else
            mem_rom_size = size;
    }

    return mem_rom;
}

void release_mem_rom(void)
{
    if (mem_rom != NULL) {
        free(mem_rom);
        mem_rom = NULL;
    }

    mem_rom_size = 0;
}

uint32_t* mem_base_u32(void* mem_base, uint32_t address)
{
    uint32_t* mem;

    if (MEM_BASE_MODE(mem_base) == 0) {
        /* In full mem base mode, use simple pointer arithmetic
         * except for the rom, which is dynamically allocated 
         */
        if (address >= MM_CART_ROM && (address & UINT32_C(0xfff00000)) != MM_PIF_MEM) {
            mem = (uint32_t*)((uint8_t*)mem_rom + (address - MM_CART_ROM));
        } else {
            mem = (uint32_t*)((uint8_t*)mem_base + address);
        }
    }
    else {
        /* In compressed mem base mode, select appropriate mem_base offset */
        mem_base = MEM_BASE_PTR(mem_base);

        if (address < RDRAM_MAX_SIZE) {
            mem = (uint32_t*)((uint8_t*)mem_base + (address - MM_RDRAM_DRAM + MB_RDRAM_DRAM));
        }
        else if (address >= MM_CART_ROM) {
            if ((address & UINT32_C(0xfff00000)) == MM_PIF_MEM) {
                mem = (uint32_t*)((uint8_t*)mem_base + (address - MM_PIF_MEM + MB_PIF_MEM));
            } else {
                mem = (uint32_t*)((uint8_t*)mem_rom + (address - MM_CART_ROM));
            }
        }
        else if ((address & UINT32_C(0xfe000000)) == MM_DD_ROM) {
            mem = (uint32_t*)((uint8_t*)mem_base + (address - MM_DD_ROM + MB_DD_ROM));
        }
        else if ((address & UINT32_C(0xffffe000)) == MM_RSP_MEM) {
            mem = (uint32_t*)((uint8_t*)mem_base + (address - MM_RSP_MEM + MB_RSP_MEM));
        }
        else {
            mem = NULL;
        }
    }

    return mem;
}

const uint8_t* (*g_rdram_page_view)(uint32_t page) = NULL;
