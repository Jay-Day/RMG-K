/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - fb.h                                                    *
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

#ifndef M64P_DEVICE_RCP_RDP_FB_H
#define M64P_DEVICE_RCP_RDP_FB_H

#include <stdint.h>

#include "api/m64p_plugin.h"

struct memory;
struct rdram;
struct r4300_core;

enum { FB_INFOS_COUNT = 6 };
enum { FB_DIRTY_PAGES_COUNT = 0x800 };

struct fb
{
    struct memory* mem;
    struct rdram* rdram;
    struct r4300_core* r4300;

    unsigned char dirty_page[FB_DIRTY_PAGES_COUNT];
    FrameBufferInfo infos[FB_INFOS_COUNT];
    unsigned int once;
};

void init_fb(struct fb* fb,
             struct memory* mem,
             struct rdram* rdram,
             struct r4300_core* r4300);

void poweron_fb(struct fb* fb);

void read_rdram_fb(void* opaque, uint32_t address, uint32_t* value);
void write_rdram_fb(void* opaque, uint32_t address, uint32_t value, uint32_t mask);

void protect_framebuffers(struct fb* fb);
void unprotect_framebuffers(struct fb* fb);

void pre_framebuffer_read(struct fb* fb, uint32_t address);
void post_framebuffer_write(struct fb* fb, uint32_t address, uint32_t length);

/* RMG-K DMA write ranges (picture only): RDRAM writes by PI, SP and SI DMA and
 * the HLE RSP (RmgkRspWrote) are noted as (start, length) in a ring with a
 * running sequence; LLE RSP writes are not. The graphics plugin reads it
 * (RmgkDmaWrites) to see what else wrote over its buffers. Never in saved
 * states or hashes; off until the plugin's first read. */
struct rmgk_dma_range { uint32_t start, length; };
void rmgk_dma_note(uint32_t start, uint32_t length);
/* copies up to max ranges noted after sequence since into out, sets *now to the
 * sequence of the last one copied (since when none), returns how many; UINT32_MAX
 * when ranges after since were lost (the ring wrapped): *now is the newest then */
uint32_t rmgk_dma_read(uint32_t since, struct rmgk_dma_range* out, uint32_t max, uint32_t* now);
/* the plugin's page filter: pages[p] != 0 for the 4 KB pages of RDRAM it keeps references of; a write
 * touching none of them is not noted (some games write many audio and data ranges a frame). NULL: the
 * plugin lets go (noting stops until its next read) */
void rmgk_dma_watch(const unsigned char* pages, uint32_t count);
/* 0 while nothing is noted (no plugin read yet); else 1, with the page filter (NULL: all pages) */
int rmgk_dma_watch_get(const unsigned char** pages, uint32_t* count);

#endif
