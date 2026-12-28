/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - save_source.h                                           *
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

#ifndef M64P_MAIN_SAVE_SOURCE_H
#define M64P_MAIN_SAVE_SOURCE_H

#include <stddef.h>

#include "api/m64p_types.h"
#include "osal/preproc.h"

/* Maps ROM_SETTINGS.savetype to its cartridge m64p_save_data_kind index,
 * or -1 when the ROM uses no cartridge save (Controller Pak or none). */
static osal_inline int main_save_data_kind_for_savetype(unsigned char savetype)
{
    switch (savetype) {
        case SAVETYPE_EEPROM_4K:
        case SAVETYPE_EEPROM_16K:
            return M64SAVEDATA_EEPROM;
        case SAVETYPE_SRAM:
            return M64SAVEDATA_SRAM;
        case SAVETYPE_FLASH_RAM:
            return M64SAVEDATA_FLASHRAM;
        case SAVETYPE_CONTROLLER_PACK:
        case SAVETYPE_NONE:
        default:
            return -1;
    }
}

/* Resolves the save-source code (0 = own save files, 1 = blank,
 * 2 = save supplied by the session) for a ROM with `savetype`. Only the
 * sandbox slot that matches the ROM's own cartridge save kind counts as
 * session-supplied. */
static osal_inline int main_resolve_save_source(
    unsigned char savetype,
    int sandbox_active,
    const size_t sandbox_sizes[M64SAVEDATA_KINDS],
    int disable_save_file_loading)
{
    int kind = main_save_data_kind_for_savetype(savetype);
    if (kind < 0)
        return 1; /* ROM uses no cartridge save (Controller Pak or none) */
    if (sandbox_active) {
        if (sandbox_sizes != NULL && sandbox_sizes[kind] > 0)
            return 2; /* save supplied by the session */
        return 1; /* blank sandboxed save */
    }
    return disable_save_file_loading ? 1 : 0;
}

#endif /* M64P_MAIN_SAVE_SOURCE_H */
