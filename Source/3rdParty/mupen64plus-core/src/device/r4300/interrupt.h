/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - interrupt.h                                              *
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

#ifndef M64P_DEVICE_R4300_INTERRUPT_H
#define M64P_DEVICE_R4300_INTERRUPT_H

#include <stddef.h>
#include <stdint.h>

#include "api/m64p_types.h"

struct r4300_core;
struct cp0;
struct interrupt_queue;

void init_interrupt(struct cp0* cp0);

void raise_maskable_interrupt(struct r4300_core* r4300, uint32_t cause_ip);

void gen_interrupt(struct r4300_core* r4300);
void interrupt_rollback_stats_reset(int enabled);
void interrupt_rollback_stats_stop(void);
void interrupt_rollback_stats_fill(m64p_rollback_run_frame_stats* stats);
void r4300_check_interrupt(struct r4300_core* r4300, uint32_t cause_ip, int set_cause);

void translate_event_queue(struct cp0* cp0, unsigned int base);
void remove_event(struct interrupt_queue* q, int type);
void add_interrupt_event_count(struct cp0* cp0, int type, unsigned int count);
void add_interrupt_event(struct cp0* cp0, int type, unsigned int delay);
unsigned int* get_event(const struct interrupt_queue* q, int type);
int get_next_event_type(const struct interrupt_queue* q);
unsigned int add_random_interrupt_time(struct r4300_core* r4300);
void interrupt_set_rollback_input_active(int active);

/* Gives PI and SI interrupts the timing they have in a rollback match, for
 * playing back a recording of one. Stays until it's set again. */
EXPORT void CALL set_rollback_match_timing(int enabled);

void remove_interrupt_event(struct cp0* cp0);

int save_eventqueue_infos(const struct cp0* cp0, char *buf);
void load_eventqueue_infos(struct cp0* cp0, const char *buf, size_t size);

void reset_hard_handler(void* opaque);

void compare_int_handler(void* opaque);
void check_int_handler(void* opaque);
void special_int_handler(void* opaque);
void nmi_int_handler(void* opaque);

#define VI_INT      0x0001
#define COMPARE_INT 0x0002
#define CHECK_INT   0x0004
#define SI_INT      0x0008
#define PI_INT      0x0010
#define SPECIAL_INT 0x0020
#define AI_INT      0x0040
#define SP_INT      0x0080
#define DP_INT      0x0100
#define HW2_INT     0x0200
#define NMI_INT     0x0400
#define RSP_DMA_EVT 0x0800
#define DD_MC_INT   0x1000
#define DD_BM_INT   0x2000
#define DD_DV_INT   0x4000
#define RSP_TSK_EVT 0x8000

#endif /* M64P_DEVICE_R4300_INTERRUPT_H */
