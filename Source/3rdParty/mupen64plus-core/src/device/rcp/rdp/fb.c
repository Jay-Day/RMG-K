/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - fb.c                                                    *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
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

#include "fb.h"

#include "api/m64p_types.h"
#include "api/callbacks.h"
#include "device/memory/memory.h"
#include "device/r4300/r4300_core.h"
#include "device/rdram/rdram.h"
#include "osal/preproc.h"
#include "plugin/plugin.h"

#include <string.h>

static osal_inline size_t fb_buffer_size(const FrameBufferInfo* fb_info)
{
    return fb_info->width * fb_info->height * fb_info->size;
}

void pre_framebuffer_read(struct fb* fb, uint32_t address)
{
    if (!fb->infos[0].addr) {
        return;
    }

    size_t i;

    for (i = 0; i < FB_INFOS_COUNT; ++i) {

        /* skip empty fb info */
        if (fb->infos[i].addr == 0) {
            continue;
        }

        /* if address in within a fb and its page is dirty,
         * notify GFX plugin and mark page as not dirty */
        uint32_t begin = fb->infos[i].addr;
        uint32_t end   = fb->infos[i].addr + fb_buffer_size(&fb->infos[i]) - 1;

        if ((address >= begin) && (address <= end) && (fb->dirty_page[address >> 12])) {
            gfx.fBRead(address);
            fb->dirty_page[address >> 12] = 0;
        }
    }
}

void post_framebuffer_write(struct fb* fb, uint32_t address, uint32_t length)
{
    if (!fb->infos[0].addr) {
        return;
    }

    size_t i, j;
    unsigned char size;
    if (length % 4 == 0)
        size = 4;
    else if (length % 2 == 0)
        size = 2;
    else
        size = 1;

    for (i = 0; i < FB_INFOS_COUNT; ++i) {

        /* skip empty fb info */
        if (fb->infos[i].addr == 0) {
            continue;
        }

        /* if address in within a fb notify GFX plugin */
        uint32_t begin = fb->infos[i].addr;
        uint32_t end   = fb->infos[i].addr + fb_buffer_size(&fb->infos[i]) - 1;

        for (j = 0; j < length; j += size) {
            if ((address + j >= begin) && (address + j <= end)) {
                gfx.fBWrite(address + j, size);
            }
        }
    }
}


/* RMG-K DMA write ranges (fb.h). Sequence n lives at l_dma[n % RMGK_DMA_RING]. */
enum { RMGK_DMA_RING = 16384 };
static struct rmgk_dma_range l_dma[RMGK_DMA_RING];
static uint32_t l_dma_seq = 0;      /* newest noted */
static uint32_t l_dma_read = 0;     /* newest the plugin read: never extended after */
static int l_dma_on = 0;
static const unsigned char* l_dma_watch = NULL;
static uint32_t l_dma_watch_pages = 0;

void rmgk_dma_watch(const unsigned char* pages, uint32_t count)
{
    l_dma_watch = pages;
    l_dma_watch_pages = count;
    /* NULL: the plugin lets go of its filter (ROM close, shutdown): nothing is noted until its next read,
     * and the core keeps no pointer into a library that may be unloaded */
    if (pages == NULL)
        l_dma_on = 0;
}

int rmgk_dma_watch_get(const unsigned char** pages, uint32_t* count)
{
    *pages = l_dma_watch;
    *count = l_dma_watch_pages;
    return l_dma_on;
}

void rmgk_dma_note(uint32_t start, uint32_t length)
{
    struct rmgk_dma_range* last;
    if (!l_dma_on || length == 0)
        return;
    start &= 0xffffff;
    if (l_dma_watch != NULL && l_dma_watch_pages != 0)
    {
        uint32_t p = start >> 12;
        uint32_t e = (start + length - 1) >> 12;
        int any = 0;
        if (e >= l_dma_watch_pages)
            e = l_dma_watch_pages - 1;
        for (; p <= e && !any; ++p)
            any = l_dma_watch[p] != 0;
        if (!any)
            return;
    }
    /* a write that continues the newest unread range extends it (HLE RSP pictures, row by row) */
    last = &l_dma[l_dma_seq % RMGK_DMA_RING];
    if (l_dma_seq > l_dma_read && start >= last->start && start <= last->start + last->length) {
        const uint32_t end = start + length;
        if (end > last->start + last->length)
            last->length = end - last->start;
        return;
    }
    ++l_dma_seq;
    l_dma[l_dma_seq % RMGK_DMA_RING].start = start;
    l_dma[l_dma_seq % RMGK_DMA_RING].length = length;
}

uint32_t rmgk_dma_read(uint32_t since, struct rmgk_dma_range* out, uint32_t max, uint32_t* now)
{
    uint32_t n = 0;
    l_dma_on = 1;
    if (since > l_dma_seq || l_dma_seq - since > RMGK_DMA_RING) {
        *now = l_dma_seq;
        l_dma_read = l_dma_seq;
        return UINT32_MAX;
    }
    while (since < l_dma_seq && n < max) {
        ++since;
        out[n++] = l_dma[since % RMGK_DMA_RING];
    }
    *now = since;
    if (since > l_dma_read)
        l_dma_read = since;
    return n;
}

void init_fb(struct fb* fb,
             struct memory* mem,
             struct rdram* rdram,
             struct r4300_core* r4300)
{
    fb->mem = mem;
    fb->rdram = rdram;
    fb->r4300 = r4300;
    /* RMG-K DMA ranges: a new ROM starts with none noted and no filter of the last session's plugin */
    l_dma_on = 0;
    l_dma_watch = NULL;
    l_dma_watch_pages = 0;
}

void poweron_fb(struct fb* fb)
{
    memset(fb->dirty_page, 0, FB_DIRTY_PAGES_COUNT*sizeof(fb->dirty_page[0]));
    memset(fb->infos, 0, FB_INFOS_COUNT*sizeof(fb->infos[0]));
    fb->once = 1;
}

void read_rdram_fb(void* opaque, uint32_t address, uint32_t* value)
{
    struct fb* fb = (struct fb*)opaque;
    pre_framebuffer_read(fb, address);
    read_rdram_dram(fb->rdram, address, value);
}

void write_rdram_fb(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct fb* fb = (struct fb*)opaque;
    write_rdram_dram(fb->rdram, address, value, mask);

    uint32_t addr = address & ~0x3;
    size_t size = 4;

    switch(mask)
    {
    case 0x000000ff:
        addr += (3 ^ S8);
        size = 1;
        break;

    case 0x0000ff00:
        addr += (2 ^ S8);
        size = 1;
        break;

    case 0x00ff0000:
        addr += (1 ^ S8);
        size = 1;
        break;

    case 0xff000000:
        addr += (0 ^ S8);
        size = 1;
        break;

    case 0x0000ffff:
        addr += (2 ^ S16);
        size = 2;
        break;

    case 0xffff0000:
        addr += (0 ^ S16);
        size = 2;
        break;

    case 0xffffff00:
        addr += (0 ^ Sh16);
        size = 3;
        break;

    case 0x00ffffff:
        addr += (1 ^ Sh16);
        size = 3;
        break;

    case 0xffffffff:
        addr += 0;
        size = 4;
        break;

    default:
        DebugMessage(M64MSG_WARNING, "Unknown mask %08x !!!", mask);
    }

    post_framebuffer_write(fb, addr, size);
}


#define R(x) read_ ## x
#define W(x) write_ ## x
#define RW(x) R(x), W(x)

void protect_framebuffers(struct fb* fb)
{
    size_t i, j;
    struct mem_mapping fb_mapping = { 0, 0, M64P_MEM_RDRAM, { fb, RW(rdram_fb) } };

    /* check API support */
    if (!(gfx.fBGetFrameBufferInfo && gfx.fBRead && gfx.fBWrite)
        || fb->r4300->emumode == EMUMODE_DYNAREC /* Dynarecs currently miss some of the read/writes needed for FBInfo */) {
        return;
    }

    /* ask fb info to gfx plugin */
    gfx.fBGetFrameBufferInfo(fb->infos);

    /* return early if not FB info is present */
    if (fb->infos[0].addr == 0) {
        return;
    }

    for (i = 0; i < FB_INFOS_COUNT; ++i) {

        /* skip empty fb info */
        if (fb->infos[i].addr == 0) {
            continue;
        }

        /* map fb rw handlers */
        fb_mapping.begin = fb->infos[i].addr;
        fb_mapping.end   = fb->infos[i].addr + fb_buffer_size(&fb->infos[i]) - 1;
        apply_mem_mapping(fb->mem, &fb_mapping);

        /* mark all pages that are within a fb as dirty */
        for (j = fb_mapping.begin >> 12; j <= (fb_mapping.end >> 12); ++j) {
            fb->dirty_page[j] = 1;
        }

        /* disable dynarec "fast memory" code generation to avoid direct memory accesses */
        if (fb->once) {
            fb->once = 0;
#ifndef NEW_DYNAREC
            fb->r4300->recomp.fast_memory = 0;
#endif

            /* also need to invalidate cached code to regen non fast memory code path */
            invalidate_r4300_cached_code(fb->r4300, 0, 0);
        }
    }
}

void unprotect_framebuffers(struct fb* fb)
{
    size_t i;
    struct mem_mapping ram_mapping = { 0, 0, M64P_MEM_RDRAM, { fb->rdram, RW(rdram_dram) } };

    /* return early if FB info is not supported or empty */
    if (!fb->infos[0].addr) {
        return;
    }

    for (i = 0; i < FB_INFOS_COUNT; ++i) {

        /* skip empty fb info */
        if (fb->infos[i].addr == 0) {
            continue;
        }

        /* restore ram rw handlers */
        ram_mapping.begin = fb->infos[i].addr;
        ram_mapping.end   = fb->infos[i].addr + fb_buffer_size(&fb->infos[i]) - 1;
        apply_mem_mapping(fb->mem, &ram_mapping);
    }
}
