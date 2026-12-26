/* mupen64plus-input-raphnetraw
 *
 * Copyright (C) 2016 Raphael Assenat
 *
 * An input plugin that lets the game under emulation communicate with
 * the controllers directly using the direct controller communication
 * feature of raphnet V3 adapters[1].
 *
 * [1] http://www.raphnet.net/electronique/gcn64_usb_adapter_gen3/index_en.php
 *
 * Based on the Mupen64plus-input-sdl plugin (original banner below)
 */
/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-input-sdl - plugin.c                                      *
 *   Mupen64Plus homepage: http://code.google.com/p/mupen64plus/           *
 *   Copyright (C) 2008-2011 Richard Goedeken                              *
 *   Copyright (C) 2008 Tillin9                                            *
 *   Copyright (C) 2002 Blight                                             *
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

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define M64P_PLUGIN_PROTOTYPES 1
#include "config.h"
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_plugin.h"
#include "m64p_types.h"
#include "osal_dynamiclib.h"
#include "plugin_front.h"
#include "plugin_back.h"
#include "version.h"


#ifdef __linux__
#endif /* __linux__ */

#include <errno.h>

#define MAX_CONTROLLERS	4

#ifdef PORTS_1_AND_4
static int emu2adap_portmap[MAX_CONTROLLERS] = { 0, 2, 3, 1 };
static const int default_emu2adap_portmap[MAX_CONTROLLERS] = { 0, 2, 3, 1 };
#undef PLUGIN_NAME
#define PLUGIN_NAME "raphnetraw ports 1 and 4"
#else
static int emu2adap_portmap[MAX_CONTROLLERS] = { 0, 1, 2, 3 };
static const int default_emu2adap_portmap[MAX_CONTROLLERS] = { 0, 1, 2, 3 };
#endif

#define EMU_2_ADAP_PORT(a)	((a) == -1 ? -1 : emu2adap_portmap[a])

#define RAPHNETRAW_CONFIG_SECTION "Input-RaphnetRaw"
#define RAPHNETRAW_CONFIG_POLLING_MODE "PollingMode"

static const char *const player_adapter_port_keys[MAX_CONTROLLERS] = {
	"Player1AdapterPort", "Player2AdapterPort", "Player3AdapterPort", "Player4AdapterPort"
};

static ptr_ConfigOpenSection l_ConfigOpenSection = NULL;
static ptr_ConfigSetDefaultInt l_ConfigSetDefaultInt = NULL;
static m64p_handle l_RaphnetConfigSection = NULL;
static ptr_ConfigGetParamInt l_ConfigGetParamInt = NULL;


#if 0
/* definitions of pointers to Core config functions */
ptr_ConfigOpenSection      ConfigOpenSection = NULL;
ptr_ConfigDeleteSection    ConfigDeleteSection = NULL;
ptr_ConfigSaveSection      ConfigSaveSection = NULL;
ptr_ConfigListParameters   ConfigListParameters = NULL;
ptr_ConfigSaveFile         ConfigSaveFile = NULL;
ptr_ConfigSetParameter     ConfigSetParameter = NULL;
ptr_ConfigGetParameter     ConfigGetParameter = NULL;
ptr_ConfigGetParameterHelp ConfigGetParameterHelp = NULL;
ptr_ConfigSetDefaultInt    ConfigSetDefaultInt = NULL;
ptr_ConfigSetDefaultFloat  ConfigSetDefaultFloat = NULL;
ptr_ConfigSetDefaultBool   ConfigSetDefaultBool = NULL;
ptr_ConfigSetDefaultString ConfigSetDefaultString = NULL;
ptr_ConfigGetParamInt      ConfigGetParamInt = NULL;
ptr_ConfigGetParamFloat    ConfigGetParamFloat = NULL;
ptr_ConfigGetParamBool     ConfigGetParamBool = NULL;
ptr_ConfigGetParamString   ConfigGetParamString = NULL;

ptr_ConfigGetSharedDataFilepath ConfigGetSharedDataFilepath = NULL;
ptr_ConfigGetUserConfigPath     ConfigGetUserConfigPath = NULL;
ptr_ConfigGetUserDataPath       ConfigGetUserDataPath = NULL;
ptr_ConfigGetUserCachePath      ConfigGetUserCachePath = NULL;
#endif

/* static data definitions */
static void (*l_DebugCallback)(void *, int, const char *) = NULL;
static void *l_DebugCallContext = NULL;
static int l_PluginInit = 0;

/* Global functions */
static void DebugMessage(int level, const char *message, ...)
{
	char msgbuf[1024];
	va_list args;

	if (!l_DebugCallback) {
		printf("No debug callback!\n");
		return;
	}

	va_start(args, message);
	vsnprintf(msgbuf, sizeof(msgbuf), message, args);

	(*l_DebugCallback)(l_DebugCallContext, level, msgbuf);

	va_end(args);
}

static int load_polling_mode_config(void)
{
    if (!l_RaphnetConfigSection || !l_ConfigSetDefaultInt || !l_ConfigGetParamInt)
        return RAPHNET_POLLING_AUTOMATIC;
    l_ConfigSetDefaultInt(l_RaphnetConfigSection, RAPHNETRAW_CONFIG_POLLING_MODE,
        RAPHNET_POLLING_AUTOMATIC, "0 = Automatic; 1 = Cached / No Pak; 2 = Direct / Pak support");
    return l_ConfigGetParamInt(l_RaphnetConfigSection, RAPHNETRAW_CONFIG_POLLING_MODE);
}

/* Each player's adapter channel (1-4), numbered across all adapters. Player 1
 * defaults to channel 1, and the player who had the channel player 1 takes gets
 * player 1's, as when only player 1's could be set. The others default to 0,
 * which leaves them there; one set reads that channel, even if another player
 * reads it too. */
static void read_port_map_config(int map[MAX_CONTROLLERS])
{
	int port, holder, i;

	memcpy(map, default_emu2adap_portmap, sizeof(default_emu2adap_portmap));

	if (l_RaphnetConfigSection == NULL ||
		l_ConfigSetDefaultInt == NULL ||
		l_ConfigGetParamInt == NULL) {
		return;
	}

	for (i = 0; i < MAX_CONTROLLERS; i++) {
		(*l_ConfigSetDefaultInt)(l_RaphnetConfigSection, player_adapter_port_keys[i], i == 0 ? 1 : 0,
			i == 0 ? "Adapter channel used for emulator controller 1 (1-4)" :
			"Adapter channel used for this emulator controller (1-4; 0 = the one player 1's choice left it)");

		port = (*l_ConfigGetParamInt)(l_RaphnetConfigSection, player_adapter_port_keys[i]);
		if (port < 1 || port > MAX_CONTROLLERS) {
			if (i > 0) continue;
			port = 1;
		}

		if (i == 0) {
			for (holder = 1; holder < MAX_CONTROLLERS; holder++) {
				if (map[holder] == port - 1) {
					map[holder] = map[0];
					break;
				}
			}
		}
		map[i] = port - 1;
	}
}

static void load_port_map_config(void)
{
	read_port_map_config(emu2adap_portmap);
	DebugMessage(M64MSG_INFO, "Raphnet adapter channels for emulator controllers 1-4: %d, %d, %d, %d",
		emu2adap_portmap[0] + 1, emu2adap_portmap[1] + 1, emu2adap_portmap[2] + 1, emu2adap_portmap[3] + 1);
}

/* Optional RMG extensions. The callback only publishes state; UI work is queued
 * by the frontend. Pausing is for exclusive adapter access in controller setup. */
EXPORT void CALL RaphnetSetHealthCallback(void (*callback)(int))
{
    pb_setHealthCallback(callback);
}

/* Rollback's official pad always comes from emulator port zero in a 1v1. */
EXPORT void CALL RaphnetArmButtonHint(uint64_t ticket, unsigned int buttons, pb_hint_callback publish)
{
    pb_armButtonHint(EMU_2_ADAP_PORT(0), ticket, buttons, publish, NULL);
}

EXPORT void CALL RaphnetArmPadSamples(uint64_t ticket, pb_pad_sample_callback sample)
{
    pb_armButtonHint(EMU_2_ADAP_PORT(0), ticket, 0, NULL, sample);
}

/* The same for any emulator controller, for RMG-Input-Mixed, which hands this
 * plugin only the players who use a raphnet adapter. */
EXPORT void CALL RaphnetArmControllerPadSamples(int Control, uint64_t ticket, pb_pad_sample_callback sample)
{
    if (Control < 0 || Control >= MAX_CONTROLLERS) return;
    pb_armButtonHint(EMU_2_ADAP_PORT(Control), ticket, 0, NULL, sample);
}

/* RMG-Input-Mixed: the emulator controllers this plugin plays (bit 0 for
 * controller 1). The others are left out, so they never share a channel. */
static int l_OwnedControllers = 0xf;
EXPORT void CALL RMGKInputSetOwnedControllers(int mask)
{
    l_OwnedControllers = mask & 0xf;
}

/* Rollback netplay asks this once per real frame, just before its controller
 * read: when the cached worker's next result lands. Direct reads have nothing
 * to wait for and return 0. Same contract as RMG-Input's InputGetPadSchedule. */
EXPORT int CALL InputGetPadSchedule(int Control, int *intervalUs, int *dueInUs, int *marginUs)
{
    if (!intervalUs || !dueInUs || !marginUs) return 0;
    *intervalUs = *dueInUs = *marginUs = 0;
    if (Control < 0 || Control >= MAX_CONTROLLERS) return 0;
    return pb_getSchedule(EMU_2_ADAP_PORT(Control), intervalUs, dueInUs, marginUs);
}

/* For rollback netplay's pad_wait log: how long ago, in microseconds, the
 * controller's newest state arrived, or -1. Same contract as RMG-Input's
 * InputGetPadStateAgeUs; atomic reads only. */
EXPORT int CALL InputGetPadStateAgeUs(int Control)
{
    if (Control < 0 || Control >= MAX_CONTROLLERS) return -1;
    return pb_getStateAge(EMU_2_ADAP_PORT(Control));
}

EXPORT void CALL RaphnetEndSession(void)
{
    pb_romClosed();
}

/* RMG-K: the motor of a Rumble Pak in this emulator controller's
 * controller, for the rumble pak an online match emulates in its place
 * (pb_setRumble checks that the pak is one first). */
EXPORT int CALL RMGKInputSetRumble(int Control, int on)
{
    if (Control < 0 || Control >= MAX_CONTROLLERS || !(l_OwnedControllers & (1 << Control))) return 0;
    return pb_setRumble(EMU_2_ADAP_PORT(Control), on);
}

/* RMG-K: the pak in this emulator controller's controller, for the pak an
 * online match gives the player: -1 not known (no controller answering on
 * its channel, no clean answer from the pak, or not this plugin's player), 0
 * none, 1 another pak than a Rumble Pak (a Controller Pak), 2 a Rumble Pak.
 * As the worker last found it while no game ran, with the player's channel as
 * set now; never waits on the USB. */
EXPORT int CALL RMGKInputGetPak(int Control)
{
    int map[MAX_CONTROLLERS];
    if (Control < 0 || Control >= MAX_CONTROLLERS || !(l_OwnedControllers & (1 << Control))) return -1;
    read_port_map_config(map);
    return pb_getSeenPak(map[Control]);
}

EXPORT void CALL RaphnetPauseMonitoring(int pause)
{
    pb_pauseMonitoring(pause);
}

/* Mupen64Plus plugin functions */
EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle CoreLibHandle, void *Context,
                                   void (*DebugCallback)(void *, int, const char *))
{
    ptr_CoreGetAPIVersions CoreAPIVersionFunc;

    int ConfigAPIVersion, DebugAPIVersion, VidextAPIVersion;

    if (l_PluginInit) {
    	return M64ERR_ALREADY_INIT;
	}

	l_DebugCallback = DebugCallback;
	l_DebugCallContext = Context;
	l_OwnedControllers = 0xf;

    /* attach and call the CoreGetAPIVersions function, check Config API version for compatibility */
    CoreAPIVersionFunc = (ptr_CoreGetAPIVersions) osal_dynlib_getproc(CoreLibHandle, "CoreGetAPIVersions");
    if (CoreAPIVersionFunc == NULL)
    {
        DebugMessage(M64MSG_ERROR, "Core emulator broken; no CoreAPIVersionFunc() function found.");
        return M64ERR_INCOMPATIBLE;
    }

    (*CoreAPIVersionFunc)(&ConfigAPIVersion, &DebugAPIVersion, &VidextAPIVersion, NULL);
    if ((ConfigAPIVersion & 0xffff0000) != (CONFIG_API_VERSION & 0xffff0000) || ConfigAPIVersion < CONFIG_API_VERSION)
    {
        DebugMessage(M64MSG_ERROR, "Emulator core Config API (v%i.%i.%i) incompatible with plugin (v%i.%i.%i)",
                VERSION_PRINTF_SPLIT(ConfigAPIVersion), VERSION_PRINTF_SPLIT(CONFIG_API_VERSION));
        return M64ERR_INCOMPATIBLE;
    }
#if 0
    /* Get the core config function pointers from the library handle */
    ConfigOpenSection = (ptr_ConfigOpenSection) osal_dynlib_getproc(CoreLibHandle, "ConfigOpenSection");
    ConfigDeleteSection = (ptr_ConfigDeleteSection) osal_dynlib_getproc(CoreLibHandle, "ConfigDeleteSection");
    ConfigSaveFile = (ptr_ConfigSaveFile) osal_dynlib_getproc(CoreLibHandle, "ConfigSaveFile");
    ConfigSaveSection = (ptr_ConfigSaveSection) osal_dynlib_getproc(CoreLibHandle, "ConfigSaveSection");
    ConfigListParameters = (ptr_ConfigListParameters) osal_dynlib_getproc(CoreLibHandle, "ConfigListParameters");
    ConfigSetParameter = (ptr_ConfigSetParameter) osal_dynlib_getproc(CoreLibHandle, "ConfigSetParameter");
    ConfigGetParameter = (ptr_ConfigGetParameter) osal_dynlib_getproc(CoreLibHandle, "ConfigGetParameter");
    ConfigSetDefaultInt = (ptr_ConfigSetDefaultInt) osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultInt");
    ConfigSetDefaultFloat = (ptr_ConfigSetDefaultFloat) osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultFloat");
    ConfigSetDefaultBool = (ptr_ConfigSetDefaultBool) osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultBool");
    ConfigSetDefaultString = (ptr_ConfigSetDefaultString) osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultString");
    ConfigGetParamInt = (ptr_ConfigGetParamInt) osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamInt");
    ConfigGetParamFloat = (ptr_ConfigGetParamFloat) osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamFloat");
    ConfigGetParamBool = (ptr_ConfigGetParamBool) osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamBool");
    ConfigGetParamString = (ptr_ConfigGetParamString) osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamString");

    ConfigGetSharedDataFilepath = (ptr_ConfigGetSharedDataFilepath) osal_dynlib_getproc(CoreLibHandle, "ConfigGetSharedDataFilepath");
    ConfigGetUserConfigPath = (ptr_ConfigGetUserConfigPath) osal_dynlib_getproc(CoreLibHandle, "ConfigGetUserConfigPath");
    ConfigGetUserDataPath = (ptr_ConfigGetUserDataPath) osal_dynlib_getproc(CoreLibHandle, "ConfigGetUserDataPath");
    ConfigGetUserCachePath = (ptr_ConfigGetUserCachePath) osal_dynlib_getproc(CoreLibHandle, "ConfigGetUserCachePath");

    if (!ConfigOpenSection || !ConfigDeleteSection || !ConfigSaveFile || !ConfigSaveSection || !ConfigSetParameter || !ConfigGetParameter ||
        !ConfigSetDefaultInt || !ConfigSetDefaultFloat || !ConfigSetDefaultBool || !ConfigSetDefaultString ||
        !ConfigGetParamInt   || !ConfigGetParamFloat   || !ConfigGetParamBool   || !ConfigGetParamString ||
        !ConfigGetSharedDataFilepath || !ConfigGetUserConfigPath || !ConfigGetUserDataPath || !ConfigGetUserCachePath)
    {
        DebugMessage(M64MSG_ERROR, "Couldn't connect to Core configuration functions");
        return M64ERR_INCOMPATIBLE;
    }
#endif


    l_ConfigOpenSection = (ptr_ConfigOpenSection) osal_dynlib_getproc(CoreLibHandle, "ConfigOpenSection");
    l_ConfigGetParamInt = (ptr_ConfigGetParamInt) osal_dynlib_getproc(CoreLibHandle, "ConfigGetParamInt");
    l_ConfigSetDefaultInt = (ptr_ConfigSetDefaultInt) osal_dynlib_getproc(CoreLibHandle, "ConfigSetDefaultInt");
    if (l_ConfigOpenSection) l_ConfigOpenSection(RAPHNETRAW_CONFIG_SECTION, &l_RaphnetConfigSection);
	pb_init(DebugMessage);

    l_PluginInit = 1;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
    if (!l_PluginInit) {
		return M64ERR_NOT_INIT;
	}

	pb_shutdown();

	/* reset some local variables */
	l_DebugCallback = NULL;
	l_DebugCallContext = NULL;

    l_PluginInit = 0;

    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type *PluginType, int *PluginVersion, int *APIVersion, const char **PluginNamePtr, int *Capabilities)
{
    /* set version info */
    if (PluginType != NULL)
        *PluginType = M64PLUGIN_INPUT;

    if (PluginVersion != NULL)
        *PluginVersion = PLUGIN_VERSION;

    if (APIVersion != NULL)
        *APIVersion = INPUT_PLUGIN_API_VERSION;

    if (PluginNamePtr != NULL)
        *PluginNamePtr = PLUGIN_NAME;

    if (Capabilities != NULL)
    {
        *Capabilities = 0;
    }

    return M64ERR_SUCCESS;
}

/******************************************************************
  Function: InitiateControllers
  Purpose:  This function initialises how each of the controllers
            should be handled.
  input:    - The handle to the main window.
            - A controller structure that needs to be filled for
              the emulator to know how to handle each controller.
  output:   none
*******************************************************************/
EXPORT void CALL InitiateControllers(CONTROL_INFO ControlInfo)
{
    int i, j, n_controllers, adap_port, shared;


	load_port_map_config();

	n_controllers = pb_scanControllers(load_polling_mode_config());

	if (n_controllers <= 0) {
    	DebugMessage(PB_MSG_ERROR, "No adapters detected\n");
		return;
	}

	for (i=0; i<MAX_CONTROLLERS; i++) {
		adap_port = EMU_2_ADAP_PORT(i);

		if (adap_port < n_controllers && (l_OwnedControllers & (1 << i))) {
			/* Raw traffic (controller pak, rumble) goes only to the first
			 * controller on a channel. One that shares it reads its buttons
			 * and stick, so two emulated controllers never write one pak. */
			shared = 0;
			for (j = 0; j < i; j++) {
				if ((l_OwnedControllers & (1 << j)) && EMU_2_ADAP_PORT(j) == adap_port) shared = 1;
			}
			/* RMG-K: a cached channel's button reads come from the worker. For
			 * a Rumble Pak in its controller the core emulates one, whose motor
			 * writes come to ControllerCommand; another pak (a Controller Pak)
			 * gets the game's pak commands passed to it as a direct channel's
			 * does (raw data, its button reads still answered from the cache).
			 * (An online match emulates its own paks.) */
			const int raw = !shared && pb_usesRawData(adap_port);
			const int cachedPak = !shared && !raw ? pb_cachedPak(adap_port) : 0;
			ControlInfo.Controls[i].RawData = raw || cachedPak == 1 ? 1 : 0;
			ControlInfo.Controls[i].Plugin = cachedPak == 2 ? PLUGIN_RUMBLE_PAK : PLUGIN_NONE;

			/* Setting this is currently required or we
			 * won't be called at all.
			 *
			 * Look at pif.c update_pif_write() to see why.
			 */
			ControlInfo.Controls[i].Present = 1;
		}
	}

    DebugMessage(PB_MSG_INFO, "%s version %i.%i.%i %s(compiled "__DATE__" "__TIME__") initialized.", PLUGIN_NAME, VERSION_PRINTF_SPLIT(PLUGIN_VERSION),
#ifdef _DEBUG
	"DEBUG "
#else
	""
#endif
	);
}


/******************************************************************
  Function: ReadController
  Purpose:  To process the raw data in the pif ram that is about to
            be read.
  input:    - Controller Number (0 to 3) and -1 signalling end of
              processing the pif ram.
            - Pointer of data to be processed.
  output:   none
  note:     This function is only needed if the DLL is allowing raw
            data.
*******************************************************************/
EXPORT void CALL ReadController(int Control, unsigned char *Command)
{
	pb_readController(EMU_2_ADAP_PORT(Control), Command);
}

EXPORT void CALL ControllerCommand(int Control, unsigned char *Command)
{
	pb_controllerCommand(EMU_2_ADAP_PORT(Control), Command);
}

EXPORT void CALL GetKeys( int Control, BUTTONS *Keys )
{
	unsigned int value = 0;

	if (!Keys) {
		return;
	}

	Keys->Value = 0;

	if (pb_getKeys(EMU_2_ADAP_PORT(Control), &value)) {
		Keys->Value = value;
	}
}

/* Optional rollback extension: sample the requested emulator ports together
 * even when player one selected the adapter's second physical port. */
EXPORT void CALL InputGetKeysBatch(int count, BUTTONS *keys)
{
    unsigned int channels = 0, values[MAX_CONTROLLERS] = {0};
    if (!keys || count < 1 || count > MAX_CONTROLLERS) return;
    for (int i = 0; i < count; ++i) channels |= 1u << EMU_2_ADAP_PORT(i);
    pb_getKeysBatch(channels, values);
    for (int i = 0; i < count; ++i) keys[i].Value = values[EMU_2_ADAP_PORT(i)];
}

EXPORT void CALL RomClosed(void)
{
	pb_romClosed();
}

EXPORT int CALL RomOpen(void)
{
	return pb_romOpen() == 0 ? 1 : 0;
}

/******************************************************************
  Function: SDL_KeyDown
  Purpose:  To pass the SDL_KeyDown message from the emulator to the
            plugin.
  input:    keymod and keysym of the SDL_KEYDOWN message.
  output:   none
*******************************************************************/
EXPORT void CALL SDL_KeyDown(int keymod, int keysym)
{
}

/******************************************************************
  Function: SDL_KeyUp
  Purpose:  To pass the SDL_KeyUp message from the emulator to the
            plugin.
  input:    keymod and keysym of the SDL_KEYUP message.
  output:   none
*******************************************************************/
EXPORT void CALL SDL_KeyUp(int keymod, int keysym)
{
}
