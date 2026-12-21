#include "session_controllers.h"

#include "api/callbacks.h"
#include "backends/api/controller_input_backend.h"
#include "backends/api/joybus.h"
#include "backends/api/rumble_backend.h"
#include "backends/api/storage_backend.h"
#include "device/device.h"
#include "device/controllers/game_controller.h"
#include "device/controllers/paks/mempak.h"
#include "device/controllers/paks/rumblepak.h"
#include "device/controllers/paks/transferpak.h"
#include "main/rom.h"
#include "main/util.h"

#include <string.h>

enum { SESSION_PORTS = GAME_CONTROLLERS_COUNT };

/* the table the frontend set for the next run, and whether this run uses it */
static int l_requested = 0;
static int l_active = 0;
static int l_ports = 0;
static unsigned char l_paks[SESSION_PORTS];
static struct device* l_dev = NULL;

/* memory paks: what each holds now and what it held when the run began */
static uint8_t l_mpk[SESSION_PORTS][MEMPAK_SIZE];
static uint8_t l_mpk_boot[SESSION_PORTS][MEMPAK_SIZE];
static uint32_t l_mpk_written = 0;

struct session_mpk_storage
{
    uint8_t* data;
    unsigned int port;
};
static struct session_mpk_storage l_mpk_storages[SESSION_PORTS];

static uint8_t* session_mpk_storage_data(const void* storage)
{
    return ((const struct session_mpk_storage*)storage)->data;
}

static size_t session_mpk_storage_size(const void* storage)
{
    (void)storage;
    return MEMPAK_SIZE;
}

/* Nothing goes to disk (or counts as a save the game made): the write is
 * only noted, so rollback states carry this pak from now on. */
static void session_mpk_storage_save(void* storage, size_t start, size_t size)
{
    (void)start;
    (void)size;
    l_mpk_written |= UINT32_C(1) << ((const struct session_mpk_storage*)storage)->port;
}

static const struct storage_backend_interface l_isession_mpk_storage =
{
    session_mpk_storage_data,
    session_mpk_storage_size,
    session_mpk_storage_save
};

/* The game's rumble writes only set the pak's latch (rumblepak.state). */
static void session_rumble_exec(void* rumble, enum rumble_action action)
{
    (void)rumble;
    (void)action;
}

static const struct rumble_backend_interface l_isession_rumble =
{
    session_rumble_exec
};

/* The session writes every controller read's buttons and stick itself
 * (pif.c), so the core's controller never asks the input plugin. */
static m64p_error session_get_input(void* cin, uint32_t* input)
{
    (void)cin;
    *input = 0;
    return M64ERR_SUCCESS;
}

static const struct controller_input_backend_interface l_isession_input =
{
    session_get_input
};

EXPORT void CALL set_session_controllers(int enabled, int ports, const unsigned char* paks)
{
    size_t i;

    l_requested = enabled != 0;
    if (ports < 0)
        ports = 0;
    if (ports > SESSION_PORTS)
        ports = SESSION_PORTS;
    l_ports = ports;
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        unsigned char pak = (paks != NULL) ? paks[i] : SESSION_PAK_NONE;
        l_paks[i] = (pak == SESSION_PAK_MEMORY || pak == SESSION_PAK_RUMBLE) ? pak : SESSION_PAK_NONE;
    }
}

EXPORT int CALL get_session_rumble_mask(void)
{
    int mask = 0;
    int i;

    if (!l_active || l_dev == NULL)
        return 0;
    for (i = 0; i < l_ports; ++i)
    {
        if (l_paks[i] == SESSION_PAK_RUMBLE && l_dev->rumblepaks[i].state != 0)
            mask |= 1 << i;
    }
    return mask;
}

int session_controllers_active(void)
{
    return l_active;
}

int session_controllers_ports(void)
{
    return l_ports;
}

/* The blank paks of a netplay session before this table existed: four
 * formatted from a zero seed (main.c, open_mpk_file with the save sandbox). */
static void format_session_mempaks(void)
{
    struct xoshiro256pp_state idgen = xoshiro256pp_seed(0);
    size_t i, k;

    for (i = 0; i < SESSION_PORTS; ++i)
    {
        uint32_t serial[6];
        for (k = 0; k < 6; ++k)
            serial[k] = (uint32_t)xoshiro256pp_next(&idgen);
        format_mempak(l_mpk[i], serial, DEFAULT_MEMPAK_DEVICEID, DEFAULT_MEMPAK_BANKS, DEFAULT_MEMPAK_VERSION);
    }
    memcpy(l_mpk_boot, l_mpk, sizeof(l_mpk));
    l_mpk_written = 0;
}

int session_controllers_attach(struct device* dev,
    void* joybus_devices[], const struct joybus_device_interface* ijoybus_devices[])
{
    static const char* const pak_names[] = { "nothing", "a memory pak", "a rumble pak" };
    size_t i;

    l_active = 0;
    l_dev = NULL;
    if (!l_requested)
        return 0;

    format_session_mempaks();
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        void* pak = NULL;
        const struct pak_interface* ipak = NULL;
        unsigned char kind = ((int)i < l_ports) ? l_paks[i] : SESSION_PAK_NONE;

        /* a pak the ROM database says the game can't use stays out, as it
         * does offline (main.c); every machine has the same database */
        if ((kind == SESSION_PAK_MEMORY && !ROM_SETTINGS.mempak) ||
            (kind == SESSION_PAK_RUMBLE && !ROM_SETTINGS.rumble))
            kind = SESSION_PAK_NONE;

        /* every port's paks start alike: their state is in savestates */
        l_mpk_storages[i].data = l_mpk[i];
        l_mpk_storages[i].port = (unsigned int)i;
        init_mempak(&dev->mempaks[i], &l_mpk_storages[i], &l_isession_mpk_storage);
        init_rumblepak(&dev->rumblepaks[i], NULL, &l_isession_rumble);
        dev->rumblepaks[i].state = 0;
        init_transferpak(&dev->transferpaks[i], NULL);
        poweron_transferpak(&dev->transferpaks[i]);

        if (kind == SESSION_PAK_MEMORY)
        {
            pak = &dev->mempaks[i];
            ipak = &g_imempak;
        }
        else if (kind == SESSION_PAK_RUMBLE)
        {
            pak = &dev->rumblepaks[i];
            ipak = &g_irumblepak;
        }

        init_game_controller(&dev->controllers[i], &g_netplay_controller_flavor,
            NULL, &l_isession_input, pak, ipak);
        joybus_devices[i] = &dev->controllers[i];
        ijoybus_devices[i] = &g_ijoybus_device_controller;

        if ((int)i < l_ports)
            DebugMessage(M64MSG_INFO, "Session controller %u has %s plugged in", (unsigned int)i, pak_names[kind]);
    }

    l_dev = dev;
    l_active = 1;
    return 1;
}

void session_controllers_detach(void)
{
    l_active = 0;
    l_requested = 0;
    l_dev = NULL;
    l_mpk_written = 0;
}

uint32_t session_mempak_written_mask(void)
{
    return l_active ? l_mpk_written : 0;
}

const uint8_t* session_mempak_data(size_t port)
{
    return port < SESSION_PORTS ? l_mpk[port] : NULL;
}

size_t session_mempak_size(void)
{
    return MEMPAK_SIZE;
}

void session_mempak_restore(uint32_t mask, const uint8_t* data)
{
    size_t i;

    if (!l_active)
        return;
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        const uint32_t bit = UINT32_C(1) << i;
        if (mask & bit)
        {
            memcpy(l_mpk[i], data, MEMPAK_SIZE);
            data += MEMPAK_SIZE;
        }
        else if (l_mpk_written & bit)
        {
            memcpy(l_mpk[i], l_mpk_boot[i], MEMPAK_SIZE);
        }
    }
    l_mpk_written = mask & ((UINT32_C(1) << SESSION_PORTS) - 1);
}
