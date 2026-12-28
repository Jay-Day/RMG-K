/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - plugin.c                                        *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
 *   Copyright (C) 2009 Richard Goedeken                                   *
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

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "common.h"
#include "hle.h"
#include "hle_internal.h"
#include "hle_external.h"
#include "naudio_mix.h"

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_common.h"
#include "m64p_config.h"
#include "m64p_frontend.h"
#include "m64p_plugin.h"
#include "m64p_types.h"

#include "osal_dynamiclib.h"

#define CONFIG_API_VERSION       0x020100
#define CONFIG_PARAM_VERSION     1.00

#define RSP_API_VERSION   0x20000
#define RSP_HLE_VERSION        0x020600
#define RSP_PLUGIN_API_VERSION 0x020000

#define RSP_HLE_CONFIG_SECTION "Rsp-HLE"
#define RSP_HLE_CONFIG_VERSION "Version"
#define RSP_HLE_CONFIG_FALLBACK "RspFallback"
#define RSP_HLE_CONFIG_HLE_GFX  "DisplayListToGraphicsPlugin"
#define RSP_HLE_CONFIG_HLE_AUD  "AudioListToAudioPlugin"


#define VERSION_PRINTF_SPLIT(x) (((x) >> 16) & 0xffff), (((x) >> 8) & 0xff), ((x) & 0xff)

/* Handy macro to avoid code bloat when loading symbols */
#define GET_FUNC(type, field, name) \
    ((field = (type)osal_dynlib_getproc(handle, name)) != NULL)

/* local variables */
static struct hle_t g_hle;
/* RMG-K: the core's RmgkRspWrote (picture only; NULL with another core) */
typedef void (*ptr_RmgkRspWrote)(unsigned int start, unsigned int length);
static ptr_RmgkRspWrote l_RmgkRspWrote = NULL;
/* the core's RmgkDmaWatchGet: read at each task's start; writes on pages the graphics plugin keeps no
 * reference of are not collected (a game's audio can make many small stores a frame) */
typedef int (*ptr_RmgkDmaWatchGet)(const unsigned char** pages, unsigned int* count);
static ptr_RmgkDmaWatchGet l_RmgkDmaWatchGet = NULL;
static int l_watch_on = 1;
static const unsigned char* l_watch = NULL;
static unsigned int l_watch_pages = 0;
static void (*l_CheckInterrupts)(void) = NULL;
static void (*l_ProcessDlistList)(void) = NULL;
static void (*l_ProcessAlistList)(void) = NULL;
static void (*l_ProcessRdpList)(void) = NULL;
static void (*l_ShowCFB)(void) = NULL;
static void (*l_DebugCallback)(void *, int, const char *) = NULL;
static void *l_DebugCallContext = NULL;
static m64p_dynlib_handle l_CoreHandle = NULL;
static int l_PluginInit = 0;

static m64p_handle l_ConfigRspHle;
static m64p_dynlib_handle l_RspFallback;
static ptr_InitiateRSP l_InitiateRSP = NULL;
static ptr_DoRspCycles l_DoRspCycles = NULL;
static ptr_RomClosed l_RomClosed = NULL;
static ptr_PluginShutdown l_PluginShutdown = NULL;

/* definitions of pointers to Core functions */
static ptr_ConfigOpenSection      ConfigOpenSection = NULL;
static ptr_ConfigDeleteSection    ConfigDeleteSection = NULL;
static ptr_ConfigSetParameter     ConfigSetParameter = NULL;
static ptr_ConfigGetParameter     ConfigGetParameter = NULL;
static ptr_ConfigSetDefaultInt    ConfigSetDefaultInt = NULL;
static ptr_ConfigSetDefaultFloat  ConfigSetDefaultFloat = NULL;
static ptr_ConfigSetDefaultBool   ConfigSetDefaultBool = NULL;
static ptr_ConfigSetDefaultString ConfigSetDefaultString = NULL;
static ptr_ConfigGetParamInt      ConfigGetParamInt = NULL;
static ptr_ConfigGetParamFloat    ConfigGetParamFloat = NULL;
static ptr_ConfigGetParamBool     ConfigGetParamBool = NULL;
static ptr_ConfigGetParamString   ConfigGetParamString = NULL;
static ptr_CoreDoCommand          CoreDoCommand = NULL;

/* local function */
static void teardown_rsp_fallback()
{
    if (l_RspFallback != NULL) {
        (*l_PluginShutdown)();
        osal_dynlib_close(l_RspFallback);
    }

    l_RspFallback = NULL;
    l_DoRspCycles = NULL;
    l_InitiateRSP = NULL;
    l_RomClosed = NULL;
    l_PluginShutdown = NULL;
}

static void setup_rsp_fallback(const char* rsp_fallback_path)
{
    m64p_dynlib_handle handle = NULL;

    /* reset rsp fallback */
    teardown_rsp_fallback();

    if (rsp_fallback_path == NULL || strlen(rsp_fallback_path) == 0) {
        HleInfoMessage(NULL, "RSP Fallback disabled !");
        return;
    }

    /* load plugin */
    if (osal_dynlib_open(&handle, rsp_fallback_path) != M64ERR_SUCCESS) {
        HleErrorMessage(NULL, "Can't load library: %s", rsp_fallback_path);
        return;
    }

    /* call the GetVersion function for the plugin and check compatibility */
    ptr_PluginGetVersion PluginGetVersion = (ptr_PluginGetVersion) osal_dynlib_getproc(handle, "PluginGetVersion");
    if (PluginGetVersion == NULL)
    {
        HleErrorMessage(NULL, "library '%s' is not a Mupen64Plus library.", rsp_fallback_path);
        goto close_handle;
    }

    m64p_plugin_type plugin_type = (m64p_plugin_type)0;
    int plugin_version = 0;
    const char *plugin_name = NULL;
    int api_version = 0;

    (*PluginGetVersion)(&plugin_type, &plugin_version, &api_version, &plugin_name, NULL);

    if (plugin_type != M64PLUGIN_RSP) {
        HleErrorMessage(NULL, "plugin %s is not an RSP plugin (%u)", plugin_name, plugin_type);
        goto close_handle;
    }

    if ((api_version & 0xffff0000) != (RSP_API_VERSION & 0xffff0000)) {
        HleErrorMessage(NULL, "plugin %s. Version mismatch: %u.%u. Expected >= %u.0",
            plugin_name,
            (uint16_t)(api_version >> 16),
            (uint16_t)(api_version),
            (uint16_t)(RSP_API_VERSION >> 16));
        goto close_handle;
    }

    /* load functions */
    ptr_PluginStartup PluginStartup;

    if (!GET_FUNC(ptr_PluginStartup, PluginStartup, "PluginStartup") ||
        !GET_FUNC(ptr_PluginShutdown, l_PluginShutdown, "PluginShutdown") ||
        !GET_FUNC(ptr_DoRspCycles, l_DoRspCycles, "DoRspCycles") ||
        !GET_FUNC(ptr_InitiateRSP, l_InitiateRSP, "InitiateRSP") ||
        !GET_FUNC(ptr_RomClosed, l_RomClosed, "RomClosed"))
    {
        HleErrorMessage(NULL, "broken RSP plugin; function(s) not found.");
        l_PluginShutdown = NULL;
        l_DoRspCycles = NULL;
        l_InitiateRSP = NULL;
        l_RomClosed = NULL;
        goto close_handle;
    }

    /* call the plugin's initialization function and make sure it starts okay */
    if ((*PluginStartup)(l_CoreHandle, l_DebugCallContext, l_DebugCallback) != M64ERR_SUCCESS) {
        HleErrorMessage(NULL, "Error: %s plugin library '%s' failed to start.", plugin_name, rsp_fallback_path);
        goto close_handle;
    }

    /* OK we're done ! */
    l_RspFallback = handle;
    HleInfoMessage(NULL, "RSP Fallback '%s' loaded successfully !", rsp_fallback_path);
    return;

close_handle:
    osal_dynlib_close(handle);
}

static void DebugMessage(int level, const char *message, va_list args)
{
    char msgbuf[1024];

    if (l_DebugCallback == NULL)
        return;

    vsprintf(msgbuf, message, args);

    (*l_DebugCallback)(l_DebugCallContext, level, msgbuf);
}

/* Global functions needed by HLE core */
void HleVerboseMessage(void* UNUSED(user_defined), const char *message, ...)
{
    va_list args;
    va_start(args, message);
    DebugMessage(M64MSG_VERBOSE, message, args);
    va_end(args);
}

void HleInfoMessage(void* UNUSED(user_defined), const char *message, ...)
{
    va_list args;
    va_start(args, message);
    DebugMessage(M64MSG_INFO, message, args);
    va_end(args);
}

void HleErrorMessage(void* UNUSED(user_defined), const char *message, ...)
{
    va_list args;
    va_start(args, message);
    DebugMessage(M64MSG_ERROR, message, args);
    va_end(args);
}

void HleWarnMessage(void* UNUSED(user_defined), const char *message, ...)
{
    va_list args;
    va_start(args, message);
    DebugMessage(M64MSG_WARNING, message, args);
    va_end(args);
}

void HleCheckInterrupts(void* UNUSED(user_defined))
{
    if (l_CheckInterrupts == NULL)
        return;

    (*l_CheckInterrupts)();
}

void HleProcessDlistList(void* UNUSED(user_defined))
{
    if (l_ProcessDlistList == NULL)
        return;

    (*l_ProcessDlistList)();
}

void HleProcessAlistList(void* UNUSED(user_defined))
{
    if (l_ProcessAlistList == NULL)
        return;

    (*l_ProcessAlistList)();
}

void HleProcessRdpList(void* UNUSED(user_defined))
{
    if (l_ProcessRdpList == NULL)
        return;

    (*l_ProcessRdpList)();
}

void HleShowCFB(void* UNUSED(user_defined))
{
    if (l_ShowCFB == NULL)
        return;

    (*l_ShowCFB)();
}


int HleForwardTask(void* user_defined)
{
    if (l_DoRspCycles == NULL)
        return -1;

    (*l_DoRspCycles)(-1);
    return 0;
}


/* DLL-exported functions */
EXPORT m64p_error CALL PluginStartup(m64p_dynlib_handle CoreLibHandle, void *Context,
                                     void (*DebugCallback)(void *, int, const char *))
{
    ptr_CoreGetAPIVersions CoreAPIVersionFunc;
    int ConfigAPIVersion, DebugAPIVersion, VidextAPIVersion;
    float fConfigParamsVersion = 0.0f;

    if (l_PluginInit)
        return M64ERR_ALREADY_INIT;

    /* first thing is to set the callback function for debug info */
    l_DebugCallback = DebugCallback;
    l_DebugCallContext = Context;

    /* attach and call the CoreGetAPIVersions function, check Config API version for compatibility */
    CoreAPIVersionFunc = (ptr_CoreGetAPIVersions) osal_dynlib_getproc(CoreLibHandle, "CoreGetAPIVersions");
    if (CoreAPIVersionFunc == NULL)
    {
        HleErrorMessage(NULL, "Core emulator broken; no CoreAPIVersionFunc() function found.");
        return M64ERR_INCOMPATIBLE;
    }

    (*CoreAPIVersionFunc)(&ConfigAPIVersion, &DebugAPIVersion, &VidextAPIVersion, NULL);
    if ((ConfigAPIVersion & 0xffff0000) != (CONFIG_API_VERSION & 0xffff0000))
    {
        HleErrorMessage(NULL, "Emulator core Config API (v%i.%i.%i) incompatible with plugin (v%i.%i.%i)",
                VERSION_PRINTF_SPLIT(ConfigAPIVersion), VERSION_PRINTF_SPLIT(CONFIG_API_VERSION));
        return M64ERR_INCOMPATIBLE;
    }

    /* Get the core config function pointers from the library handle */
    ConfigOpenSection = (ptr_ConfigOpenSection) osal_dynlib_getproc(CoreLibHandle, "ConfigOpenSection");
    ConfigDeleteSection = (ptr_ConfigDeleteSection) osal_dynlib_getproc(CoreLibHandle, "ConfigDeleteSection");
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

    if (!ConfigOpenSection || !ConfigDeleteSection || !ConfigSetParameter || !ConfigGetParameter ||
        !ConfigSetDefaultInt || !ConfigSetDefaultFloat || !ConfigSetDefaultBool || !ConfigSetDefaultString ||
        !ConfigGetParamInt   || !ConfigGetParamFloat   || !ConfigGetParamBool   || !ConfigGetParamString)
        return M64ERR_INCOMPATIBLE;

    /* Get core DoCommand function */
    CoreDoCommand = (ptr_CoreDoCommand) osal_dynlib_getproc(CoreLibHandle, "CoreDoCommand");
    if (!CoreDoCommand) {
        return M64ERR_INCOMPATIBLE;
    }

    /* get a configuration section handle */
    if (ConfigOpenSection(RSP_HLE_CONFIG_SECTION, &l_ConfigRspHle) != M64ERR_SUCCESS)
    {
        HleErrorMessage(NULL, "Couldn't open config section '" RSP_HLE_CONFIG_SECTION "'");
        return M64ERR_INPUT_NOT_FOUND;
    }

    /* check the section version number */
    if (ConfigGetParameter(l_ConfigRspHle, RSP_HLE_CONFIG_VERSION, M64TYPE_FLOAT, &fConfigParamsVersion, sizeof(float)) != M64ERR_SUCCESS)
    {
        HleWarnMessage(NULL, "No version number in '" RSP_HLE_CONFIG_SECTION "' config section. Setting defaults.");
        ConfigDeleteSection(RSP_HLE_CONFIG_SECTION);
        ConfigOpenSection(RSP_HLE_CONFIG_SECTION, &l_ConfigRspHle);
    }
    else if (((int) fConfigParamsVersion) != ((int) CONFIG_PARAM_VERSION))
    {
        HleWarnMessage(NULL, "Incompatible version %.2f in '" RSP_HLE_CONFIG_SECTION "' config section: current is %.2f. Setting defaults.", fConfigParamsVersion, (float) CONFIG_PARAM_VERSION);
        ConfigDeleteSection(RSP_HLE_CONFIG_SECTION);
        ConfigOpenSection(RSP_HLE_CONFIG_SECTION, &l_ConfigRspHle);
    }
    else if ((CONFIG_PARAM_VERSION - fConfigParamsVersion) >= 0.0001f)
    {
        /* handle upgrades */
        float fVersion = CONFIG_PARAM_VERSION;
        ConfigSetParameter(l_ConfigRspHle, "Version", M64TYPE_FLOAT, &fVersion);
        HleInfoMessage(NULL, "Updating parameter set version in '" RSP_HLE_CONFIG_SECTION "' config section to %.2f", fVersion);
    }

    /* set the default values for this plugin */
    ConfigSetDefaultFloat(l_ConfigRspHle, RSP_HLE_CONFIG_VERSION, CONFIG_PARAM_VERSION,
        "Mupen64Plus RSP HLE Plugin config parameter version number");
    ConfigSetDefaultString(l_ConfigRspHle, RSP_HLE_CONFIG_FALLBACK, "",
        "Path to a RSP plugin which will be used when encountering an unknown ucode."
        "You can disable this by letting an empty string.");
    ConfigSetDefaultBool(l_ConfigRspHle, RSP_HLE_CONFIG_HLE_GFX, 1,
        "Send display lists to the graphics plugin");
    ConfigSetDefaultBool(l_ConfigRspHle, RSP_HLE_CONFIG_HLE_AUD, 0,
        "Send audio lists to the audio plugin");

    l_CoreHandle = CoreLibHandle;
    l_RmgkRspWrote = (ptr_RmgkRspWrote) osal_dynlib_getproc(CoreLibHandle, "RmgkRspWrote");
    l_RmgkDmaWatchGet = (ptr_RmgkDmaWatchGet) osal_dynlib_getproc(CoreLibHandle, "RmgkDmaWatchGet");

    l_PluginInit = 1;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginShutdown(void)
{
    if (!l_PluginInit)
        return M64ERR_NOT_INIT;

    /* reset some local variable */
    l_DebugCallback = NULL;
    l_DebugCallContext = NULL;
    l_CoreHandle = NULL;

    teardown_rsp_fallback();

    l_PluginInit = 0;
    return M64ERR_SUCCESS;
}

EXPORT m64p_error CALL PluginGetVersion(m64p_plugin_type *PluginType, int *PluginVersion, int *APIVersion, const char **PluginNamePtr, int *Capabilities)
{
    /* set version info */
    if (PluginType != NULL)
        *PluginType = M64PLUGIN_RSP;

    if (PluginVersion != NULL)
        *PluginVersion = RSP_HLE_VERSION;

    if (APIVersion != NULL)
        *APIVersion = RSP_PLUGIN_API_VERSION;

    if (PluginNamePtr != NULL)
        *PluginNamePtr = "Hacktarux/Azimer High-Level Emulation RSP Plugin";

    if (Capabilities != NULL)
        *Capabilities = 0;

    return M64ERR_SUCCESS;
}

/* RMG-K: the RDRAM ranges a task wrote (HleDramWrote), merged while they touch, given to the core at the
 * task's end (RmgkRspWrote; picture only: the graphics plugin learns which bytes changed under its buffers) */
enum { HLE_WROTE_MAX = 16 };
static uint32_t l_wrote_lo[HLE_WROTE_MAX], l_wrote_hi[HLE_WROTE_MAX];
static unsigned int l_wrote_n = 0;

static void hle_wrote_flush(void)
{
    unsigned int i;
    for (i = 0; i < l_wrote_n; ++i)
        l_RmgkRspWrote(l_wrote_lo[i], l_wrote_hi[i] - l_wrote_lo[i]);
    l_wrote_n = 0;
}

void HleDramWrote(void* UNUSED(user_defined), uint32_t address, uint32_t length)
{
    unsigned int i;
    const uint32_t end = address + length;
    if (l_RmgkRspWrote == NULL || length == 0 || !l_watch_on)
        return;
    if (l_watch != NULL && l_watch_pages != 0) {
        uint32_t p = address >> 12, e = (end - 1) >> 12;
        int any = 0;
        if (e >= l_watch_pages)
            e = l_watch_pages - 1;
        for (; p <= e && !any; ++p)
            any = l_watch[p] != 0;
        if (!any)
            return;
    }
    for (i = 0; i < l_wrote_n; ++i) {
        if (address <= l_wrote_hi[i] && end >= l_wrote_lo[i]) {
            if (address < l_wrote_lo[i]) l_wrote_lo[i] = address;
            if (end > l_wrote_hi[i]) l_wrote_hi[i] = end;
            return;
        }
    }
    if (l_wrote_n == HLE_WROTE_MAX)
        hle_wrote_flush();
    l_wrote_lo[l_wrote_n] = address;
    l_wrote_hi[l_wrote_n] = end;
    ++l_wrote_n;
}

EXPORT unsigned int CALL DoRspCycles(unsigned int Cycles)
{
    if (l_RmgkDmaWatchGet != NULL) {
        unsigned int n = 0;
        l_watch_on = l_RmgkDmaWatchGet(&l_watch, &n);
        l_watch_pages = n;
    }
    hle_execute(&g_hle, Cycles != 0);   /* the core passes 0 when a task goes on */
    if (l_wrote_n != 0)
        hle_wrote_flush();
    return Cycles;
}

EXPORT void CALL InitiateRSP(RSP_INFO Rsp_Info, unsigned int* CycleCount)
{
    hle_init(&g_hle,
             Rsp_Info.RDRAM,
             Rsp_Info.DMEM,
             Rsp_Info.IMEM,
             Rsp_Info.MI_INTR_REG,
             Rsp_Info.SP_MEM_ADDR_REG,
             Rsp_Info.SP_DRAM_ADDR_REG,
             Rsp_Info.SP_RD_LEN_REG,
             Rsp_Info.SP_WR_LEN_REG,
             Rsp_Info.SP_STATUS_REG,
             Rsp_Info.SP_DMA_FULL_REG,
             Rsp_Info.SP_DMA_BUSY_REG,
             Rsp_Info.SP_PC_REG,
             Rsp_Info.SP_SEMAPHORE_REG,
             Rsp_Info.DPC_START_REG,
             Rsp_Info.DPC_END_REG,
             Rsp_Info.DPC_CURRENT_REG,
             Rsp_Info.DPC_STATUS_REG,
             Rsp_Info.DPC_CLOCK_REG,
             Rsp_Info.DPC_BUFBUSY_REG,
             Rsp_Info.DPC_PIPEBUSY_REG,
             Rsp_Info.DPC_TMEM_REG,
             NULL);

    l_CheckInterrupts = Rsp_Info.CheckInterrupts;
    l_ProcessDlistList = Rsp_Info.ProcessDlistList;
    l_ProcessAlistList = Rsp_Info.ProcessAlistList;
    l_ProcessRdpList = Rsp_Info.ProcessRdpList;
    l_ShowCFB = Rsp_Info.ShowCFB;

    setup_rsp_fallback(ConfigGetParamString(l_ConfigRspHle, RSP_HLE_CONFIG_FALLBACK));

    g_hle.hle_gfx = ConfigGetParamBool(l_ConfigRspHle, RSP_HLE_CONFIG_HLE_GFX);
    g_hle.hle_aud = ConfigGetParamBool(l_ConfigRspHle, RSP_HLE_CONFIG_HLE_AUD);

    naudio_mix_rom_opened();

    /* notify fallback plugin */
    if (l_InitiateRSP) {
        l_InitiateRSP(Rsp_Info, CycleCount);
    }
}

/* RMG-K: the HLE state one task leaves for a later one, kept in the core's
 * rollback saves (savestates.c). Saved: the audio list buffer, the three audio
 * ucodes' state and the mp3 buffer; not the pointers and settings set by
 * InitiateRSP. Fixed-size integer fields only, so the layout is stable. */
#define RMGK_HLE_STATE_VERSION 1u
struct rmgk_hle_state
{
    uint32_t version;
    uint8_t alist_buffer[sizeof(((struct hle_t*)0)->alist_buffer)];
    struct alist_audio_t alist_audio;
    struct alist_naudio_t alist_naudio;
    struct alist_nead_t alist_nead;
    uint8_t mp3_buffer[sizeof(((struct hle_t*)0)->mp3_buffer)];
};

static void rmgk_hle_state_clear(void)
{
    memset(g_hle.alist_buffer, 0, sizeof(g_hle.alist_buffer));
    memset(&g_hle.alist_audio, 0, sizeof(g_hle.alist_audio));
    memset(&g_hle.alist_naudio, 0, sizeof(g_hle.alist_naudio));
    memset(&g_hle.alist_nead, 0, sizeof(g_hle.alist_nead));
    memset(g_hle.mp3_buffer, 0, sizeof(g_hle.mp3_buffer));
}

EXPORT int CALL RmgkHleStateSize(void)
{
    return (int)sizeof(struct rmgk_hle_state);
}

EXPORT int CALL RmgkHleStateSave(void* out, int size)
{
    struct rmgk_hle_state* s = (struct rmgk_hle_state*)out;
    if (s == NULL || size < (int)sizeof(*s))
        return 0;
    memset(s, 0, sizeof(*s));   /* struct padding too: equal states give equal bytes */
    s->version = RMGK_HLE_STATE_VERSION;
    memcpy(s->alist_buffer, g_hle.alist_buffer, sizeof(s->alist_buffer));
    s->alist_audio = g_hle.alist_audio;
    s->alist_naudio = g_hle.alist_naudio;
    s->alist_nead = g_hle.alist_nead;
    memcpy(s->mp3_buffer, g_hle.mp3_buffer, sizeof(s->mp3_buffer));
    return (int)sizeof(*s);
}

EXPORT int CALL RmgkHleStateLoad(const void* in, int size)
{
    const struct rmgk_hle_state* s = (const struct rmgk_hle_state*)in;
    if (s == NULL || size != (int)sizeof(*s) || s->version != RMGK_HLE_STATE_VERSION)
        return 0;
    memcpy(g_hle.alist_buffer, s->alist_buffer, sizeof(s->alist_buffer));
    g_hle.alist_audio = s->alist_audio;
    g_hle.alist_naudio = s->alist_naudio;
    g_hle.alist_nead = s->alist_nead;
    memcpy(g_hle.mp3_buffer, s->mp3_buffer, sizeof(s->mp3_buffer));
    return 1;
}

EXPORT void CALL RomClosed(void)
{
    g_hle.warned_ucodes_count = 0;
    /* the next game starts from the same state on every PC */
    rmgk_hle_state_clear();
    naudio_mix_rom_closed();

    /* notify fallback plugin */
    if (l_RomClosed) {
        l_RomClosed();
    }
}
