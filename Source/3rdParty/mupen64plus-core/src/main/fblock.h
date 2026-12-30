/* RMG-K frame buffer read detector (lockstep; on with the Enhanced frame buffer
 * setting, which sets RMGK_FBLOCK=1 and RMGK_FBSPLIT=1; where osal/pagefault.h works;
 * see rmgk_gekko.cpp, "Lockstep frame buffer copies"):
 * the RDRAM pages of the colour buffers the frontend names are kept
 * inaccessible; the first access to a page faults once, is classified (game
 * code in a shown or a hidden frame, host code, read or write) and the page is
 * opened until the next shown frame.
 * With the switch unset none of this is installed. */

#ifndef M64P_MAIN_FBLOCK_H
#define M64P_MAIN_FBLOCK_H

#include <stddef.h>
#include <stdint.h>

#include "api/m64p_types.h"

/* The switch, read once: RMGK_FBLOCK=1 and RMGK_FBSPLIT=1. */
int fblock_enabled(void);

/* plugin.c: wraps the graphics plugin's display list and screen update calls. */
void fblock_wrap_gfx(void);

/* frontend.c, core shutdown: the fault handler goes before the core's code does. */
void fblock_shutdown(void);

/* Host code (savestates, the frontend) that reads RDRAM while pages may be armed. */
void fblock_host_enter(void);
void fblock_host_leave(void);

/* new_dynarec.c (RMGK_FBLOCK=1), lockstep: a learned frame buffer load or one
 * of its paired stores may lie in the guest code [start, start + length). */
int fblock_lk_learned_near(uint32_t start, uint32_t length);
/* new_dynarec.c: put the inline access at pc on its stub (a learned load whose
 * code is unchanged, or one of its paired stores). */
int fblock_lk_site_wanted(uint32_t pc, int store);
/* new_dynarec.c: the C memory functions report accesses while g_fblock_lk_hooks. */
extern int g_fblock_lk_hooks;
/* new_dynarec.c: a lockstep session ended; its patched sites go back at the next compile. */
extern int g_fblock_lk_restore;
void fblock_lk_access(uint32_t pcaddr, uint32_t address, int size, int store, uint64_t value);
/* The bytes at an RDRAM offset as the game sees them: the detector's copy while
 * the page is armed (it equals the page), else RDRAM. Emulation thread. */
const void* fblock_lk_read_ptr(uint32_t offset);

/* lockstep (RMGK_FBLOCK=1): an armed page's copy
 * for the delta save to read instead of faulting; NULL otherwise. */
const uint8_t* fblock_save_view(uint32_t page);
/* lockstep: RDRAM into a save, armed pages from their copy (they cannot have
 * changed), so saves never fault. 0 when lockstep is off: copy RDRAM yourself. */
int fblock_save_rdram(unsigned char* dst, const unsigned char* rdram, size_t bytes);

/* Frontend API (looked up by name). Ranges are RDRAM byte offsets, [start, end). */
/* Lockstep: a hidden frame (rollback re-run) starts. */
EXPORT void CALL RmgkLockRunFrame(int frame);
/* Lockstep: a session starts (on, rollback horizon in frames) or ends. */
EXPORT void CALL RmgkLockSession(int on, int horizon);
/* Lockstep: the session's rollback horizon changed. */
EXPORT void CALL RmgkLockHorizon(int horizon);
/* Lockstep: the match goes on in a new session, whose frames start again at 0. */
EXPORT void CALL RmgkLockRestartFrames(void);
/* 1 if this build can keep the pages inaccessible and find the game's reads (its system and recompiler). */
EXPORT int CALL RmgkLockAvailable(void);
EXPORT int CALL RmgkLockArm(const uint32_t* ranges, int count);
EXPORT void CALL RmgkLockDisarm(void);
/* For the graphics plugin: armed[page] 1 = the page is inaccessible; its bytes are
 * then at shadow + offset. Returns the number of pages (0 when unavailable, as with
 * an interpreter). */
EXPORT int CALL RmgkLockView(const unsigned char** armed, const unsigned char** shadow);
/* stats[0] game reads, [1] game writes, [2] host faults (plugin, frontend),
 * [3] other-thread faults, [4] first game read offset (or -1), [5] armed pages,
 * [6] game read pages, [7] game reads in hidden frames, [8] protection changes,
 * [9] faults between shown frames (not counted as reads); stops counting until
 * the next RmgkLockArm;
 * pages[] gets up to maxPages read page numbers.
 * Clears the counters. Returns the number of game reads. */
EXPORT int CALL RmgkLockTakeStats(long long* stats, int count, uint32_t* pages, int maxPages);

#endif
