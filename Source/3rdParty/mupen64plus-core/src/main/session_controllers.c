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
#include "main/state_hash.h"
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

/* Paks that moved (set_session_pak_map): the paks themselves (l_paks, l_mpk
 * and the device's) stay with the port they began in. l_pak_from is that port
 * for the pak each port has now, and l_pak_delay the commands it still
 * answers without it. */
enum { PAK_MOVE_DELAY = 20 };
static uint8_t l_pak_from[SESSION_PORTS] = { 0, 1, 2, 3 };
static uint8_t l_pak_delay[SESSION_PORTS];
static uint8_t l_port_ids[SESSION_PORTS] = { 0, 1, 2, 3 };

/* Ports with a controller plugged in, now and when the run began
 * (set_session_ports_plugged). In a rollback state, SESSION_PORT_UNPLUGGED is
 * set on the l_pak_from of the others. */
enum { ALL_PORTS_PLUGGED = (1 << SESSION_PORTS) - 1, SESSION_PORT_UNPLUGGED = 0x80 };
static int l_plugged = ALL_PORTS_PLUGGED;
static int l_plugged_boot = ALL_PORTS_PLUGGED;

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

/* Connects port i to the pak it has now, or none while it's on its way. */
static void connect_session_pak(size_t i)
{
    struct game_controller* cont = &l_dev->controllers[i];
    const size_t from = l_pak_from[i];
    const unsigned char kind = ((int)from < l_ports && l_pak_delay[i] == 0) ? l_paks[from] : SESSION_PAK_NONE;

    cont->pak = NULL;
    cont->ipak = NULL;
    if (kind == SESSION_PAK_MEMORY)
    {
        cont->pak = &l_dev->mempaks[from];
        cont->ipak = &g_imempak;
    }
    else if (kind == SESSION_PAK_RUMBLE)
    {
        cont->pak = &l_dev->rumblepaks[from];
        cont->ipak = &g_irumblepak;
    }
    /* only the status, which goes by the pak alone: a rollback state doesn't have it */
    cont->flavor->reset(cont);
}

static void reset_session_pak_ports(void)
{
    size_t i;
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        l_pak_from[i] = (uint8_t)i;
        l_pak_delay[i] = 0;
    }
    l_plugged = l_plugged_boot;
}

/* The session writes every controller read's buttons and stick itself
 * (pif.c), so the core's controller never asks the input plugin. */
static m64p_error session_get_input(void* cin, uint32_t* input)
{
    const uint8_t port = *(const uint8_t*)cin;
    if (l_pak_delay[port] > 0 && --l_pak_delay[port] == 0)
        connect_session_pak(port);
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
    l_plugged_boot = ALL_PORTS_PLUGGED;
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

EXPORT void CALL set_session_ports_plugged(int mask)
{
    int changed;
    size_t i;

    mask &= ALL_PORTS_PLUGGED;
    if (!l_active || l_dev == NULL)
    {
        l_plugged_boot = mask;
        return;
    }

    changed = mask ^ l_plugged;
    l_plugged = mask;
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        if (((changed >> i) & 1) == 0)
            continue;
        /* the motor stops with the controller, and one that's plugged in
         * starts out like at power-on */
        l_dev->rumblepaks[l_pak_from[i]].state = 0;
        l_dev->controllers[i].flavor->reset(&l_dev->controllers[i]);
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
        const int from = l_pak_from[i];
        if (from < l_ports && l_paks[from] == SESSION_PAK_RUMBLE && l_dev->rumblepaks[from].state != 0)
            mask |= 1 << i;
    }
    return mask;
}

EXPORT int CALL get_session_pak_map(void)
{
    int map = 0;
    int i;

    if (!l_active || l_dev == NULL)
        return -1;
    for (i = 0; i < SESSION_PORTS; ++i)
        map |= l_pak_from[i] << (2 * i);
    return map;
}

EXPORT int CALL set_session_pak_map(int map)
{
    uint8_t next[SESSION_PORTS];
    uint8_t latches[SESSION_PORTS];
    int seen = 0;
    size_t i;

    if (!l_active || l_dev == NULL || map < 0 || map > 0xff)
        return 0;
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        next[i] = (uint8_t)((map >> (2 * i)) & 3);
        seen |= 1 << next[i];
        /* what the port's motor is doing now */
        latches[i] = l_dev->rumblepaks[l_pak_from[i]].state;
    }
    if (seen != 0xf)
        return 0;

    for (i = 0; i < SESSION_PORTS; ++i)
    {
        const uint8_t from = l_pak_from[i];
        const unsigned char had = (int)from < l_ports ? l_paks[from] : SESSION_PAK_NONE;
        const unsigned char gets = (int)next[i] < l_ports ? l_paks[next[i]] : SESSION_PAK_NONE;
        if (next[i] == from)
            continue;
        l_pak_from[i] = next[i];
        if (had == gets && had != SESSION_PAK_MEMORY)
        {
            /* the same to the game: nothing is pulled, and a motor that's on
             * stays on */
            l_dev->rumblepaks[next[i]].state = latches[i];
        }
        else
        {
            l_dev->rumblepaks[next[i]].state = 0;
            l_pak_delay[i] = PAK_MOVE_DELAY;
        }
        connect_session_pak(i);
        DebugMessage(M64MSG_INFO, "Session controller %u now has the pak port %u began with", (unsigned int)i, (unsigned int)next[i]);
    }
    return 1;
}

int session_controllers_active(void)
{
    return l_active;
}

int session_controllers_ports(void)
{
    return l_ports;
}

int session_controllers_port_plugged(size_t port)
{
    return port < (size_t)l_ports && ((l_plugged >> port) & 1) != 0;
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
    reset_session_pak_ports();
    if (!l_requested)
        return 0;

    format_session_mempaks();
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        void* pak = NULL;
        const struct pak_interface* ipak = NULL;
        /* as given: the one machine that built the table already left out
         * what the ROM database rules out (session_controllers.h), so an
         * edited database here can't split this machine from the others */
        unsigned char kind = ((int)i < l_ports) ? l_paks[i] : SESSION_PAK_NONE;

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
            state_hash_set_mempak((int)i, l_mpk[i], MEMPAK_SIZE);
        }
        else if (kind == SESSION_PAK_RUMBLE)
        {
            pak = &dev->rumblepaks[i];
            ipak = &g_irumblepak;
        }

        init_game_controller(&dev->controllers[i], &g_netplay_controller_flavor,
            &l_port_ids[i], &l_isession_input, pak, ipak);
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
    l_plugged_boot = ALL_PORTS_PLUGGED;
    reset_session_pak_ports();
}

int session_pak_ports_moved(void)
{
    size_t i;

    if (!l_active)
        return 0;
    if (l_plugged != l_plugged_boot)
        return 1;
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        if (l_pak_from[i] != i || l_pak_delay[i] != 0)
            return 1;
    }
    return 0;
}

void session_pak_ports_save(uint8_t data[SESSION_PAK_PORTS_SIZE])
{
    size_t i;

    memcpy(data, l_pak_from, SESSION_PORTS);
    memcpy(data + SESSION_PORTS, l_pak_delay, SESSION_PORTS);
    for (i = 0; i < SESSION_PORTS; ++i)
    {
        if (((l_plugged >> i) & 1) == 0)
            data[i] |= SESSION_PORT_UNPLUGGED;
    }
}

int session_pak_ports_valid(const uint8_t data[SESSION_PAK_PORTS_SIZE])
{
    int seen = 0;
    size_t i;

    for (i = 0; i < SESSION_PORTS; ++i)
    {
        const uint8_t from = data[i] & (uint8_t)~SESSION_PORT_UNPLUGGED;
        if (from >= SESSION_PORTS || data[SESSION_PORTS + i] > PAK_MOVE_DELAY)
            return 0;
        seen |= 1 << from;
    }
    return seen == 0xf;
}

void session_pak_ports_restore(const uint8_t* data)
{
    size_t i;

    if (!l_active || l_dev == NULL || (data == NULL && !session_pak_ports_moved()))
        return;
    reset_session_pak_ports();
    if (data != NULL)
    {
        memcpy(l_pak_delay, data + SESSION_PORTS, SESSION_PORTS);
        l_plugged = 0;
        for (i = 0; i < SESSION_PORTS; ++i)
        {
            l_pak_from[i] = data[i] & (uint8_t)~SESSION_PORT_UNPLUGGED;
            if ((data[i] & SESSION_PORT_UNPLUGGED) == 0)
                l_plugged |= 1 << i;
        }
    }
    for (i = 0; i < SESSION_PORTS; ++i)
        connect_session_pak(i);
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
