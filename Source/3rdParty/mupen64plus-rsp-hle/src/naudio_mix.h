/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - naudio_mix.h                                    *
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

#ifndef NAUDIO_MIX_H
#define NAUDIO_MIX_H

#include <stdbool.h>
#include <stdint.h>

struct hle_t;

/* true: naudio_mix_command has to see every command of this task, each before
 * the game's own handler runs it, and naudio_mix_voice every ENVMIXER after that */
bool naudio_mix_begin(struct hle_t* hle);
void naudio_mix_command(struct hle_t* hle, uint32_t w1, uint32_t w2);
void naudio_mix_voice(struct hle_t* hle);

void naudio_mix_rom_opened(void);
void naudio_mix_rom_closed(void);

#endif
