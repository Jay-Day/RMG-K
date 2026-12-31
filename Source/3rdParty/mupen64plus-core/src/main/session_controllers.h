#ifndef M64P_MAIN_SESSION_CONTROLLERS_H
#define M64P_MAIN_SESSION_CONTROLLERS_H

/* RMG-K: the controllers of a netplay session.
 *
 * Every machine in a session (and the replay of one) must answer the game's
 * controller commands alike, including the paks'. With a session table set,
 * the core emulates each of the first `ports` controllers itself with the pak
 * the table gives it, whatever this machine's input plugin has: no raw
 * channels, no pak switching, no plugin-driven rumble. The ports past them,
 * and those nobody is on (set_session_ports_plugged), read as absent. Memory
 * paks start blank and formatted the same everywhere, live in memory only, and
 * go in rollback states once written; a rumble pak only keeps its latch, which
 * the frontend reads to drive this machine's own motors. The table is used as given: the frontend leaves out the paks the
 * ROM database rules out (get_rom_database_paks) when it builds one, on the
 * one machine that decides it for all. */

#include "api/m64p_types.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct device;
struct joybus_device_interface;

enum
{
    SESSION_PAK_NONE = 0,
    SESSION_PAK_MEMORY = 1,
    SESSION_PAK_RUMBLE = 2
};

/* Set before M64CMD_EXECUTE: the next emulation run uses this table (or the
 * input plugin's controllers as always when `enabled` is 0). `paks` has 4
 * entries. The run takes it and clears it when it ends. */
EXPORT void CALL set_session_controllers(int enabled, int ports, const unsigned char* paks);

/* Bit i set: port i has a rumble pak that the game has switched on. */
EXPORT int CALL get_session_rumble_mask(void);

/* Which pak each port has, as the port it was in when the run began: bits
 * 2i and 2i+1 for port i. Identity until paks move. */
enum { SESSION_PAK_MAP_IDENTITY = 0xE4 };

/* Move the run's paks to these ports, contents and all. Every machine (and a
 * replay) must do it at the same frame boundary, on the emulation thread. A
 * port whose pak changes has none for its next 20 commands, like the pak
 * switch offline, so the game sees one pulled and the other plugged in; two
 * rumble paks trade places unnoticed. Rollback states carry the map. Setting
 * the map in effect does nothing. Returns 0 when it can't. */
EXPORT int CALL set_session_pak_map(int map);
/* The map in effect, or -1 without session controllers. */
EXPORT int CALL get_session_pak_map(void);

/* Which of the table's ports have a controller plugged in, bit i for port i.
 * After set_session_controllers and before M64CMD_EXECUTE: what the run starts
 * with (every port unless this is called). While it runs: from here on. Every
 * machine (and a replay) must change it at the same controller read, from the
 * callback that supplies that read's inputs; the read already answers with it.
 * A port that isn't plugged in answers nothing, and its rumble pak switches
 * off. Rollback states carry it. Setting what's in effect does nothing. */
EXPORT void CALL set_session_ports_plugged(int mask);

/* The paks the ROM database lets a game have, its entry found the way
 * open_rom finds it (the MD5, 32 hex digits, then the header's CRCs): bit 0
 * a memory pak, bit 1 a rumble pak. Both for a game it doesn't have
 * (rom.c). */
EXPORT int CALL get_rom_database_paks(const char* md5, unsigned int crc1, unsigned int crc2);

/* Whether the current run emulates the session's controllers. */
int session_controllers_active(void);
/* Ports it emulates (the rest read as absent); valid while active. */
int session_controllers_ports(void);
/* Whether port (0-3) is one of them and has a controller plugged in. */
int session_controllers_port_plugged(size_t port);

/* main_run: if a table was set, build the controllers from it and return 1
 * (the device arrays are filled in); 0 leaves them to the usual setup. */
int session_controllers_attach(struct device* dev,
    void* joybus_devices[], const struct joybus_device_interface* ijoybus_devices[]);
/* main_run, on the way out. */
void session_controllers_detach(void);

/* Rollback states: memory paks the game has written since the run began
 * (bit per port), and their bytes. */
uint32_t session_mempak_written_mask(void);
const uint8_t* session_mempak_data(size_t port);
size_t session_mempak_size(void);
/* Load: `data` holds the bytes of each port in `mask`, lowest port first.
 * A port written now but not in `mask` goes back to how the run began. */
void session_mempak_restore(uint32_t mask, const uint8_t* data);

/* Rollback states: which pak each port has and how long the ports they moved
 * to still have none, and which ports are unplugged, once any of it differs
 * from how the run began. */
enum { SESSION_PAK_PORTS_SIZE = 8 };
int session_pak_ports_moved(void);
void session_pak_ports_save(uint8_t data[SESSION_PAK_PORTS_SIZE]);
int session_pak_ports_valid(const uint8_t data[SESSION_PAK_PORTS_SIZE]);
/* Load: NULL for a state in which it was all as the run began. */
void session_pak_ports_restore(const uint8_t* data);

#ifdef __cplusplus
}
#endif

#endif
