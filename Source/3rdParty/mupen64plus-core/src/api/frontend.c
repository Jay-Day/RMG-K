/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-core - api/frontend.c                                     *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2012 CasualJames                                        *
 *   Copyright (C) 2009 Richard Goedeken                                   *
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

/* This file contains the Core front-end functions which will be exported
 * outside of the core library.
 */

#ifdef USE_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif 
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <md5.h>

#define M64P_CORE_PROTOTYPES 1
#include "callbacks.h"
#include "config.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_types.h"
#include "main/cheat.h"
#include "main/fblock.h"
#include "main/eventloop.h"
#include "main/main.h"
#include "main/rollback_delta.h"
#include "main/rom.h"
#include "main/savestates.h"
#include "main/util.h"
#include "main/version.h"
#include "main/workqueue.h"
#include "main/screenshot.h"
#include "main/netplay.h"
#include "device/r4300/interrupt.h"
#include "plugin/plugin.h"
#include "vidext.h"

/* some local state variables */
static int l_CoreInit = 0;
static int l_ROMOpen = 0;
static int l_DiskOpen = 0;
static int l_CallerUsingSDL = 0;

static uint32_t rollback_sample_input_value(BUTTONS keys)
{
    const uint8_t* bytes = (const uint8_t*)&keys.Value;
    return ((uint32_t)bytes[0] << 24)
        | ((uint32_t)bytes[1] << 16)
        | ((uint32_t)bytes[2] << 8)
        | (uint32_t)bytes[3];
}

static m64p_error rollback_sample_input(m64p_rollback_input_sample* sample)
{
    int i;
    uint32_t* values;

    if (sample == NULL || sample->values == NULL)
        return M64ERR_INPUT_ASSERT;
    if (sample->size != (int)sizeof(uint32_t) || sample->players < 1 || sample->players > 4)
        return M64ERR_INPUT_INVALID;
    if (input.getKeys == NULL)
        return M64ERR_INVALID_STATE;

    values = (uint32_t*)sample->values;
    /* The once-per-frame SDL_PumpEvents() in main_check_inputs() can run long
     * before this read (e.g. before the after-present wait), so refresh the
     * pads here. Returns at once when the joystick subsystem isn't running. */
#ifdef USE_SDL3
    SDL_UpdateJoysticks();
#else
    SDL_JoystickUpdate();
#endif
    BUTTONS keys[4] = {0};
    if (sample->players > 1 && input.getKeysBatch != NULL)
        input.getKeysBatch(sample->players, keys);
    else
        for (i = 0; i < sample->players; ++i)
            input.getKeys(i, &keys[i]);
    for (i = 0; i < sample->players; ++i)
        values[i] = rollback_sample_input_value(keys[i]);

    return M64ERR_SUCCESS;
}

/* functions exported outside of libmupen64plus to front-end application */
EXPORT m64p_error CALL CoreStartup(int APIVersion, const char *ConfigPath, const char *DataPath, void *Context,
                                   void (*DebugCallback)(void *, int, const char *), void *Context2,
                                   void (*StateCallback)(void *, m64p_core_param, int))
{
    if (l_CoreInit)
        return M64ERR_ALREADY_INIT;

    /* check wether the caller has already initialized SDL */
    l_CallerUsingSDL = (SDL_WasInit(0) != 0);

    /* very first thing is to set the callback functions for debug info and state changing*/
    SetDebugCallback(DebugCallback, Context);
    SetStateCallback(StateCallback, Context2);

    /* check front-end's API version */
    if ((APIVersion & 0xffff0000) != (FRONTEND_API_VERSION & 0xffff0000))
    {
        DebugMessage(M64MSG_ERROR, "CoreStartup(): Front-end (API version %i.%i.%i) is incompatible with this core (API %i.%i.%i)",
                     VERSION_PRINTF_SPLIT(APIVersion), VERSION_PRINTF_SPLIT(FRONTEND_API_VERSION));
        return M64ERR_INCOMPATIBLE;
    }

    /* set up the default (dummy) plugins */
    plugin_connect(M64PLUGIN_GFX, NULL);
    plugin_connect(M64PLUGIN_AUDIO, NULL);
    plugin_connect(M64PLUGIN_INPUT, NULL);
    plugin_connect(M64PLUGIN_CORE, NULL);

    savestates_init();

    /* next, start up the configuration handling code by loading and parsing the config file */
    if (ConfigInit(ConfigPath, DataPath) != M64ERR_SUCCESS)
        return M64ERR_INTERNAL;

    /* set default configuration parameter values for Core */
    if (ConfigOpenSection("Core", &g_CoreConfig) != M64ERR_SUCCESS || g_CoreConfig == NULL)
        return M64ERR_INTERNAL;

    if (!main_set_core_defaults())
        return M64ERR_INTERNAL;

    /* allocate base memory */
    g_mem_base = init_mem_base();
    if (g_mem_base == NULL) {
        return M64ERR_NO_MEMORY;
    }

    /* The ROM database contains MD5 hashes, goodnames, and some game-specific parameters */
    romdatabase_open();

    workqueue_init();

    l_CoreInit = 1;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL CoreShutdown(void)
{
    if (!l_CoreInit)
        return M64ERR_NOT_INIT;

    interrupt_set_rollback_input_active(0);

    /* close down some core sub-systems; the work queue first, so a state or
     * screenshot still being written finishes while the config is there */
    romdatabase_close();
    workqueue_shutdown();
    ConfigShutdown();
    savestates_deinit();
    fblock_shutdown();

    /* if the calling code is using SDL, don't shut it down */
    if (!l_CallerUsingSDL)
        SDL_Quit();

    /* deallocate base memory */
    release_mem_base(g_mem_base);
    g_mem_base = NULL;

    /* deallocate rom memory */
    release_mem_rom();

    l_CoreInit = 0;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL CoreAttachPlugin(m64p_plugin_type PluginType, m64p_dynlib_handle PluginLibHandle)
{
    m64p_error rval;

    if (!l_CoreInit)
        return M64ERR_NOT_INIT;
    if (g_EmulatorRunning || (!l_ROMOpen && !l_DiskOpen))
        return M64ERR_INVALID_STATE;

    rval = plugin_connect(PluginType, PluginLibHandle);
    if (rval != M64ERR_SUCCESS)
        return rval;

    rval = plugin_start(PluginType);
    if (rval != M64ERR_SUCCESS)
        return rval;

    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL CoreDetachPlugin(m64p_plugin_type PluginType)
{
    if (!l_CoreInit)
        return M64ERR_NOT_INIT;
    if (g_EmulatorRunning)
        return M64ERR_INVALID_STATE;

    return plugin_connect(PluginType, NULL);
}

EXPORT m64p_error CALL CoreDoCommand(m64p_command Command, int ParamInt, void *ParamPtr)
{
    m64p_error rval;
    int keysym, keymod;

    if (!l_CoreInit)
        return M64ERR_NOT_INIT;

    switch(Command)
    {
        case M64CMD_NOP:
            return M64ERR_SUCCESS;
        case M64CMD_ROM_OPEN:
            if (g_EmulatorRunning || l_DiskOpen || l_ROMOpen)
                return M64ERR_INVALID_STATE;
            // ROM buffer size must be divisible by 4 to avoid out-of-bounds read in swap_copy_rom (v64/n64 formats)
            if (ParamPtr == NULL || ParamInt < 4096 || ParamInt > CART_ROM_MAX_SIZE)
                return M64ERR_INPUT_ASSERT;
            rval = open_rom((const unsigned char *) ParamPtr, ParamInt);
            if (rval == M64ERR_SUCCESS)
            {
                l_ROMOpen = 1;
                ScreenshotRomOpen();
                cheat_init(&g_cheat_ctx);
            }
            return rval;
        case M64CMD_ROM_CLOSE:
            if (g_EmulatorRunning || !l_ROMOpen)
                return M64ERR_INVALID_STATE;
            l_ROMOpen = 0;
            cheat_delete_all(&g_cheat_ctx);
            cheat_uninit(&g_cheat_ctx);
            return close_rom();
        case M64CMD_DISK_OPEN:
            if (g_EmulatorRunning || l_DiskOpen || l_ROMOpen)
                return M64ERR_INVALID_STATE;
            if (ParamPtr != NULL)
                return M64ERR_INPUT_INVALID;
            rval = open_disk();
            if (rval == M64ERR_SUCCESS)
            {
                l_DiskOpen = 1;
                ScreenshotRomOpen();
                cheat_init(&g_cheat_ctx);
            }
            return rval;
        case M64CMD_DISK_CLOSE:
            if (g_EmulatorRunning || !l_DiskOpen)
                return M64ERR_INVALID_STATE;
            l_DiskOpen = 0;
            cheat_delete_all(&g_cheat_ctx);
            cheat_uninit(&g_cheat_ctx);
            return close_disk();
        case M64CMD_PIF_OPEN:
            if (g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL || ParamInt < 1984 || ParamInt > 2048 || ParamInt % 4 != 0)
                return M64ERR_INPUT_ASSERT;
            return open_pif((const unsigned char *) ParamPtr, ParamInt);
        case M64CMD_ROM_GET_HEADER:
            if (!l_ROMOpen && !l_DiskOpen)
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            if ((int)sizeof(m64p_rom_header) < ParamInt)
                ParamInt = sizeof(m64p_rom_header);
            memcpy(ParamPtr, &ROM_HEADER, ParamInt);
            // Mupen64Plus used to keep a m64p_rom_header with a clean ROM name
            // Keep returning a clean ROM name for backwards compatibility
            if (ParamInt >= 0x20)
            {
                int size = (ParamInt >= 0x20 + 20) ? 20 : (ParamInt - 0x20);
                memcpy((char *)ParamPtr + 0x20, ROM_PARAMS.headername, size);
            }
            return M64ERR_SUCCESS;
        case M64CMD_ROM_GET_SETTINGS:
            if (!l_ROMOpen && !l_DiskOpen)
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            if ((int)sizeof(m64p_rom_settings) < ParamInt)
                ParamInt = sizeof(m64p_rom_settings);
            memcpy(ParamPtr, &ROM_SETTINGS, ParamInt);
            return M64ERR_SUCCESS;
        case M64CMD_ROM_SET_SETTINGS:
            if (g_EmulatorRunning || (!l_ROMOpen && !l_DiskOpen))
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            if ((int)sizeof(m64p_rom_settings) < ParamInt)
                ParamInt = sizeof(m64p_rom_settings);
            memcpy(&ROM_SETTINGS, ParamPtr, ParamInt);
            return M64ERR_SUCCESS;
        case M64CMD_EXECUTE:
            if (g_EmulatorRunning || (!l_ROMOpen && !l_DiskOpen))
                return M64ERR_INVALID_STATE;
            /* print out plugin-related warning messages */
            plugin_check();
            /* the main_run() function will not return until the player has quit the game */
            rval = main_run();
            return rval;
        case M64CMD_ROLLBACK_EXECUTE:
            if (g_EmulatorRunning || (!l_ROMOpen && !l_DiskOpen))
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            main_set_rollback_execute_callbacks((m64p_rollback_execute_callbacks*)ParamPtr);
            plugin_check();
            rval = main_run();
            main_set_rollback_execute_callbacks(NULL);
            return rval;
        case M64CMD_ROLLBACK_RUN_FRAME:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            return main_rollback_run_frame(ParamInt) ? M64ERR_SUCCESS : M64ERR_INVALID_STATE;
        case M64CMD_ROLLBACK_GET_RUN_FRAME_STATS:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            main_get_rollback_run_frame_stats((m64p_rollback_run_frame_stats*)ParamPtr);
            return M64ERR_SUCCESS;
        case M64CMD_STOP:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            /* this stop function is asynchronous.  The emulator may not terminate until later */
            return main_core_state_set(M64CORE_EMU_STATE, M64EMU_STOPPED);
        case M64CMD_PAUSE:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            return main_core_state_set(M64CORE_EMU_STATE, M64EMU_PAUSED);
        case M64CMD_RESUME:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            return main_core_state_set(M64CORE_EMU_STATE, M64EMU_RUNNING);
        case M64CMD_CORE_STATE_QUERY:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            return main_core_state_query((m64p_core_param) ParamInt, (int *) ParamPtr);
        case M64CMD_CORE_STATE_SET:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            return main_core_state_set((m64p_core_param) ParamInt, *((int *)ParamPtr));
        case M64CMD_STATE_LOAD:
            main_state_load((char *) ParamPtr);
            return M64ERR_SUCCESS;
        case M64CMD_STATE_SAVE:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            if (ParamPtr != NULL && (ParamInt < 1 || ParamInt > 3))
                return M64ERR_INPUT_INVALID;
            main_state_save(ParamInt, (char *) ParamPtr);
            return M64ERR_SUCCESS;
        case M64CMD_STATE_SET_SLOT:
            if (ParamInt < 0 || ParamInt > 9)
                return M64ERR_INPUT_INVALID;
            return main_core_state_set(M64CORE_SAVESTATE_SLOT, ParamInt);
        case M64CMD_SEND_SDL_KEYDOWN:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            keysym = ParamInt & 0xffff;
            keymod = (ParamInt >> 16) & 0xffff;
            event_sdl_keydown(keysym, keymod);
            return M64ERR_SUCCESS;
        case M64CMD_SEND_SDL_KEYUP:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            keysym = ParamInt & 0xffff;
            keymod = (ParamInt >> 16) & 0xffff;
            event_sdl_keyup(keysym, keymod);
            return M64ERR_SUCCESS;
        case M64CMD_SET_FRAME_CALLBACK:
            *(void**)&g_FrameCallback = ParamPtr;
            return M64ERR_SUCCESS;
        case M64CMD_TAKE_NEXT_SCREENSHOT:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            main_take_next_screenshot();
            return M64ERR_SUCCESS;
        case M64CMD_READ_SCREEN:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            if (ParamInt < 0 || ParamInt > 1)
                return M64ERR_INPUT_INVALID;
            return main_read_screen(ParamPtr, ParamInt);
        case M64CMD_RESET:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            if (ParamInt < 0 || ParamInt > 1)
                return M64ERR_INPUT_INVALID;
            return main_reset(ParamInt);
        case M64CMD_ADVANCE_FRAME:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            main_advance_frames(ParamInt > 1 ? ParamInt : 1);
            return M64ERR_SUCCESS;
        case M64CMD_RUN_FRAMES:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            main_run_frames(ParamInt > 1 ? ParamInt : 1, ParamPtr != NULL ? *(int*)ParamPtr : M64FRAME_OUTPUT_ALL);
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_SAVE_STATE:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            /* checksum == ROLLBACK_SAVE_FULL_SENTINEL: spectate keyframe wants a FULL
             * normal-format savestate (TLB LUT included, zeroed) for a cold spectator,
             * not the stripped rollback variant. checksum is an output of the save, so
             * overloading it as an input flag is free (no new command / ABI change). */
            if (((m64p_rollback_state*)ParamPtr)->checksum == ROLLBACK_SAVE_FULL_SENTINEL)
                return savestates_save_full_buffer(
                    &((m64p_rollback_state*)ParamPtr)->buffer,
                    &((m64p_rollback_state*)ParamPtr)->len,
                    &((m64p_rollback_state*)ParamPtr)->checksum,
                    ((m64p_rollback_state*)ParamPtr)->frame) ? M64ERR_SUCCESS : M64ERR_INTERNAL;
            if (((m64p_rollback_state*)ParamPtr)->checksum == ROLLBACK_SAVE_DELTA_SENTINEL)
                return savestates_save_delta_buffer(
                    &((m64p_rollback_state*)ParamPtr)->buffer,
                    &((m64p_rollback_state*)ParamPtr)->len,
                    &((m64p_rollback_state*)ParamPtr)->checksum,
                    ((m64p_rollback_state*)ParamPtr)->frame) ? M64ERR_SUCCESS : M64ERR_INTERNAL;
            return savestates_save_rollback_buffer(
                &((m64p_rollback_state*)ParamPtr)->buffer,
                &((m64p_rollback_state*)ParamPtr)->len,
                &((m64p_rollback_state*)ParamPtr)->checksum,
                ((m64p_rollback_state*)ParamPtr)->frame) ? M64ERR_SUCCESS : M64ERR_INTERNAL;
        case M64CMD_ROLLBACK_LOAD_STATE:
            if (!g_EmulatorRunning)
                return M64ERR_INVALID_STATE;
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            /* checksum == ROLLBACK_LOAD_DEFER_SENTINEL: stage the load for the next safe
             * interrupt boundary instead of loading now. The spectate keyframe path runs
             * this from inside an SI DMA, where a synchronous load corrupts the restored
             * state; deferring matches how normal savestate loads are timed. */
            if (((m64p_rollback_state*)ParamPtr)->checksum == ROLLBACK_LOAD_DEFER_SENTINEL) {
                /* Stash the buffer, then stage it as a normal load job. gen_interrupt's
                 * proven `job==load -> savestates_load()` check (the same path single-player
                 * loads use) drains it at a clean between-blocks boundary; savestates_load()
                 * dispatches savestates_type_rollback_buffer to the stashed buffer. */
                savestates_set_pending_rollback_load(
                    ((m64p_rollback_state*)ParamPtr)->buffer,
                    ((m64p_rollback_state*)ParamPtr)->len);
                savestates_set_job(savestates_job_load, savestates_type_rollback_buffer, NULL);
                DebugMessage(M64MSG_INFO, "RMGK-DEFER: deferred rollback load staged as load job");
                return M64ERR_SUCCESS;
            }
            return savestates_load_rollback_buffer(
                ((m64p_rollback_state*)ParamPtr)->buffer,
                ((m64p_rollback_state*)ParamPtr)->len) ? M64ERR_SUCCESS : M64ERR_INTERNAL;
        case M64CMD_ROLLBACK_FREE_STATE:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            savestates_free_rollback_buffer(ParamPtr);
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_DELTA_SAVES:
            /* ParamInt > 0 starts delta saves over for a session whose loads go back at most
             * that many frames (M64ERR_UNSUPPORTED when this machine can't make them);
             * 0 ends them. */
            if (ParamInt < 0)
                return M64ERR_INPUT_INVALID;
            if (ParamInt == 0)
            {
                rollback_delta_stop();
                return M64ERR_SUCCESS;
            }
            return rollback_delta_start(ParamInt) ? M64ERR_SUCCESS : M64ERR_UNSUPPORTED;
        case M64CMD_ROLLBACK_SET_INPUT_CALLBACK:
            pif_set_rollback_input_callback((m64p_rollback_input_callback)ParamPtr);
            interrupt_set_rollback_input_active(ParamPtr != NULL);
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_SET_INPUT_PLAYERS:
            pif_set_rollback_input_players(ParamInt);
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_SET_DETERMINISTIC:
            g_dev.r4300.randomize_interrupt = ParamInt ? 0 : ConfigGetParamBool(g_CoreConfig, "RandomizeInterrupt");
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_SET_VERBOSE_STATS:
            savestates_set_rollback_verbose_stats(ParamInt != 0);
            main_set_rollback_verbose_stats(ParamInt != 0);
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_SET_TIMESYNC_SCALE:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            main_set_rollback_timesync_scale(*(double*)ParamPtr);
            return M64ERR_SUCCESS;
        case M64CMD_ROLLBACK_SAMPLE_INPUT:
            return rollback_sample_input((m64p_rollback_input_sample*)ParamPtr);
        case M64CMD_ROLLBACK_SET_SAVE_DATA:
            return main_set_save_data((const m64p_save_data*)ParamPtr);
        case M64CMD_ROLLBACK_GET_SAVE_DATA:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            return main_get_save_data((m64p_save_data*)ParamPtr);
        case M64CMD_GET_RDRAM_SIZE:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            *(uint32_t*)ParamPtr = main_get_rdram_size();
            return M64ERR_SUCCESS;
        case M64CMD_GET_SAVE_SOURCE:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_ASSERT;
            if (!l_ROMOpen)
                return M64ERR_INVALID_STATE;
            *(int*)ParamPtr = main_get_save_source();
            return M64ERR_SUCCESS;
        case M64CMD_ROM_PATCH:
            /* Before execution, so the recompiler never sees the old code. */
            if (g_EmulatorRunning || !l_ROMOpen)
                return M64ERR_INVALID_STATE;
            return patch_rom((const m64p_rom_patch*)ParamPtr, ParamInt);
        case M64CMD_ROM_EXTRA_RAM:
            if (g_EmulatorRunning || !l_ROMOpen)
                return M64ERR_INVALID_STATE;
            return set_rom_extra_ram(ParamInt);
        case M64CMD_FRAME_OUTPUT_SET:
            main_set_frame_output(
                (ParamInt & M64FRAME_OUTPUT_VIDEO) != 0,
                (ParamInt & M64FRAME_OUTPUT_AUDIO) != 0,
                (ParamInt & M64FRAME_OUTPUT_PACING) != 0,
                (ParamInt & M64FRAME_OUTPUT_INPUT) != 0);
            return M64ERR_SUCCESS;
        case M64CMD_SET_MEDIA_LOADER:
            if (ParamInt != sizeof(m64p_media_loader) || ParamPtr == NULL)
                return M64ERR_INPUT_INVALID;
            g_media_loader = *(m64p_media_loader*)ParamPtr;
            return M64ERR_SUCCESS;
        case M64CMD_NETPLAY_INIT:
            if (ParamInt < 1 || ParamPtr == NULL)
                return M64ERR_INPUT_INVALID;
            return netplay_start(ParamPtr, ParamInt);
        case M64CMD_NETPLAY_CONTROL_PLAYER:
            if (ParamInt < 1 || ParamInt > 4 || ParamPtr == NULL)
                return M64ERR_INPUT_INVALID;
            if (netplay_register_player(ParamInt - 1, Controls[netplay_next_controller()].Plugin, Controls[netplay_next_controller()].RawData, *(uint32_t*)ParamPtr))
            {
                netplay_set_controller(ParamInt - 1);
                return M64ERR_SUCCESS;
            }
            else
                return M64ERR_INPUT_ASSERT; // player already in use
        case M64CMD_NETPLAY_GET_VERSION:
            if (ParamPtr == NULL)
                return M64ERR_INPUT_INVALID;
            *(uint32_t*)ParamPtr = NETPLAY_CORE_VERSION;
            if (ParamInt == NETPLAY_API_VERSION)
                return M64ERR_SUCCESS;
            else
                return M64ERR_INCOMPATIBLE;
        case M64CMD_NETPLAY_CLOSE:
            return netplay_stop();
        default:
            return M64ERR_INPUT_INVALID;
    }

    return M64ERR_INTERNAL;
}

EXPORT m64p_error CALL CoreOverrideVidExt(m64p_video_extension_functions *VideoFunctionStruct)
{
    if (!l_CoreInit)
        return M64ERR_NOT_INIT;

    return OverrideVideoFunctions(VideoFunctionStruct); /* in vidext.c */
}

EXPORT m64p_error CALL CoreAddCheat(const char *CheatName, m64p_cheat_code *CodeList, int NumCodes)
{
    if (!l_CoreInit)
        return M64ERR_NOT_INIT;
    if (netplay_is_init())
        return M64ERR_INVALID_STATE;
    if (CheatName == NULL || CodeList == NULL)
        return M64ERR_INPUT_ASSERT;
    if (strlen(CheatName) < 1 || NumCodes < 1)
        return M64ERR_INPUT_INVALID;

    if (cheat_add_new(&g_cheat_ctx, CheatName, CodeList, NumCodes))
        return M64ERR_SUCCESS;

    return M64ERR_INPUT_INVALID;
}

EXPORT m64p_error CALL CoreCheatEnabled(const char *CheatName, int Enabled)
{
    if (!l_CoreInit)
        return M64ERR_NOT_INIT;
    if (netplay_is_init())
        return M64ERR_INVALID_STATE;
    if (CheatName == NULL)
        return M64ERR_INPUT_ASSERT;

    if (cheat_set_enabled(&g_cheat_ctx, CheatName, Enabled))
        return M64ERR_SUCCESS;

    return M64ERR_INPUT_INVALID;
}

EXPORT m64p_error CALL CoreGetRomSettings(m64p_rom_settings *RomSettings, int RomSettingsLength, int Crc1, int Crc2)
{
    romdatabase_entry* entry;
    int i;

    if (!l_CoreInit)
        return M64ERR_NOT_INIT;
    if (RomSettings == NULL)
        return M64ERR_INPUT_ASSERT;
    if (RomSettingsLength < (int)sizeof(m64p_rom_settings))
        return M64ERR_INPUT_INVALID;

    /* Look up this ROM in the .ini file and fill in goodname, etc */
    entry = ini_search_by_crc(Crc1, Crc2);
    if (entry == NULL)
        return M64ERR_INPUT_NOT_FOUND;

    strncpy(RomSettings->goodname, entry->goodname, 255);
    RomSettings->goodname[255] = '\0';
    for (i = 0; i < 16; i++)
        sprintf(RomSettings->MD5 + i*2, "%02X", entry->md5[i]);
    RomSettings->MD5[32] = '\0';
    RomSettings->savetype = entry->savetype;
    RomSettings->status = entry->status;
    RomSettings->players = entry->players;
    RomSettings->rumble = entry->rumble;
    RomSettings->transferpak = entry->transferpak;
    RomSettings->mempak = entry->mempak;
    RomSettings->disableextramem = entry->disableextramem;
    RomSettings->countperop = entry->countperop;
    RomSettings->savetype = entry->savetype;
    RomSettings->sidmaduration = entry->sidmaduration;
    RomSettings->aidmamodifier = entry->aidmamodifier;

    return M64ERR_SUCCESS;
}
