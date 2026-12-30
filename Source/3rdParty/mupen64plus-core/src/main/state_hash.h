/* Section hashes of the machine state a rollback save just captured, RDRAM in
 * 64 KiB chunks. RDRAM is hashed from memory; only 4 KiB pages that delta saves
 * and loads report as changed are hashed again. Nothing here runs unless the
 * frontend calls RmgkStateHash. */

#ifndef M64P_MAIN_STATE_HASH_H
#define M64P_MAIN_STATE_HASH_H

#include <stddef.h>
#include <stdint.h>

#include "api/m64p_types.h"

/* Byte offsets in a rollback save, recorded by savestates_save_m64p while it
 * writes one (STATE_HASH_MARK_*); the hash splits the save at them. */
enum
{
    STATE_HASH_MARK_FIXED = 0,      /* start of the device registers (after the header) */
    STATE_HASH_MARK_SP_REGS,        /* SP registers start */
    STATE_HASH_MARK_SP_REGS_END,    /* SP registers end, SI registers start */
    STATE_HASH_MARK_DP_REGS,        /* DPC and DPS registers start, up to RDRAM */
    STATE_HASH_MARK_RDRAM,          /* RDRAM (or the delta token) starts */
    STATE_HASH_MARK_RDRAM_END,
    STATE_HASH_MARK_SP_END,         /* RSP DMEM/IMEM end */
    STATE_HASH_MARK_PIF_END,        /* PIF RAM end */
    STATE_HASH_MARK_GPR,            /* the 32 GPRs (64-bit) start */
    STATE_HASH_MARK_GPR_END,        /* GPRs end, CP0 registers start */
    STATE_HASH_MARK_LOHI,           /* LO, HI (64-bit each) start */
    STATE_HASH_MARK_LOHI_END,       /* LO, HI end, CP1 registers start */
    STATE_HASH_MARK_CPU_END,        /* after vi.field: CPU, CP0, CP1, TLB entries */
    STATE_HASH_MARK_QUEUE_END,      /* event queue end; using_tlb follows (4 bytes) */
    STATE_HASH_MARK_EXTRA,          /* extra device state block starts */
    STATE_HASH_MARK_JAL,            /* stop_after_jal (4 bytes) */
    STATE_HASH_MARK_EXTRA_END,      /* end of the 4096-byte block */
    STATE_HASH_MARK_AI_END,         /* AI FIFO addresses end */
    STATE_HASH_MARK_SRAM_END,
    STATE_HASH_MARK_EEPROM_END,
    STATE_HASH_MARK_FLASH_END,
    STATE_HASH_MARK_END,            /* extra RAM (u32 size, bytes) ends: the whole save */
    STATE_HASH_MARKS
};

/* savestates.c: the layout of the rollback save just written into `data`
 * (delta 1 = its RDRAM is a delta token). */
void state_hash_set_layout(const void* data, const uint32_t* marks, int delta);

/* rollback_delta.c / savestates.c: RDRAM pages that may differ from the last hash. */
void state_hash_mark_page(unsigned int page);
void state_hash_mark_all(void);
/* main.c, session_controllers.c: the controller paks of the running game, of
 * which rollback saves hold only a netplay session's. clear before a run's
 * paks are set up and when they are released;
 * mempak: the 32 KiB memory pak of controller i (NULL = none); transfer pak:
 * controller i has one (its GB cartridge RAM is read when hashing). */
void state_hash_clear_paks(void);
void state_hash_set_mempak(int i, const uint8_t* data, size_t size);
void state_hash_set_transferpak(int i);

/* Whether the frontend hashes states (it has called RmgkStateHash since the
 * last state_hash_stop); the page bookkeeping is skipped until it does. */
int state_hash_wanted(void);
void state_hash_stop(void);

/* Frontend API (looked up by name).
 *
 * RmgkStateHash: hashes the rollback save `state` of `len` bytes, which must be
 * the save the core wrote last. out[0] = the whole state, out[1 + i] = section i
 * (see RmgkStateHashSectionName).
 * Returns the number of values written to out (1 + sections), 0 when `state` is
 * not the last save or out is too small. */
EXPORT int CALL RmgkStateHash(const unsigned char* state, int len, unsigned long long* out, int count);
/* The name of section i ("RDRAM 0x00000000-0x0000ffff", ...) or NULL past the
 * last one. Sections past the fixed ones and the 128 RDRAM chunks are the RAM
 * past 8 MB in 64 KiB chunks, present only when the game has it. */
EXPORT const char* CALL RmgkStateHashSectionName(int i);
/* What a difference in section i between two PCs means:
 * STATE_HASH_MACHINE: the console runs differently, a desync.
 * STATE_HASH_RDRAM, _RCP, _DEVICE, _SAVES: memory. Can be picture data, which
 *   the graphics plugins may write differently on each PC, or registers that
 *   not every RSP plugin writes.
 * STATE_HASH_IGNORED: can differ between PCs in sync (register bytes the
 *   recompiler leaves unwritten when nothing reads them, the host's clock).
 * -1 past the last section. */
enum
{
    STATE_HASH_IGNORED = 0,
    STATE_HASH_MACHINE = 1,
    STATE_HASH_RDRAM = 2,
    STATE_HASH_RCP = 3,    /* RSP and RDP: registers and RSP memory */
    STATE_HASH_DEVICE = 4, /* controllers and other devices */
    STATE_HASH_SAVES = 5   /* saves and paks */
};
EXPORT int CALL RmgkStateHashSectionKind(int i);

#endif
