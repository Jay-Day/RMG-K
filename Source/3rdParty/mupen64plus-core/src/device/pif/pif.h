/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - pif.h                                                   *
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

#ifndef M64P_DEVICE_SI_PIF_H
#define M64P_DEVICE_SI_PIF_H

#include <stddef.h>
#include <stdint.h>

#include "api/m64p_types.h"
#include "cic.h"

#include "osal/preproc.h"

struct joybus_device_interface;
struct r4300_core;
struct si_controller;

enum { PIF_ROM_SIZE = 0x7c0 };
enum { PIF_RAM_SIZE = 0x40 };
enum { PIF_CHANNELS_COUNT = 5 };

struct pif_channel
{
    void* jbd;
    const struct joybus_device_interface* ijbd;

    uint8_t* tx;
    uint8_t* tx_buf;
    uint8_t* rx;
    uint8_t* rx_buf;
};

struct pif_rollback_stats
{
    uint64_t sync_count;
    uint64_t sync_us;
    uint64_t input_callback_us;
    uint64_t controller_reads;
};

void disable_pif_channel(struct pif_channel* channel);

struct pif
{
    uint8_t* base;
    uint8_t* ram;
    struct pif_channel channels[PIF_CHANNELS_COUNT];

    struct cic cic;

    struct r4300_core* r4300;
    struct si_controller* si;
};

/* The channels as savestates keep them. A channel stays as it was set up when
 * the game later puts other data into PIF RAM, so PIF RAM alone doesn't say
 * how long its command is: layout has the length where PIF RAM says something
 * else, and is 0 when all channels follow from offsets and PIF RAM. */
uint32_t save_pif_channels(const struct pif* pif, int8_t offsets[PIF_CHANNELS_COUNT]);
void load_pif_channels(struct pif* pif, const int8_t offsets[PIF_CHANNELS_COUNT], uint32_t layout);

static osal_inline uint32_t pif_address(uint32_t address)
{
    return (address & 0xfffc);
}


void init_pif(struct pif* pif,
    uint8_t* pif_base,
    void* jbds[PIF_CHANNELS_COUNT],
    const struct joybus_device_interface* ijbds[PIF_CHANNELS_COUNT],
    const uint8_t* ipl3,
    struct r4300_core* r4300,
    struct si_controller* si);

void poweron_pif(struct pif* pif);

void reset_pif(struct pif* pif, unsigned int reset_type);

void setup_channels_format(struct pif* pif);

void read_pif_mem(void* opaque, uint32_t address, uint32_t* value);
void write_pif_mem(void* opaque, uint32_t address, uint32_t value, uint32_t mask);

void process_pif_ram(struct pif* pif);
void update_pif_ram(struct pif* pif);
void pif_begin_rollback_input_frame(void);
void pif_set_rollback_input_callback(m64p_rollback_input_callback callback);
void pif_set_rollback_input_players(int players);
void pif_rollback_stats_reset(void);
void pif_rollback_stats_get(struct pif_rollback_stats* stats);
void pif_rollback_stats_stop(void);

void hw2_int_handler(void* opaque);

#endif
