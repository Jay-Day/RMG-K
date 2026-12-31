/* RMG-K lockstep frame buffer read detector: the core's part. See fblock.h. */

#define M64P_CORE_PROTOTYPES 1
#include "api/m64p_config.h"
#include "fblock.h"

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>

#include "device/device.h"
#include "device/memory/memory.h"
#include "device/rcp/rdp/fb.h"
#include "main/main.h"
#include "main/rollback_delta.h"
#include "main/rom.h"
#include "plugin/plugin.h"

#include "osal/files.h"
#include "osal/pagefault.h"

#include "device/r4300/cp0.h"
#if defined(NEW_DYNAREC)
#include "device/r4300/new_dynarec/new_dynarec.h"
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

enum { TW_PAGE = 4096, TW_PAGES = RDRAM_MAX_SIZE / TW_PAGE };

/* ---- lockstep read log (RMGK_FBLOCK=1) --------------------------------- */

/* Lockstep read log: which game code reads the watched frame buffer pages, per
 * shown frame. Nothing here changes what the game or the plugin does. Each fault
 * is resolved from the host address to a guest block and instruction
 * (new_dynarec_lk_resolve), or, inside a C memory handler, to the stub's guest pc. */
enum { LK_MAX_EVENTS = 8192, LK_MAX_DUMPED = 256 };
enum { LK_GAME_READ = 0, LK_HIDDEN_READ = 1, LK_WRITE = 2, LK_OUTSIDE = 3, LK_OTHER_THREAD = 4,
       LK_HOST_PLUGIN = 5, LK_HOST_SAVE = 6 };
struct lk_event
{
    uint32_t offset;     /* RDRAM offset of the access */
    uint32_t pc;         /* guest pc (0 unknown) */
    uint32_t block;      /* guest block start (0 unknown) */
    uint32_t slen;
    uint32_t count;      /* CP0 Count at the access (approximate inside a block) */
    unsigned long long exceptions;
    uint32_t rip_mod;    /* via 1: host address minus its module's base */
    uintptr_t module;    /* via 1: that module */
    uint8_t kind;
    uint8_t via;         /* 0 recompiled code, 1 C memory handler (stub), 2 neither */
};
static int l_lk_on = -1;
static FILE* l_lk_log = NULL;
static struct lk_event l_lk_events[LK_MAX_EVENTS];
static int l_lk_event_count = 0;
static long long l_lk_events_lost = 0;
static int l_lk_frame = -1;
static uint32_t l_lk_dumped[LK_MAX_DUMPED];
static int l_lk_dumped_count = 0;

static int lk_on(void)
{
    if (l_lk_on < 0)
    {
        const char* block = getenv("RMGK_FBLOCK");
        const char* split = getenv("RMGK_FBSPLIT");
        const char* path = getenv("RMGK_FBLOCK_LOG");
#ifdef OSAL_PAGEFAULT
        l_lk_on = block != NULL && block[0] == '1' && split != NULL && split[0] == '1';
#else
        l_lk_on = 0;
#endif
        (void)block; (void)split;
        if (l_lk_on && path != NULL && path[0] != '\0')
            l_lk_log = fopen(path, "w");
    }
    return l_lk_on;
}

/* per frame, per (kind, guest pc): how many accesses, the first and last Count,
 * exception count and offset range */
enum { LK_MAX_AGG = 128 };
struct lk_agg
{
    uint32_t pc, block, slen, n;
    uint32_t count_first, count_last;
    unsigned long long exc_first, exc_last;
    uint32_t off_min, off_max;
    uint8_t kind, via;
};
static struct lk_agg l_lk_agg[LK_MAX_AGG];
static int l_lk_agg_count = 0;

static void lk_aggregate(const struct lk_event* e)
{
    int i;
    struct lk_agg* a = NULL;
    for (i = 0; i < l_lk_agg_count; ++i)
        if (l_lk_agg[i].pc == e->pc && l_lk_agg[i].kind == e->kind && l_lk_agg[i].block == e->block)
        {
            a = &l_lk_agg[i];
            break;
        }
    if (a == NULL)
    {
        if (l_lk_agg_count >= LK_MAX_AGG)
            return;
        a = &l_lk_agg[l_lk_agg_count++];
        memset(a, 0, sizeof(*a));
        a->pc = e->pc;
        a->block = e->block;
        a->slen = e->slen;
        a->kind = e->kind;
        a->via = e->via;
        a->count_first = e->count;
        a->exc_first = e->exceptions;
        a->off_min = a->off_max = e->offset;
    }
    ++a->n;
    a->count_last = e->count;
    a->exc_last = e->exceptions;
    if (e->offset < a->off_min) a->off_min = e->offset;
    if (e->offset > a->off_max) a->off_max = e->offset;
}

#ifdef OSAL_PAGEFAULT
static void lk_note(void* ctx, uint32_t offset, int kind)
{
    struct lk_event local;
    struct lk_event* e = &local;
    if (!lk_on())
        return;
    memset(e, 0, sizeof(*e));
    e->offset = offset;
    e->kind = (uint8_t)kind;
    e->exceptions = g_rmgk_exception_count;
    e->via = 2;
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
    {
        struct new_dynarec_lk_where where;
        const struct new_dynarec_hot_state* hot = &g_dev.r4300.new_dynarec_hot_state;
        const unsigned int next = *r4300_cp0_next_interrupt(&g_dev.r4300.cp0);
        if (new_dynarec_lk_resolve(osal_context_ip(ctx), &where))
        {
            const int cc = where.ccreg >= 0 ? (int)(uint32_t)*osal_context_reg(ctx, where.ccreg) : hot->cycle_count;
            e->via = 0;
            e->pc = where.pc;
            e->block = where.start;
            e->slen = where.slen;
            e->count = next + (uint32_t)cc + (uint32_t)(where.ccadj * (int)g_dev.r4300.cp0.count_per_op);
        }
        else
        {
            /* C code: a memory handler called from a read stub (the stub stored
             * the pc), or a DMA; rip_mod tells them apart offline */
            const uintptr_t module = l_lk_log != NULL ? osal_code_module(osal_context_ip(ctx)) : 0;
            e->via = 1;
            e->pc = hot->pcaddr;
            e->count = next + (uint32_t)hot->cycle_count;
            e->rip_mod = module != 0 ? (uint32_t)(osal_context_ip(ctx) - module) : 0xffffffffu;
            e->module = module;
        }
    }
#else
    (void)ctx;
#endif
    lk_aggregate(e);
    if (l_lk_event_count >= LK_MAX_EVENTS)
    {
        ++l_lk_events_lost;
        return;
    }
    l_lk_events[l_lk_event_count++] = *e;
}
#endif

#ifdef OSAL_PAGEFAULT
static void lk_frame_counters(FILE* f);
#endif

static uint32_t lk_code_hash(uint32_t pc);
static uint32_t lk_word(uint32_t pc);

static void lk_dump_block(uint32_t start, uint32_t slen)
{
    uint32_t k, offset;
    const uint32_t* ram = (const uint32_t*)g_dev.rdram.dram;
    for (k = 0; k < (uint32_t)l_lk_dumped_count; ++k)
        if (l_lk_dumped[k] == start)
            return;
    if (l_lk_dumped_count < LK_MAX_DUMPED)
        l_lk_dumped[l_lk_dumped_count++] = start;
    /* KSEG0/KSEG1 RDRAM only; a TLB-mapped block is named, not dumped */
    offset = start & UINT32_C(0x1fffffff);
    if ((start & UINT32_C(0xc0000000)) != UINT32_C(0x80000000) || offset + slen * 4 > RDRAM_MAX_SIZE || ram == NULL)
    {
        fprintf(l_lk_log, "code block=0x%08x slen=%u not_dumped=1\n", start, slen);
        return;
    }
    fprintf(l_lk_log, "code block=0x%08x slen=%u\n", start, slen);
    for (k = 0; k < slen; ++k)
        fprintf(l_lk_log, "w %08x %08x\n", start + k * 4, lk_word(start + k * 4));
}

/* ---- learned loads, pairing and the copy journal ------------------------
 * A learned load is a guest load seen reading a watched frame buffer page, named
 * by its pc and the hash of the code around it. The load and its paired stores go
 * on their existing stubs (new_dynarec.c, lk_patch_site); a paired store that
 * writes the value its load read is a copy and goes in the journal (destination
 * <- source, per frame). Active only during a rollback session (RmgkLockSession). */
enum { LK_MAX_LEARNED = 64, LK_MAX_STORES = 8, LK_MAX_REJECTED = 256, LK_SCAN = 64, LK_SITE_BITS = 12, LK_RING = 256 };
struct lk_learned
{
    uint32_t pc, code;
    uint8_t width, paired, nstores;
    uint8_t ori1;   /* a 16-bit load whose value is stored with bit 0 forced on (ori rt,rs,1) */
    uint8_t ori_check;   /* read from a file: ori1 is found again when its code is in RDRAM */
    uint8_t store_ori;   /* bit s: store_pc[s] stores the ori'd value (its copies' alpha is forced) */
    uint32_t store_pc[LK_MAX_STORES];
    int last_hit;            /* the frame its load last ran (eviction) */
    /* learned at a fault this frame: the frame-end rules (lk_verify) still to pass */
    uint8_t pending;
    uint8_t learn_hidden;    /* learned in a rollback's re-run: judged at the first shown frame that copies with it */
    int learn_frame;
    uint32_t group, block, fault_off;   /* the faulting load's pc (its siblings share it), block, offset */
    uint32_t fault_seq;                 /* when the fault came (l_lk_seq) */
    uint32_t n_in, n_out;               /* its copies from frame buffer pages / from elsewhere in this window */
    /* in-session verification: the shown frames whose copies passed the frame-end rules */
    uint8_t seed;            /* also in the build's seed: never written to the user file */
    int verified, vframe;    /* how many shown frames passed; the last one */
    int copy_frame;          /* the shown frame of copy_seq / src_min / src_max, -1 none */
    uint32_t copy_seq, src_min, src_max;   /* its first copy in that frame (l_lk_seq), its sources */
    uint32_t n_good, n_bad;  /* that frame's copies journaled / dropped by the per-page write order */
};
/* the value in flight from a learned load to its stores */
struct lk_slot
{
    uint8_t valid;
    uint32_t addr;
    uint64_t value;
    uint32_t seq;   /* l_lk_load_seq at the load: a store two loads may feed takes the later one's value */
};
struct lk_rejected
{
    uint32_t pc, code;
    uint8_t fast;           /* back on the fast path (a shared copy routine), not kept on its stub */
    int until;              /* the shown frame it expires at (dynamic rules), INT_MAX: the code's shape (static) */
    /* its stub's calls in shown frame cframe, and how many read watched pages */
    int cframe;
    uint32_t calls, inside;
};
/* how long a dynamic verdict holds (shown frames); then the load may be learned again */
enum { LK_REJECT_FRAMES = 600, LK_VERIFY_FRAMES = 3, LK_GUARD_WINDOW = 300, LK_MAX_FILE = 256 };
/* the user's per-ROM file: entries verified in LK_VERIFY_FRAMES shown frames, or read from it and not failed */
struct lk_file_entry
{
    uint32_t pc, code;
    uint8_t width, nstores;
    uint32_t store_pc[LK_MAX_STORES];
};
struct lk_rec
{
    int frame;
    uint32_t dst, src, len;   /* RDRAM offsets */
    uint32_t tag;             /* loads learned at a fault and not yet checked at a frame end: their group, else 0 */
    uint32_t alpha;           /* 1 if the copy's 16-bit texels were stored with bit 0 forced on;
                               * 2 for a dropped copy (destination only) */
    uint32_t seg;             /* list-start delivery: the display-list interval it was made in (l_lk_seg); records and
                               * rectangles never join across one, so a rectangle handed over at a list start is final */
};
/* the hook's table: learned load pcs and paired store pcs, direct-mapped with
 * linear probing; a pc can appear more than once (two code variants) */
struct lk_site_entry
{
    uint32_t pc;              /* 0: empty */
    int16_t load;             /* index into l_lk_learned */
    uint8_t store;
};
static struct lk_learned l_lk_learned[LK_MAX_LEARNED];
static struct lk_slot l_lk_slot[LK_MAX_LEARNED];
static struct lk_slot l_lk_slot_at[LK_RING][LK_MAX_LEARNED];   /* the slots as frame f began, at f % LK_RING */
static int l_lk_slot_frame[LK_RING];                           /* that frame + 1, 0: none */
static int l_lk_learned_count = 0;
static struct lk_site_entry l_lk_sites[1 << LK_SITE_BITS];
static struct lk_rejected l_lk_rejected[LK_MAX_REJECTED];
static int l_lk_rejected_count = 0;
static struct lk_file_entry l_lk_file[LK_MAX_FILE];
static int l_lk_file_count = 0;
static unsigned char l_lk_ever_want[TW_PAGES];   /* inside a listed frame buffer at some time this session */
static int l_lk_run_hidden = 0;   /* the frame being run is a rollback's re-run */
static long long l_lk_n_guard = 0, l_lk_n_expired = 0, l_lk_n_vfail = 0;   /* per session, on the end line */
static int l_lk_changed = 0;
static int l_lk_learned_now = 0;   /* a load was learned since the last RmgkLockFrameEnd */
/* the frame end's early out (lk_learn_frame): nothing happened and nothing is due */
static int l_lk_activity = 0;          /* a learned load or store ran (lk_access) since the last frame end */
static int l_lk_pending_any = 0;       /* a learned group waits for its frame-end check (lk_verify) */
static int l_lk_reject_next = INT_MAX; /* the earliest shown frame a dynamic verdict expires at (lk_expire) */
static int l_lk_dirty_from = INT_MAX;   /* journal frames from here on changed since RmgkLockTakeRects */
static uint8_t l_lk_wrote[TW_PAGES];   /* a game write fault on the page since the last shown frame began */
/* counts writes, copies and learning faults, for their order */
static uint32_t l_lk_seq = 0;
static int l_lk_wrote_any = 0;
/* Write order per page and per run (a shown frame or a rollback's re-run, l_lk_run_id).
 * A copy is journaled only if its source page had no CPU write in the run before the page's first
 * journaled read, and the page was not opened by a read (then its later writes are not seen). */
static uint32_t l_lk_run_id = 1;
static uint32_t l_lk_pw_run[TW_PAGES], l_lk_pw_seq[TW_PAGES];   /* first CPU write of the run */
static uint32_t l_lk_pr_run[TW_PAGES], l_lk_pr_seq[TW_PAGES];   /* first journaled read of the run */
static uint32_t l_lk_pu_run[TW_PAGES];                         /* opened by a read: writes unknown */
static long long l_lk_n_dropped = 0;    /* copies not journaled by that rule (per frame, faults line) */
static long long l_lkf_steps = 0, l_lkf_unknown = 0;   /* reads stepped over / pages opened by a read (per frame) */
/* Pages a fast rejected load read, made read-only for the rest of the run instead of opened:
 * their reads run at full speed, their writes still fault and are seen (closed again at the next run or arm) */
static uint16_t l_lk_ro[TW_PAGES];
static int l_lk_ro_count = 0;
static uint32_t l_lk_ro_run[TW_PAGES];   /* the run a page was listed in */
static long long l_lkf_rofast = 0;
static int l_lk_step_n = 0;             /* reads stepped over in this run (cap LK_STEP_MAX) */
static long long l_lk_step_t0 = 0, l_lkf_step_ticks = 0;   /* the step's fault time; fault to trap, per frame */
/* steps per run in all (LK_STEP_MAX) and per page (LK_STEP_PAGE_MAX) */
enum { LK_STEP_MAX = 16, LK_STEP_PAGE_MAX = 4 };
static uint32_t l_lk_stepc_run[TW_PAGES];
static uint8_t l_lk_stepc[TW_PAGES];
/* the page held the source of a learned load's copy this session (re-armed for re-runs,
 * the only pages a read is stepped on) */
static uint8_t l_lk_src_page[TW_PAGES];
static int l_lk_src_any = 0;
static int l_lk_fault_fast = 0;         /* the last lk_fault was a load the shared-routine guard put back */
/* per frame, faults line: re-armed pages at re-run starts and their time; rejected loads' stub calls
 * and loads put back on the fast path by them; copies from unprotected edge pages */
static long long l_lkf_rearm = 0, l_lkf_rearm_calls = 0, l_lkf_rearm_ticks = 0, l_lkf_rejcalls = 0, l_lkf_rejfast = 0, l_lk_n_unverified = 0;
static void lk_step_reset(void);
static void lk_rearm_sources(void);
static void lk_page_wrote(uint32_t page)
{
    if (page < TW_PAGES && l_lk_pw_run[page] != l_lk_run_id)
    {
        l_lk_pw_run[page] = l_lk_run_id;
        l_lk_pw_seq[page] = ++l_lk_seq;
    }
}
static struct lk_rec* l_lk_journal = NULL;
static int l_lk_journal_head = 0, l_lk_journal_count = 0, l_lk_journal_cap = 0;   /* records head..count-1 */
/* list-start delivery: every display list (shown or a re-run's, so a re-run makes the same shapes) starts a new
 * interval; l_lk_adds counts journal additions (merges included), compared at a shown list's start */
static uint32_t l_lk_seg = 0, l_lk_adds = 0;
static uint32_t l_lk_load_seq = 0;   /* counts learned loads run (lk_slot.seq) */
static int l_lk_run_frame = -1;         /* the frame being run (shown or hidden) */
static int l_lk_last_started = -1;      /* the newest frame started */
static int l_lk_final_frame = -1;       /* journal frames up to this one were printed as final */
static int l_lk_horizon = 16;           /* frames a rollback can go back (RmgkLockSession) */
static int l_lk_session = 0;
static char l_lk_rom[33] = "";   /* the ROM (MD5) the learned set belongs to */
static int l_lk_file_dirty = 0;   /* the learned or rejected set changed since it was written */
static int l_lk_saved_frame = -1;  /* the frame it was last written (rate limit) */
int g_fblock_lk_restore = 0;      /* a session ended: new_dynarec restores its sites at its next compile */
static long long l_lk_n_loads = 0, l_lk_n_copies = 0, l_lk_n_computed = 0, l_lk_n_unmapped = 0;
int g_fblock_lk_hooks = 0;

/* ---- draw sites: store-side learning -----------------------------------
 * A draw site is a guest store (SB, SH, SW, SD) of compiled code seen writing an
 * armed frame buffer page: the CPU drawing into the picture. Learned at its write
 * fault, it goes on its existing stub like a learned load, with its own table.
 * Only while the store gate is on: LK_GATE_ALL in games whose GLideN64 ini entry asks for frame
 * buffer reads, LK_GATE_LAST in every other one. There a record is drawn only if nothing came after it: it lies in
 * the buffer the VI scans and no display list ran since. That is a crash screen, also where it writes a value RDRAM
 * already held, like the black behind its text. */
enum { LK_GATE_OFF = 0, LK_GATE_ALL = 1, LK_GATE_LAST = 2, LK_DROP_FRAMES = 30 };
enum { LK_MAX_DSITES = 256, LK_DHASH_BITS = 10, LK_DRAW_GUARD_CALLS = 256, LK_MAX_DRAWS = 1 << 20 };
struct lk_dsite
{
    uint32_t pc, code;
    uint8_t width;        /* 1 2 4 8 */
    uint8_t fast;         /* put back on the fast path */
    int cframe;           /* the shown frame of calls/inside */
    uint32_t calls, inside;
    uint8_t waits;        /* LK_GATE_LAST: has records neither drawn nor dropped yet */
    uint8_t drops;        /* shown frames whose records a display list dropped, since the last drawn one */
    int dframe;           /* the last of them */
};
static struct lk_dsite l_lk_dsites[LK_MAX_DSITES];
static int l_lk_dsite_count = 0;
static int16_t l_lk_dhash[1 << LK_DHASH_BITS];   /* draw sites on their stubs by pc (lk_sites_build), -1 empty */
/* The draw journal (its own records, never folded into the copies' rectangles): the bytes a draw site
 * stored inside a listed frame buffer, per frame, oldest first. Records of a frame a rollback runs again go
 * (lk_run_frame); RmgkLockTakeDraws hands the rest over and removes them. */
struct lk_draw
{
    int frame;
    uint32_t dst, len;    /* RDRAM offset, bytes */
};
static struct lk_draw* l_lk_draws = NULL;
static int l_lk_draw_head = 0, l_lk_draw_count = 0, l_lk_draw_cap = 0;
static long long l_lk_n_draws = 0, l_lk_n_draws_out = 0, l_lk_n_draws_lost = 0, l_lk_n_dguard = 0, l_lk_n_dcpath = 0;
/* The buffers listed at the last arm (RmgkLockArm), [start, end) RDRAM offsets */
static uint32_t l_lk_buf[16][2];
static int l_lk_buf_count = 0;
/* Per page, when a journaled draw last wrote it and when anything else opened it (l_lk_mark_seq);
 * the plugin takes a page's whole RDRAM (the page path) unless only journaled draws wrote it since its chip
 * last drew there (RmgkLockPagePathSince). l_lk_draw_page: the page of the draw being written now (its write
 * fault, if any, comes next and opens the page for a journaled writer). */
static uint32_t l_lk_dr_seq[TW_PAGES], l_lk_pp_seq[TW_PAGES];
static uint32_t l_lk_mark_seq = 1;
static int l_lk_draw_page = -1;
static int l_lk_store_gate = 0;   /* the store gate (RmgkLockStoreGate), LK_GATE_ */
/* LK_GATE_LAST: the last run (l_lk_run_id) that journaled a draw into the page, and the last that read the page
 * before that. A page read first is filtered in place: RDRAM never held the chip's picture, so what the CPU makes
 * of it is no picture either. */
static uint32_t l_lk_dw_run[TW_PAGES], l_lk_rd_run[TW_PAGES];
static int l_lk_store_learn = 0;  /* this session learns draw sites (the store gate) */
/* store faults resumed at a stub, by shape: [sb sh sw sd][fix-up undone 0/1][TLB block 0/1] */
static long long l_lk_sres[4][2][2];
static long long l_lk_sf_seen = 0, l_lk_sf_nosite = 0, l_lk_sf_mapped = 0, l_lk_sf_other = 0, l_lk_sf_full = 0;


#ifdef OSAL_PAGEFAULT
static unsigned char l_armed[TW_PAGES];
static uint8_t* l_shadow;
#endif

const void* fblock_lk_read_ptr(uint32_t offset)
{
#ifdef OSAL_PAGEFAULT
    if (l_shadow != NULL && offset < RDRAM_MAX_SIZE && l_armed[offset / TW_PAGE])
        return l_shadow + offset;
#endif
    return (const uint8_t*)g_dev.rdram.dram + offset;
}

/* A guest code word, read through the detector's copy where the page is kept
 * inaccessible, so reading code never faults (or gets learned as a read). */
static uint32_t lk_word(uint32_t pc)
{
    const uint32_t off = pc & UINT32_C(0x1ffffffc);
    if (off >= RDRAM_MAX_SIZE || g_dev.rdram.dram == NULL)
        return 0;
#ifdef OSAL_PAGEFAULT
    if (l_shadow != NULL && l_armed[off / TW_PAGE])
        return *(const uint32_t*)(l_shadow + off);
#endif
    return ((const uint32_t*)g_dev.rdram.dram)[off / 4];
}

/* FNV-1a of the code words around a guest pc (pc-64 .. the end of the pairing
 * scan): with the pc, the key that names a load across sessions (block
 * boundaries depend on compile history; the code around the load does not).
 * 0 if the pc is not KSEG0/KSEG1 RDRAM. */
static uint32_t lk_code_hash(uint32_t pc)
{
    uint32_t h = UINT32_C(2166136261), off, k;
    if ((pc & UINT32_C(0xc0000000)) != UINT32_C(0x80000000) || g_dev.rdram.dram == NULL)
        return 0;
    off = (pc & UINT32_C(0x1ffffffc));
    if (off < 64 || off + 4 * (LK_SCAN + 2) > RDRAM_MAX_SIZE)
        return 0;
    for (k = 0; k < 16 + LK_SCAN + 2; ++k)
    {
        uint32_t w = lk_word(pc - 64 + 4 * k), b;
        for (b = 0; b < 4; ++b)
        {
            h ^= (w >> (b * 8)) & 0xff;
            h *= UINT32_C(16777619);
        }
    }
    return h;
}

static int lk_load_width(uint32_t w)
{
    switch (w >> 26)
    {
    case 0x20: case 0x24: return 1;   /* lb lbu */
    case 0x21: case 0x25: return 2;   /* lh lhu */
    case 0x23: case 0x27: return 4;   /* lw lwu */
    case 0x37: return 8;              /* ld */
    }
    return 0;
}

static int lk_store_width(uint32_t w)
{
    switch (w >> 26)
    {
    case 0x28: return 1;   /* sb */
    case 0x29: return 2;   /* sh */
    case 0x2b: return 4;   /* sw */
    case 0x3f: return 8;   /* sd */
    }
    return 0;
}

static int lk_is_branch(uint32_t w)
{
    const uint32_t op = w >> 26;
    if (op == 0)
        return (w & 0x3f) == 0x08 || (w & 0x3f) == 0x09;   /* jr jalr */
    if (op == 0x10 || op == 0x11)
        return ((w >> 21) & 0x1f) == 0x08;                  /* bc0x bc1x */
    return op == 0x01 || (op >= 0x02 && op <= 0x07) || (op >= 0x14 && op <= 0x17);
}

/* The general register an instruction writes (0 none), -1 if unsure. A plain
 * move sets *from to its source register. */
static int lk_dest(uint32_t w, int* from)
{
    const uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31;
    *from = -1;
    if (op == 0)
    {
        const uint32_t fn = w & 0x3f;
        if ((fn == 0x21 || fn == 0x25 || fn == 0x2d) && (rt == 0 || rs == 0))   /* addu or daddu with zero */
            *from = (int)(rt == 0 ? rs : rt);
        if (fn == 0x08 || fn == 0x0c || fn == 0x0d || fn == 0x0f || (fn >= 0x18 && fn <= 0x1f) || fn == 0x11 || fn == 0x13)
            return 0;   /* jr syscall break sync mult/div mthi mtlo */
        return (int)rd;
    }
    if ((op == 0x09 || op == 0x19 || op == 0x0d) && (w & 0xffff) == 0)   /* addiu daddiu ori with 0 */
        *from = (int)rs;
    if ((op >= 0x08 && op <= 0x0f) || op == 0x18 || op == 0x19 || (op >= 0x20 && op <= 0x27) || op == 0x37 ||
        op == 0x1a || op == 0x1b)
        return (int)rt;
    if (op == 0x03)
        return 31;
    if (op == 0x01)
        return (rt & 0x10) ? 31 : 0;   /* bltzal & co */
    if ((op >= 0x28 && op <= 0x2f) || op == 0x3f || op == 0x3d || op == 0x39 || op == 0x31 || op == 0x35 ||
        op == 0x02 || (op >= 0x04 && op <= 0x07) || (op >= 0x14 && op <= 0x17))
        return 0;   /* stores, cop1 loads/stores, branches */
    if (op == 0x10 || op == 0x11)
        return (rs == 0 || rs == 1 || rs == 2) ? (int)rt : 0;   /* mfc dmfc cfc */
    return -1;
}

/* The static scan: a store of the loaded register (or a plain move of it) with
 * the same width, before the register is overwritten, up to the first branch and
 * its delay slot. 0 if pc is no plain load in KSEG0/KSEG1. */
static int lk_pair_line(struct lk_learned* l)
{
    uint32_t w = lk_word(l->pc), set, oset = 0, k;
    int width = lk_load_width(w), branch_left = -1;
    l->paired = 1;
    l->nstores = 0;
    l->store_ori = 0;
    l->width = (uint8_t)width;
    if (width == 0)
        return 0;
    set = UINT32_C(1) << ((w >> 16) & 31);
    set &= ~UINT32_C(1);
    for (k = 1; k <= LK_SCAN && set != 0 && branch_left != 0; ++k)
    {
        const uint32_t pc = l->pc + 4 * k;
        int from, dest;
        w = lk_word(pc);
        if (branch_left > 0)
            --branch_left;
        if (lk_store_width(w) != 0 && ((set >> ((w >> 16) & 31)) & 1))
        {
            if (lk_store_width(w) == width && l->nstores < LK_MAX_STORES)
            {
                if ((oset >> ((w >> 16) & 31)) & 1)
                    l->store_ori |= (uint8_t)(1u << l->nstores);
                l->store_pc[l->nstores++] = pc;
            }
            continue;
        }
        if (lk_is_branch(w))
        {
            branch_left = 1;   /* its delay slot, then stop */
        }
        /* ori rt,rs,1 on a 16-bit load's value keeps it a copy of that pixel (bit 0, the
         * 5551 alpha/coverage bit, forced on); the store is checked against value|1 at run time */
        if (width == 2 && (w >> 26) == 0x0d && (w & 0xffff) == 1 && ((set >> ((w >> 21) & 31)) & 1) &&
            ((w >> 16) & 31) != 0)   /* never $zero */
        {
            l->ori1 = 1;
            set |= UINT32_C(1) << ((w >> 16) & 31);
            oset |= UINT32_C(1) << ((w >> 16) & 31);
            continue;
        }
        dest = lk_dest(w, &from);
        if (dest < 0)
            break;
        if (dest > 0)
        {
            if (from >= 0 && ((set >> from) & 1))
                set |= UINT32_C(1) << dest;
            else
                set &= ~(UINT32_C(1) << dest);
            if (from >= 0 && ((oset >> from) & 1))
                oset |= UINT32_C(1) << dest;
            else
                oset &= ~(UINT32_C(1) << dest);
        }
    }
    return l->nstores;
}

/* The control-flow walk: the straight-line scan stops after the first branch, so a copy loop that branches
 * between its load and its stores (Smash's stage-clear wallpaper) keeps one path's stores only. The walk
 * follows both sides of branches to a fixpoint over the registers that may carry the loaded value, and stops
 * where the value leaves the routine, at code it cannot model, and outside the code the load's key hashes
 * (lk_code_hash). It only adds stores; the run-time value test (lk_access) still decides which are copies. */
enum { LK_WALK_NODES = 128, LK_WALK_STEPS = 4096 };
struct lk_wnode
{
    uint32_t pc, set, oset;
    uint8_t queued;
};
struct lk_walk
{
    struct lk_wnode n[LK_WALK_NODES];
    uint16_t stack[LK_WALK_NODES];
    int count, top;
    uint32_t lo, hi;
};
static long long l_lk_n_walk_full = 0;   /* stores the walk found past LK_MAX_STORES (per session, end line) */
static int l_lk_walk_added = 0;          /* stores the last lk_pair's walk added to the scan's (learn line) */

/* How a branch at pc leaves: 0 not a branch; 1 conditional (delay slot, then target or pc + 8);
 * 2 likely (delay slot and target, or pc + 8 without the delay slot); 3 always (delay slot, target);
 * 4 the value leaves the routine (jr jalr jal and the linking regimm branches) */
static int lk_branch_kind(uint32_t w, uint32_t pc, uint32_t* target)
{
    const uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31;
    *target = pc + 4 + ((uint32_t)(int32_t)(int16_t)(w & 0xffff) << 2);
    switch (op)
    {
    case 0x00:
        return ((w & 0x3f) == 0x08 || (w & 0x3f) == 0x09) ? 4 : 0;
    case 0x01:
        if (rt == 0 || rt == 1)
            return 1;
        if (rt == 2 || rt == 3)
            return 2;
        return (rt >= 16 && rt <= 19) ? 4 : 0;   /* else a trap: no branch */
    case 0x02:
        *target = ((pc + 4) & UINT32_C(0xf0000000)) | ((w & UINT32_C(0x03ffffff)) << 2);
        return 3;
    case 0x03:
        return 4;
    case 0x04:
        return rs == rt ? 3 : 1;   /* beq r,r: b */
    case 0x05: case 0x06: case 0x07:
        return 1;
    case 0x14:
        return rs == rt ? 3 : 2;
    case 0x15: case 0x16: case 0x17:
        return 2;
    case 0x10: case 0x11: case 0x12:
        if (rs == 0x08)
            return (rt & 2) ? 2 : 1;   /* bcXf/t, bcXfl/tl */
        return 0;
    }
    return 0;
}

static void lk_walk_store(struct lk_learned* l, uint32_t pc, int ori)
{
    int s;
    for (s = 0; s < l->nstores; ++s)
        if (l->store_pc[s] == pc)
        {
            if (ori)
                l->store_ori |= (uint8_t)(1u << s);
            return;
        }
    if (l->nstores >= LK_MAX_STORES)
    {
        ++l_lk_n_walk_full;
        return;
    }
    if (ori)
        l->store_ori |= (uint8_t)(1u << l->nstores);
    l->store_pc[l->nstores++] = pc;
    ++l_lk_walk_added;
}

/* one instruction (not a branch) on the registers that may carry the value; -1: the walk ends here */
static int lk_walk_insn(struct lk_learned* l, uint32_t pc, uint32_t w, uint32_t* set, uint32_t* oset)
{
    const uint32_t op = w >> 26;
    const int sw = lk_store_width(w);
    int from, dest;
    if (sw != 0 && ((*set >> ((w >> 16) & 31)) & 1))
    {
        if (sw == l->width)
            lk_walk_store(l, pc, (int)((*oset >> ((w >> 16) & 31)) & 1));
        return 0;
    }
    if ((op == 0 && ((w & 0x3f) == 0x0c || (w & 0x3f) == 0x0d)) || w == UINT32_C(0x42000018))
        return -1;   /* syscall break eret */
    if (l->width == 2 && op == 0x0d && (w & 0xffff) == 1 && ((*set >> ((w >> 21) & 31)) & 1) && ((w >> 16) & 31) != 0)
    {
        l->ori1 = 1;   /* as the scan */
        *set |= UINT32_C(1) << ((w >> 16) & 31);
        *oset |= UINT32_C(1) << ((w >> 16) & 31);
        return 0;
    }
    dest = lk_dest(w, &from);
    if (dest < 0)
        return -1;
    if (dest > 0)
    {
        if (from >= 0 && ((*set >> from) & 1))
            *set |= UINT32_C(1) << dest;
        else
            *set &= ~(UINT32_C(1) << dest);
        if (from >= 0 && ((*oset >> from) & 1))
            *oset |= UINT32_C(1) << dest;
        else
            *oset &= ~(UINT32_C(1) << dest);
    }
    return 0;
}

/* the registers that may carry the value reach pc (merged with what reached it before) */
static void lk_walk_flow(struct lk_walk* k, uint32_t pc, uint32_t set, uint32_t oset)
{
    int i;
    set &= ~UINT32_C(1);
    oset &= set;
    if (set == 0 || pc < k->lo || pc >= k->hi || (pc & 3) != 0)
        return;
    for (i = 0; i < k->count; ++i)
        if (k->n[i].pc == pc)
            break;
    if (i == k->count)
    {
        if (k->count >= LK_WALK_NODES)
            return;
        k->n[i].pc = pc;
        k->n[i].set = k->n[i].oset = 0;
        k->n[i].queued = 0;
        ++k->count;
    }
    else if ((k->n[i].set | set) == k->n[i].set && (k->n[i].oset | oset) == k->n[i].oset)
        return;
    k->n[i].set |= set;
    k->n[i].oset |= oset;
    if (!k->n[i].queued)
    {
        k->n[i].queued = 1;
        k->stack[k->top++] = (uint16_t)i;
    }
}

static int lk_pair(struct lk_learned* l)
{
    struct lk_walk k;
    uint32_t w, set, t;
    int kind, steps = 0;
    l_lk_walk_added = 0;
    (void)lk_pair_line(l);   /* the static scan's stores come first, in its order */
    w = lk_word(l->pc);
    if (l->width == 0 || ((w >> 16) & 31) == 0)
        return l->nstores;
    k.count = k.top = 0;
    /* a loop back to before the hashed code window (an unrolled copy whose loop branch reloads in its delay
     * slot: Smash's 1P stage-clear wallpaper) is followed as far back as the pairing scan reaches forward;
     * the pairs only say which records to journal (the stubs replicate the loads and stores alike) */
    k.lo = l->pc - 4 * LK_SCAN;
    k.hi = l->pc + 4 * (LK_SCAN + 2);
    set = UINT32_C(1) << ((w >> 16) & 31);
    /* a load in a branch's delay slot goes on where that branch goes */
    kind = lk_branch_kind(lk_word(l->pc - 4), l->pc - 4, &t);
    if (kind == 0)
        lk_walk_flow(&k, l->pc + 4, set, 0);
    else if (kind == 1)
    {
        lk_walk_flow(&k, t, set, 0);
        lk_walk_flow(&k, l->pc + 4, set, 0);
    }
    else if (kind == 2 || kind == 3)
        lk_walk_flow(&k, t, set, 0);
    while (k.top > 0 && steps++ < LK_WALK_STEPS)
    {
        struct lk_wnode* n = &k.n[k.stack[--k.top]];
        const uint32_t pc = n->pc;
        uint32_t s = n->set, o = n->oset, s2, o2, ds, t2;
        n->queued = 0;
        w = lk_word(pc);
        kind = lk_branch_kind(w, pc, &t);
        if (kind == 0)
        {
            if (lk_walk_insn(l, pc, w, &s, &o) == 0)
                lk_walk_flow(&k, pc + 4, s, o);
            continue;
        }
        if (pc + 4 >= k.hi)
            continue;   /* the delay slot lies outside the hashed code window: not read or paired */
        ds = lk_word(pc + 4);
        if (lk_branch_kind(ds, pc + 4, &t2) != 0)
            continue;   /* a branch in a delay slot: not followed */
        s2 = s;
        o2 = o;
        if (lk_walk_insn(l, pc + 4, ds, &s2, &o2) != 0)
        {
            if (kind == 2)
                lk_walk_flow(&k, pc + 8, s, o);   /* not taken: the delay slot does not run */
            continue;
        }
        if (kind == 1)
        {
            lk_walk_flow(&k, t, s2, o2);
            lk_walk_flow(&k, pc + 8, s2, o2);
        }
        else if (kind == 2)
        {
            lk_walk_flow(&k, t, s2, o2);
            lk_walk_flow(&k, pc + 8, s, o);
        }
        else if (kind == 3)
            lk_walk_flow(&k, t, s2, o2);
        /* 4: the value leaves the routine (the delay slot's store still counts) */
    }
    return l->nstores;
}

static uint32_t lk_site_hash(uint32_t pc)
{
    return ((pc >> 2) * UINT32_C(2654435761)) >> (32 - LK_SITE_BITS);
}

static void lk_site_put(uint32_t pc, int load, int store)
{
    uint32_t i = lk_site_hash(pc), n;
    for (n = 0; n < (1u << LK_SITE_BITS); ++n, i = (i + 1) & ((1u << LK_SITE_BITS) - 1))
        if (l_lk_sites[i].pc == 0)
        {
            l_lk_sites[i].pc = pc;
            l_lk_sites[i].load = (int16_t)load;
            l_lk_sites[i].store = (uint8_t)store;
            return;
        }
}

/* rejected loads kept on their stubs, by pc (index into l_lk_rejected, -1 empty) */
enum { LK_RSITE_BITS = 9, LK_REJ_FAST_CALLS = 256, LK_REJ_FAST_INSIDE = 2048 };
/* calls in one shown frame past which a rejected load that reads inside watched pages
 * goes fast anyway */
static uint32_t lk_rej_fast_inside(void)
{
    return LK_REJ_FAST_INSIDE;
}
static int16_t l_lk_rsites[1 << LK_RSITE_BITS];
static int l_lk_rsite_count = 0;

/* The learned set changed: the hook's table again, and whether hooks run. */
static void lk_sites_build(void)
{
    int k, s;
    memset(l_lk_sites, 0, sizeof(l_lk_sites));
    for (k = 0; k < l_lk_learned_count; ++k)
    {
        const struct lk_learned* l = &l_lk_learned[k];
        lk_site_put(l->pc, k, 0);
        for (s = 0; s < l->nstores; ++s)
            lk_site_put(l->store_pc[s], k, 1);
    }
    memset(l_lk_rsites, 0xff, sizeof(l_lk_rsites));
    l_lk_rsite_count = 0;
    for (k = 0; k < l_lk_rejected_count; ++k)
    {
        uint32_t i = ((l_lk_rejected[k].pc >> 2) * UINT32_C(2654435761)) >> (32 - LK_RSITE_BITS), n;
        if (l_lk_rejected[k].fast || l_lk_rejected[k].until <= l_lk_frame)
            continue;
        for (n = 0; n < (1u << LK_RSITE_BITS); ++n, i = (i + 1) & ((1u << LK_RSITE_BITS) - 1))
            if (l_lk_rsites[i] < 0)
            {
                l_lk_rsites[i] = (int16_t)k;
                ++l_lk_rsite_count;
                break;
            }
    }
    /* draw sites on their stubs, by pc */
    memset(l_lk_dhash, 0xff, sizeof(l_lk_dhash));
    s = 0;
    if (l_lk_store_learn)
        for (k = 0; k < l_lk_dsite_count; ++k)
        {
            uint32_t i = ((l_lk_dsites[k].pc >> 2) * UINT32_C(2654435761)) >> (32 - LK_DHASH_BITS), n;
            if (l_lk_dsites[k].fast)
                continue;
            for (n = 0; n < (1u << LK_DHASH_BITS); ++n, i = (i + 1) & ((1u << LK_DHASH_BITS) - 1))
                if (l_lk_dhash[i] < 0)
                {
                    l_lk_dhash[i] = (int16_t)k;
                    ++s;
                    break;
                }
        }
    /* the hook also runs for rejected loads on stubs: their calls are counted, and for draw sites */
    g_fblock_lk_hooks = l_lk_session && (l_lk_learned_count > 0 || l_lk_rsite_count > 0 || s > 0);
}

/* A learned load whose code is in RDRAM now (pairs it the first time). */
static int lk_live(struct lk_learned* l)
{
    if (lk_code_hash(l->pc) != l->code)
        return 0;
    if (l->ori_check)
    {
        /* the file keeps no low-bit flag; the static scan finds it again (its
         * stores are the file's, found by the same scan of the same code) */
        struct lk_learned t = *l;
        (void)lk_pair(&t);
        int a, b;
        l->ori1 = t.ori1;
        l->store_ori = 0;
        for (a = 0; a < l->nstores; ++a)
            for (b = 0; b < t.nstores; ++b)
                if (l->store_pc[a] == t.store_pc[b] && ((t.store_ori >> b) & 1))
                    l->store_ori |= (uint8_t)(1u << a);   /* by store pc */
        l->ori_check = 0;
    }
    if (!l->paired)
    {
        lk_pair(l);
        lk_sites_build();
    }
    return 1;
}

int fblock_lk_learned_near(uint32_t start, uint32_t length)
{
    int k, s;
    if (!l_lk_session)
        return 0;
    for (k = 0; k < l_lk_learned_count; ++k)
    {
        const struct lk_learned* l = &l_lk_learned[k];
        if (l->pc - start < length)
            return 1;
        if (!l->paired && l->pc < start + length && start - l->pc <= 4 * LK_SCAN)
            return 1;   /* stores not known yet */
        for (s = 0; s < l->nstores; ++s)
            if (l->store_pc[s] - start < length)
                return 1;
    }
    /* a rejected load kept on its stub: its block is patched like a learned load's, so it
     * faults once, not on every frame it runs */
    for (k = 0; k < l_lk_rejected_count; ++k)
        if (!l_lk_rejected[k].fast && l_lk_rejected[k].until > l_lk_frame && l_lk_rejected[k].pc - start < length)
            return 1;
    /* a draw site: its block is patched like a learned load's (its kind is its own table's);
     * never while the store gate is off, also not one read from the file */
    for (k = 0; l_lk_store_learn && k < l_lk_dsite_count; ++k)
        if (!l_lk_dsites[k].fast && l_lk_dsites[k].pc - start < length)
            return 1;
    return 0;
}

/* the draw site at pc with its code as it is now in RDRAM, -1 none */
static int lk_dsite_live(uint32_t pc)
{
    int k;
    uint32_t code = 0;
    for (k = 0; k < l_lk_dsite_count; ++k)
        if (l_lk_dsites[k].pc == pc)
        {
            if (code == 0)
                code = lk_code_hash(pc);
            if (l_lk_dsites[k].code == code && code != 0)
                return k;
        }
    return -1;
}

static int lk_is_rejected(uint32_t pc, uint32_t code);

int fblock_lk_site_wanted(uint32_t pc, int store)
{
    uint32_t i, n;
    int k;
    if (!l_lk_session)
        return 0;
    /* stores of loads not paired yet: pair the ones nearby first */
    for (k = 0; k < l_lk_learned_count; ++k)
        if (!l_lk_learned[k].paired && pc - l_lk_learned[k].pc <= 4 * LK_SCAN)
            (void)lk_live(&l_lk_learned[k]);
    for (i = lk_site_hash(pc), n = 0; l_lk_sites[i].pc != 0 && n < (1u << LK_SITE_BITS);
         i = (i + 1) & ((1u << LK_SITE_BITS) - 1), ++n)
        if (l_lk_sites[i].pc == pc && l_lk_sites[i].store == (store != 0) && lk_live(&l_lk_learned[l_lk_sites[i].load]))
            return 1;
    /* a rejected load stays on its stub too: it reads armed pages through the copy instead of
     * faulting on every frame it runs (its value is the same either way; nothing is journaled) */
    if (!store && l_lk_rejected_count > 0 && lk_is_rejected(pc, lk_code_hash(pc)) == 1)
        return 1;
    /* a draw site stays on its stub across every repatch while it is not put back */
    if (store && l_lk_store_learn && l_lk_dsite_count > 0)
    {
        const int d = lk_dsite_live(pc);
        if (d >= 0 && !l_lk_dsites[d].fast)
            return 1;
    }
    return 0;
}

static int lk_ranges_meet(uint32_t a, uint32_t a_len, uint32_t b, uint32_t b_len)
{
    return a < b + b_len && b < a + a_len;
}

/* An unrolled copy loop stores its words a little out of order: a piece that continues one of the
 * last records joins it, and so does a record the grown one then reaches. Nothing in between may
 * touch the bytes that move forward. Returns 1 if the piece found its record. */
static int lk_journal_join(uint32_t dst, uint32_t src, uint32_t len, uint32_t tag, uint32_t alpha)
{
    enum { LK_JOIN_BACK = 16 };
    int i, k, back = 0;
    for (i = l_lk_journal_count - 1; i >= l_lk_journal_head && back < LK_JOIN_BACK; --i, ++back)
    {
        struct lk_rec* r = &l_lk_journal[i];
        if (r->frame != l_lk_run_frame || r->seg != l_lk_seg)
            return 0;
        if (r->tag == tag && r->alpha == alpha && r->dst - r->src == dst - src &&
            (r->dst + r->len == dst || dst + len == r->dst))
            break;
        if (lk_ranges_meet(r->dst, r->len, dst, len) || lk_ranges_meet(r->dst, r->len, src, len) ||
            lk_ranges_meet(r->src, r->len, dst, len))
            return 0;
    }
    if (i < l_lk_journal_head || back == LK_JOIN_BACK)
        return 0;
    if (dst < l_lk_journal[i].dst)
    {
        l_lk_journal[i].dst = dst;
        l_lk_journal[i].src = src;
    }
    l_lk_journal[i].len += len;
    /* another recent record that now touches it: the same rules, the later one of the two moves */
    for (k = l_lk_journal_count - 1, back = 0; k >= l_lk_journal_head && back < LK_JOIN_BACK; --k, ++back)
    {
        struct lk_rec* r = &l_lk_journal[k < i ? k : i];
        const struct lk_rec* q = &l_lk_journal[k < i ? i : k];
        const struct lk_rec* m;
        if (r->frame != l_lk_run_frame || r->seg != l_lk_seg)
            break;
        if (k == i || q->tag != r->tag || q->alpha != r->alpha || q->dst - q->src != r->dst - r->src ||
            (r->dst + r->len != q->dst && q->dst + q->len != r->dst))
            continue;
        for (m = r + 1; m < q; ++m)
            if (lk_ranges_meet(m->dst, m->len, q->dst, q->len) || lk_ranges_meet(m->dst, m->len, q->src, q->len) ||
                lk_ranges_meet(m->src, m->len, q->dst, q->len))
                break;
        if (m < q)
            continue;
        if (q->dst < r->dst)
        {
            r->dst = q->dst;
            r->src = q->src;
        }
        r->len += q->len;
        k = (int)(q - l_lk_journal);
        memmove(&l_lk_journal[k], &l_lk_journal[k + 1], (size_t)(l_lk_journal_count - k - 1) * sizeof(*l_lk_journal));
        --l_lk_journal_count;
        break;
    }
    return 1;
}

static void lk_journal_add(uint32_t dst, uint32_t src, uint32_t len, uint32_t tag, uint32_t alpha)
{
    struct lk_rec* r;
    ++l_lk_adds;
    /* a record added after a list-start delivery took the frame's records must come back at the frame end */
    if (l_lk_run_frame < l_lk_dirty_from)
        l_lk_dirty_from = l_lk_run_frame;
    if (l_lk_journal_count > l_lk_journal_head)
    {
        r = &l_lk_journal[l_lk_journal_count - 1];
        if (r->frame == l_lk_run_frame && r->tag == tag && r->alpha == alpha && r->seg == l_lk_seg && r->dst + r->len == dst &&
            r->src + r->len == src)
        {
            r->len += len;
            return;
        }
        if (lk_journal_join(dst, src, len, tag, alpha))
            return;
    }
    if (l_lk_journal_count == l_lk_journal_cap)
    {
        if (l_lk_journal_head > 0)
        {
            /* amortised: the records dropped from the head make room */
            memmove(l_lk_journal, l_lk_journal + l_lk_journal_head,
                    (size_t)(l_lk_journal_count - l_lk_journal_head) * sizeof(*l_lk_journal));
            l_lk_journal_count -= l_lk_journal_head;
            l_lk_journal_head = 0;
        }
        if (l_lk_journal_count == l_lk_journal_cap)
        {
            const int cap = l_lk_journal_cap ? l_lk_journal_cap * 2 : 4096;
            struct lk_rec* j = (struct lk_rec*)realloc(l_lk_journal, (size_t)cap * sizeof(*j));
            if (j == NULL)
                return;
            l_lk_journal = j;
            l_lk_journal_cap = cap;
        }
    }
    r = &l_lk_journal[l_lk_journal_count++];
    r->frame = l_lk_run_frame;
    r->dst = dst;
    r->src = src;
    r->len = len;
    r->tag = tag;
    r->alpha = alpha;
    r->seg = l_lk_seg;
}

/* new_dynarec.c, from the C memory functions while loads are learned: an
 * access whose stub passed pcaddr (the pc after the instruction, + 1 in a
 * delay slot). Loads remember their address and value; a paired store of the
 * same value is a copy. A store keeps the value in flight: one load may feed
 * several stores; the load's next run replaces it. */
static unsigned char l_want[TW_PAGES];   /* watched (defined with the detector below) */

/* a source in or next to a watched frame buffer page (a buffer's partial edge pages are not watched) */
static int lk_src_watched(uint32_t src)
{
    const uint32_t page = src / TW_PAGE;
    return page < TW_PAGES && (l_want[page] || (page > 0 && l_want[page - 1]) || (page + 1 < TW_PAGES && l_want[page + 1]));
}


/* ---- draw records --------------------------------------------------------- */
static int lk_in_buffer(uint32_t off, uint32_t len)
{
    int k;
    for (k = 0; k < l_lk_buf_count; ++k)
        if (off >= l_lk_buf[k][0] && off + len <= l_lk_buf[k][1])
            return 1;
    return 0;
}

static void lk_draw_add(uint32_t dst, uint32_t len)
{
    struct lk_draw* r;
    ++l_lk_n_draws;
    if (l_lk_draw_count > l_lk_draw_head)
    {
        r = &l_lk_draws[l_lk_draw_count - 1];
        if (r->frame == l_lk_run_frame && r->dst + r->len == dst)
        {
            r->len += len;
            return;
        }
    }
    if (l_lk_draw_count == l_lk_draw_cap)
    {
        if (l_lk_draw_head > 0)
        {
            memmove(l_lk_draws, l_lk_draws + l_lk_draw_head, (size_t)(l_lk_draw_count - l_lk_draw_head) * sizeof(*l_lk_draws));
            l_lk_draw_count -= l_lk_draw_head;
            l_lk_draw_head = 0;
        }
        if (l_lk_draw_count == l_lk_draw_cap)
        {
            const int cap = l_lk_draw_cap ? l_lk_draw_cap * 2 : 4096;
            struct lk_draw* nd = cap <= LK_MAX_DRAWS ? (struct lk_draw*)realloc(l_lk_draws, (size_t)cap * sizeof(*nd)) : NULL;
            if (nd == NULL)
            {
                /* no room: the page path shows this page instead */
                const uint32_t page = dst / TW_PAGE;
                ++l_lk_n_draws_lost;
                if (page < TW_PAGES)
                    l_lk_pp_seq[page] = ++l_lk_mark_seq;
                return;
            }
            l_lk_draws = nd;
            l_lk_draw_cap = cap;
        }
    }
    r = &l_lk_draws[l_lk_draw_count++];
    r->frame = l_lk_run_frame;
    r->dst = dst;
    r->len = len;
}

static void lk_note_read(uint32_t page)
{
    if (l_lk_store_gate == LK_GATE_LAST && page < TW_PAGES && l_lk_dw_run[page] != l_lk_run_id)
        l_lk_rd_run[page] = l_lk_run_id;
}

/* LK_GATE_LAST, a display list starts: the records before it go. A site whose many stores go that way in
 * LK_DROP_FRAMES shown frames (a game clearing its picture itself) goes back on its fast path. A crash
 * screen can't: no list comes after it. */
static void lk_draw_drop(void)
{
    int k;
    if (l_lk_store_gate != LK_GATE_LAST || l_lk_draw_count == l_lk_draw_head)
        return;
    l_lk_draw_head = l_lk_draw_count = 0;
    for (k = 0; k < l_lk_dsite_count; ++k)
    {
        struct lk_dsite* d = &l_lk_dsites[k];
        if (!d->waits)
            continue;
        d->waits = 0;
        if (l_lk_run_hidden || d->fast || d->calls < LK_DRAW_GUARD_CALLS || d->dframe == l_lk_frame)
            continue;
        d->dframe = l_lk_frame;
        if (++d->drops >= LK_DROP_FRAMES)
        {
            d->fast = 1;
            ++l_lk_n_dguard;
            l_lk_changed = 1;
            l_lk_file_dirty = 1;
        }
    }
}

/* LK_GATE_LAST: 1 if the record lies in the buffer the VI scans */
static int lk_draw_scanned(const struct lk_draw* r)
{
    const uint32_t origin = g_dev.vi.regs[VI_ORIGIN_REG] & UINT32_C(0xffffff);
    int k;
    for (k = 0; k < l_lk_buf_count; ++k)
        if (origin >= l_lk_buf[k][0] && origin < l_lk_buf[k][1] && r->dst >= l_lk_buf[k][0] && r->dst < l_lk_buf[k][1])
            return 1;
    return 0;
}

/* A store by a draw site's stub: journaled if inside a listed
 * buffer's byte range; the guard puts a site that mostly stores elsewhere back on its fast path. */
static void lk_draw_access(uint32_t pc, uint32_t address, int size)
{
    uint32_t i, n, off, page;
    struct lk_dsite* d = NULL;
    int inside;
    l_lk_draw_page = -1;
    for (i = ((pc >> 2) * UINT32_C(2654435761)) >> (32 - LK_DHASH_BITS), n = 0; l_lk_dhash[i] >= 0 && n < (1u << LK_DHASH_BITS);
         i = (i + 1) & ((1u << LK_DHASH_BITS) - 1), ++n)
        if (l_lk_dsites[l_lk_dhash[i]].pc == pc)
        {
            d = &l_lk_dsites[l_lk_dhash[i]];
            break;
        }
    if (d == NULL)
    {
        int any = 0;
        if (!any)
            return;
    }
    if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000))
        return;   /* TLB-mapped: not journaled (the page path shows it) */
    off = address & UINT32_C(0x1fffffff);
    inside = lk_in_buffer(off, (uint32_t)size);
    if (d != NULL && !l_lk_run_hidden && !d->fast)
    {
        int guard = 1;
        if (d->cframe != l_lk_frame)
        {
            d->cframe = l_lk_frame;
            d->calls = d->inside = 0;
        }
        ++d->calls;
        d->inside += (uint32_t)inside;
        if (guard && d->calls >= LK_DRAW_GUARD_CALLS && d->inside * 2 < d->calls)
        {
            /* A shared routine (bzero, memcpy) that mostly stores elsewhere: back on its fast path
             * (restored with the tables at the frame end); its stores into armed pages open them */
            d->fast = 1;
            ++l_lk_n_dguard;
            l_lk_changed = 1;
            if (l_lk_store_gate)
                l_lk_file_dirty = 1;   /* left out of the file */
        }
    }
    if (!inside)
    {
        ++l_lk_n_draws_out;
        return;
    }
    page = off / TW_PAGE;
    if (l_lk_store_gate != LK_GATE_LAST)
        lk_draw_add(off, (uint32_t)size);
    else if (page < TW_PAGES && l_lk_rd_run[page] != l_lk_run_id)
    {
        l_lk_dw_run[page] = l_lk_run_id;
        d->waits = 1;
        lk_draw_add(off, (uint32_t)size);
    }
    if (page < TW_PAGES)
    {
        l_lk_dr_seq[page] = ++l_lk_mark_seq;
        l_lk_draw_page = (int)page;
    }
}

static void lk_access(uint32_t pcaddr, uint32_t address, int size, int store, uint64_t value)
{
    const uint32_t pc = (pcaddr & ~UINT32_C(1)) - 4;
    const uint64_t mask = size == 8 ? ~UINT64_C(0) : ((UINT64_C(1) << (8 * size)) - 1);
    uint32_t i, n;
    int any = 0;
    value &= mask;
    if (!store)
        lk_note_read((address & UINT32_C(0x1fffffff)) / TW_PAGE);
    for (i = lk_site_hash(pc), n = 0; l_lk_sites[i].pc != 0 && n < (1u << LK_SITE_BITS);
         i = (i + 1) & ((1u << LK_SITE_BITS) - 1), ++n)
    {
        const struct lk_site_entry* e = &l_lk_sites[i];
        struct lk_learned* l;
        struct lk_slot* slot;
        int ori_store;
        if (e->pc != pc || e->store != (store != 0))
            continue;
        any = 1;
        l_lk_activity = 1;
        l = &l_lk_learned[e->load];
        slot = &l_lk_slot[e->load];
        if (l->width != size)
            continue;
        if (!store)
        {
            slot->addr = address;
            slot->value = value;
            slot->valid = 1;
            slot->seq = ++l_lk_load_seq;
            l->last_hit = l_lk_run_frame;
            ++l_lk_n_loads;
            continue;
        }
        {
            int s;
            ori_store = 0;
            for (s = 0; s < l->nstores; ++s)
                if (l->store_pc[s] == pc)
                    ori_store = (l->store_ori >> s) & 1;
        }
        if (!slot->valid || (slot->value != value && !(ori_store && (slot->value | 1) == value)))
            continue;   /* an ori'd store's value, the loaded pixel with bit 0 forced on, is still that pixel */
        /* a store more than one load feeds (a loop's first load and its reload in the loop branch's delay slot)
         * takes the latest load that holds its value: a stale slot of the same value is no source */
        {
            uint32_t j, m;
            int later = 0;
            for (j = (i + 1) & ((1u << LK_SITE_BITS) - 1), m = n + 1; l_lk_sites[j].pc != 0 && m < (1u << LK_SITE_BITS) && !later;
                 j = (j + 1) & ((1u << LK_SITE_BITS) - 1), ++m)
            {
                const struct lk_site_entry* e2 = &l_lk_sites[j];
                const struct lk_slot* s2 = &l_lk_slot[e2->load];
                const struct lk_learned* l2 = &l_lk_learned[e2->load];
                int s, ori2 = 0;
                if (e2->pc != pc || !e2->store || l2->width != size || !s2->valid || (int32_t)(s2->seq - slot->seq) <= 0)
                    continue;
                for (s = 0; s < l2->nstores; ++s)
                    if (l2->store_pc[s] == pc)
                        ori2 = (l2->store_ori >> s) & 1;
                if (s2->value == value || (ori2 && (s2->value | 1) == value))
                    later = 1;
            }
            if (later)
                continue;
        }
        if ((address & UINT32_C(0xc0000000)) != UINT32_C(0x80000000) ||
            (slot->addr & UINT32_C(0xc0000000)) != UINT32_C(0x80000000))
            ++l_lk_n_unmapped;   /* TLB-mapped: not supported */
        else if (!lk_src_watched(slot->addr & UINT32_C(0x1fffffff)))
        {
            /* not journaled. Counted against the load (a shared copy routine) only if the source was never
             * inside a listed frame buffer this session: a buffer briefly off the list is no other data */
            const uint32_t sp = (slot->addr & UINT32_C(0x1fffffff)) / TW_PAGE;
            if (sp >= TW_PAGES || !l_lk_ever_want[sp])
                ++l->n_out;
        }
        else
        {
            const uint32_t src = slot->addr & UINT32_C(0x1fffffff);
            const uint32_t sp = src / TW_PAGE;
            int bad = 0, unknown = 0, edge = 0;
            ++l->n_in;
            if (sp < TW_PAGES)
            {
                if (!l_lk_src_page[sp])
                {
                    l_lk_src_page[sp] = 1;   /* re-armed for re-runs, stepped on */
                    l_lk_src_any = 1;
                }
                /* a buffer's partial edge page is never protected, so its writes are never
                 * seen: such a copy is drawn but neither verifies nor fails its load */
                edge = !l_want[sp];
                /* judged per page, in this run's order */
                if (l_lk_pr_run[sp] != l_lk_run_id)
                {
                    l_lk_pr_run[sp] = l_lk_run_id;
                    l_lk_pr_seq[sp] = ++l_lk_seq;
                }
                if (!edge)
                {
                    bad = l_lk_pw_run[sp] == l_lk_run_id && l_lk_pw_seq[sp] < l_lk_pr_seq[sp];
                    /* opened by a read past the step caps: dropped for this run, but no verdict on the load */
                    unknown = !bad && l_lk_pu_run[sp] == l_lk_run_id;
                }
            }
            if (edge)
                ++l_lk_n_unverified;
            if (!l_lk_run_hidden)
            {
                /* the shown frame's copies, for its frame-end check (lk_verify_shown) */
                if (l->copy_frame != l_lk_run_frame)
                {
                    l->copy_frame = l_lk_run_frame;
                    l->copy_seq = ++l_lk_seq;
                    l->src_min = l->src_max = src;
                    l->n_good = l->n_bad = 0;
                }
                else if (src < l->src_min)
                    l->src_min = src;
                else if (src > l->src_max)
                    l->src_max = src;
                if (bad)
                    ++l->n_bad;
                else if (!unknown && !edge)
                    ++l->n_good;
            }
            if (bad || unknown)
            {
                /* not a copy of the picture: the plugin draws nothing for these texels;
                 * journaled as dropped, so a copy or image of an earlier frame there stops showing */
                ++l_lk_n_dropped;
                lk_journal_add(address & UINT32_C(0x1fffffff), src, (uint32_t)size, l->pending ? l->group : 0, 2u);
            }
            else
            {
                /* an ori'd store's copy has its 5551 alpha bit forced on; a property of
                 * the store site, never of the pixel's own bit 0 */
                lk_journal_add(address & UINT32_C(0x1fffffff), src, (uint32_t)size, l->pending ? l->group : 0,
                               ori_store ? 1u : 0u);
                ++l_lk_n_copies;
            }
        }
        return;   /* one record per store */
    }
    if (store && any)
        ++l_lk_n_computed;
    if (store && l_lk_store_learn)
        lk_draw_access(pc, address, size);   /* not a copy: a draw site's store into the picture */
    if (!store && !any && l_lk_rsite_count > 0)
    {
        /* A rejected load on its stub: past LK_REJ_FAST_CALLS calls in a shown frame it goes back to the fast path
         * for the rest of its verdict if under 1/16 of its reads are inside watched pages. One that mostly reads
         * inside stays on its stub (its pages stay inaccessible, so other loads reading them are still learned)
         * unless it makes LK_REJ_FAST_INSIDE calls in one shown frame. */
        for (i = ((pc >> 2) * UINT32_C(2654435761)) >> (32 - LK_RSITE_BITS), n = 0; l_lk_rsites[i] >= 0 && n < (1u << LK_RSITE_BITS);
             i = (i + 1) & ((1u << LK_RSITE_BITS) - 1), ++n)
        {
            struct lk_rejected* r = &l_lk_rejected[l_lk_rsites[i]];
            uint32_t page;
            if (r->pc != pc || r->fast)
                continue;
            if (l_lk_run_hidden)
                break;   /* calls are counted in shown frames only */
            if (r->cframe != l_lk_frame)
            {
                r->cframe = l_lk_frame;
                r->calls = r->inside = 0;
            }
            ++r->calls;
            ++l_lkf_rejcalls;
            page = (address & UINT32_C(0x1fffffff)) / TW_PAGE;
            if ((address & UINT32_C(0xc0000000)) == UINT32_C(0x80000000) && page < TW_PAGES && l_want[page])
                ++r->inside;
            if (r->calls >= LK_REJ_FAST_CALLS &&
                (r->inside * 16 < r->calls || r->calls >= lk_rej_fast_inside()))
            {
                r->fast = 1;
                ++l_lkf_rejfast;
                l_lk_changed = 1;   /* sites restored and tables rebuilt at the frame end */
            }
            break;
        }
    }
}


void fblock_lk_access(uint32_t pcaddr, uint32_t address, int size, int store, uint64_t value)
{
    lk_access(pcaddr, address, size, store, value);
}

/* A frame starts running (shown or hidden). The journal of this frame and any
 * later one belongs to a run that is undone. The values in flight are put back
 * as they were when this frame began last time (a copy may straddle the frame
 * start, and a re-run starts from the save taken there). */
static void lk_run_frame(int frame)
{
    struct lk_slot* at = l_lk_slot_at[(unsigned)frame % LK_RING];
    int* tag = &l_lk_slot_frame[(unsigned)frame % LK_RING];
    l_lk_run_frame = frame;
    if (++l_lk_run_id == 0)
    {
        /* wrapped: no page keeps a stale run */
        memset(l_lk_pw_run, 0, sizeof(l_lk_pw_run));
        memset(l_lk_pr_run, 0, sizeof(l_lk_pr_run));
        memset(l_lk_pu_run, 0, sizeof(l_lk_pu_run));
        memset(l_lk_stepc_run, 0, sizeof(l_lk_stepc_run));
        memset(l_lk_ro_run, 0, sizeof(l_lk_ro_run));
        memset(l_lk_dw_run, 0, sizeof(l_lk_dw_run));
        memset(l_lk_rd_run, 0, sizeof(l_lk_rd_run));
        l_lk_run_id = 1;
    }
    lk_step_reset();   /* a run starts with no step pending */
    l_lk_step_n = 0;
    if (frame < l_lk_dirty_from)
        l_lk_dirty_from = frame;
    while (l_lk_journal_count > l_lk_journal_head && l_lk_journal[l_lk_journal_count - 1].frame >= frame)
        --l_lk_journal_count;
    /* draws of an undone run not handed over yet go; handed-over ones stay drawn */
    while (l_lk_draw_count > l_lk_draw_head && l_lk_draws[l_lk_draw_count - 1].frame >= frame)
        --l_lk_draw_count;
    l_lk_draw_page = -1;
    if (frame <= l_lk_last_started)
    {
        if (*tag == frame + 1)
            memcpy(l_lk_slot, at, sizeof(l_lk_slot));
        else
            memset(l_lk_slot, 0, sizeof(l_lk_slot));
    }
    memcpy(at, l_lk_slot, sizeof(l_lk_slot));
    *tag = frame + 1;
    l_lk_last_started = frame;
}

/* The journal from record i on as a rectangle: rows of one length in one frame
 * whose destination and source advance by a fixed stride. Returns the rows. */
static int lk_rect(int i, int64_t* ds, int64_t* ss)
{
    const struct lk_rec* r = &l_lk_journal[i];
    int rows = 1;
    *ds = 0;
    *ss = 0;
    if (i + 1 < l_lk_journal_count && l_lk_journal[i + 1].frame == r->frame && l_lk_journal[i + 1].len == r->len &&
        l_lk_journal[i + 1].alpha == r->alpha && l_lk_journal[i + 1].seg == r->seg)
    {
        *ds = (int64_t)l_lk_journal[i + 1].dst - r->dst;
        *ss = (int64_t)l_lk_journal[i + 1].src - r->src;
        while (i + rows < l_lk_journal_count && l_lk_journal[i + rows].frame == r->frame &&
               l_lk_journal[i + rows].len == r->len && l_lk_journal[i + rows].alpha == r->alpha &&
               l_lk_journal[i + rows].seg == r->seg &&
               (int64_t)l_lk_journal[i + rows].dst - l_lk_journal[i + rows - 1].dst == *ds &&
               (int64_t)l_lk_journal[i + rows].src - l_lk_journal[i + rows - 1].src == *ss)
            ++rows;
    }
    if (rows == 1)
        *ds = *ss = 0;
    return rows;
}

/* The frontend: the journal's rectangles of every frame run since the last
 * call (*from: the oldest such frame, INT_MAX for none), seven words each:
 * frame, destination, source, row length, rows (bit 31: 5551 alpha forced on;
 * bit 30: a dropped copy), destination stride, source stride (RDRAM offsets and
 * bytes; strides signed). Returns how many. */
EXPORT int CALL RmgkLockTakeRects(int* from, uint32_t* out, int max)
{
    int i = l_lk_journal_head, n = 0;
    if (from != NULL)
        *from = INT_MAX;
    if (!lk_on() || out == NULL || max <= 0)
        return 0;
    if (from != NULL)
        *from = l_lk_dirty_from;
    while (i < l_lk_journal_count && l_lk_journal[i].frame < l_lk_dirty_from)
        ++i;
    while (i < l_lk_journal_count && n < max)
    {
        int64_t ds, ss;
        const int rows = lk_rect(i, &ds, &ss);
        const struct lk_rec* r = &l_lk_journal[i];
        uint32_t* o = out + (size_t)n * 7;
        o[0] = (uint32_t)r->frame;
        o[1] = r->dst;
        o[2] = r->src;
        o[3] = r->len;
        /* bit 31: alpha forced; bit 30: dropped, not a copy of the picture */
        o[4] = (uint32_t)rows | (r->alpha == 1 ? UINT32_C(0x80000000) : 0) | (r->alpha == 2 ? UINT32_C(0x40000000) : 0);
        o[5] = (uint32_t)(int32_t)ds;
        o[6] = (uint32_t)(int32_t)ss;
        ++n;
        i += rows;
    }
    /* full: the rest from the frame it stopped in, at the next call */
    l_lk_dirty_from = i < l_lk_journal_count ? l_lk_journal[i].frame : INT_MAX;
    return n;
}

/* List-start delivery: before each display list of a shown frame, when the journal gained records since
 * the last call, the frontend's callback (RmgkLockSetDListHook) takes the rectangles (RmgkLockTakeRects) and
 * hands them to the plugin, so copies are drawn before the list draws over their source. The frame end still
 * takes every rectangle of the frame. Re-runs deliver only when they draw (RmgkLockRunDraws); nothing reaches RDRAM, the CPU or the state. */
typedef void (*lk_dl_hook_t)(void);
static lk_dl_hook_t l_lk_dl_hook = NULL;
static uint32_t l_lk_dl_seen = 0;

EXPORT void CALL RmgkLockSetDListHook(lk_dl_hook_t hook)
{
    l_lk_dl_hook = hook;
    l_lk_dl_seen = l_lk_adds;
}

/* Draw records ride the same list-start delivery: before each list of a shown frame and before the
 * frame is shown (UpdateScreen), when records are waiting, the frontend's draw hook has the plugin take them
 * (RmgkLockTakeDraws) and draw those pixels from RDRAM. Gate off: never any record, one compare. */
static lk_dl_hook_t l_lk_draw_hook = NULL;

EXPORT void CALL RmgkLockSetDrawHook(lk_dl_hook_t hook)
{
    l_lk_draw_hook = hook;
}

/* The frontend: the hidden frame about to run draws its lists for real, so it delivers like a shown one */
static int l_lk_run_draws = 0;

EXPORT void CALL RmgkLockRunDraws(int on)
{
    l_lk_run_draws = on != 0;
}

static void lk_draw_deliver(void)
{
    if (l_lk_draw_count == l_lk_draw_head || l_lk_draw_hook == NULL || !l_lk_store_learn || !lk_on())
        return;
    l_lk_draw_hook();
}

static void lk_dl_start(void)
{
    int dirty;
    lk_draw_deliver();
    if (l_lk_dl_hook == NULL || l_lk_dl_seen == l_lk_adds || l_lk_journal_count == l_lk_journal_head || !lk_on())
        return;
    l_lk_dl_seen = l_lk_adds;
    dirty = l_lk_dirty_from;
    l_lk_dl_hook();
    /* the frame end takes all of it again (rectangles the plugin has are kept there) */
    if (dirty < l_lk_dirty_from)
        l_lk_dirty_from = dirty;
}

/* Journal frames that no rollback can reach any more (older than the
 * session's horizon): logged as rectangles, then dropped from the head. */
static void lk_journal_final(int upto)
{
    int i = l_lk_journal_head;
    if (l_lk_log != NULL)
    {
        while (i < l_lk_journal_count)
        {
            const struct lk_rec* r = &l_lk_journal[i];
            int rows;
            int64_t ds, ss;
            if (r->frame > upto)
                break;
            if (r->frame <= l_lk_final_frame)
            {
                ++i;
                continue;
            }
            rows = lk_rect(i, &ds, &ss);
            fprintf(l_lk_log, "jfinal frame=%d dst=0x%06x src=0x%06x len=%u rows=%d dstride=%lld sstride=%lld\n", r->frame,
                    r->dst, r->src, r->len, rows, (long long)(rows > 1 ? ds : 0), (long long)(rows > 1 ? ss : 0));
            i += rows;
        }
    }
    if (upto > l_lk_final_frame)
        l_lk_final_frame = upto;
    while (l_lk_journal_head < l_lk_journal_count && l_lk_journal[l_lk_journal_head].frame <= upto)
        ++l_lk_journal_head;
    if (l_lk_journal_head == l_lk_journal_count)
        l_lk_journal_head = l_lk_journal_count = 0;
}

/* 0 not rejected, 1 rejected (kept on its stub), 2 rejected and back on the fast path */
static int lk_is_rejected(uint32_t pc, uint32_t code)
{
    int k;
    for (k = 0; k < l_lk_rejected_count; ++k)
        if (l_lk_rejected[k].pc == pc && l_lk_rejected[k].code == code && l_lk_rejected[k].until > l_lk_frame)
            return l_lk_rejected[k].fast ? 2 : 1;
    return 0;
}

/* a verdict: static (the code's shape) for the session, dynamic for LK_REJECT_FRAMES
 * shown frames. Never written to the file. An entry already there (expired or not) is reused. */
static void lk_reject_add(uint32_t pc, uint32_t code, int fast, int dynamic)
{
    int k;
    for (k = 0; k < l_lk_rejected_count; ++k)
        if (l_lk_rejected[k].pc == pc && l_lk_rejected[k].code == code)
            break;
    if (k == l_lk_rejected_count)
    {
        if (l_lk_rejected_count >= LK_MAX_REJECTED)
            return;
        ++l_lk_rejected_count;
    }
    l_lk_rejected[k].pc = pc;
    l_lk_rejected[k].code = code;
    l_lk_rejected[k].fast = (uint8_t)fast;
    l_lk_rejected[k].until = dynamic ? l_lk_frame + LK_REJECT_FRAMES : INT_MAX;
    l_lk_rejected[k].cframe = -1;
    l_lk_rejected[k].calls = l_lk_rejected[k].inside = 0;
    if (l_lk_rejected[k].until < l_lk_reject_next)
        l_lk_reject_next = l_lk_rejected[k].until;
    lk_sites_build();   /* its stub calls are counted from now on */
}

/* the user file's copy of an entry goes (it failed in this session) */
/* The seed's entries (never written to the user file, even when learned again after a failure)
 * and the entries this instance saw fail (kept out of the file when it is merged at a write) */
struct lk_key
{
    uint32_t pc, code;
};
static struct lk_key l_lk_seedkeys[LK_MAX_FILE];
static int l_lk_seedkey_count = 0;
static struct lk_key l_lk_failed[LK_MAX_FILE];
static int l_lk_failed_count = 0;

static int lk_key_find(const struct lk_key* keys, int n, uint32_t pc, uint32_t code)
{
    int k;
    for (k = 0; k < n; ++k)
        if (keys[k].pc == pc && keys[k].code == code)
            return k;
    return -1;
}

static void lk_file_drop(uint32_t pc, uint32_t code)
{
    int k;
    if (lk_key_find(l_lk_failed, l_lk_failed_count, pc, code) < 0 && l_lk_failed_count < LK_MAX_FILE)
    {
        l_lk_failed[l_lk_failed_count].pc = pc;
        l_lk_failed[l_lk_failed_count].code = code;
        ++l_lk_failed_count;
    }
    for (k = 0; k < l_lk_file_count; ++k)
        if (l_lk_file[k].pc == pc && l_lk_file[k].code == code)
        {
            l_lk_file[k] = l_lk_file[--l_lk_file_count];
            l_lk_file_dirty = 1;
            return;
        }
}

static void lk_remove(int k);
static void lk_sites_build(void);

/* A learned load whose copies are overwhelmingly of other data is a shared copy
 * routine (bcopy); it goes back to the fast path for the session (memory only) */
static void lk_shared_check(void)
{
    int k = 0;
    /* counted per window of LK_GUARD_WINDOW shown frames: an old burst does not add up */
    const int window_end = l_lk_frame > 0 && l_lk_frame % LK_GUARD_WINDOW == 0;
    while (k < l_lk_learned_count)
    {
        struct lk_learned* l = &l_lk_learned[k];
        if (l->n_out < 4096 || l->n_out < 16 * (l->n_in + 1))
        {
            if (window_end)
                l->n_in = l->n_out = 0;
            ++k;
            continue;
        }
        lk_reject_add(l->pc, l->code, 1, 1);
        lk_file_drop(l->pc, l->code);
        ++l_lk_n_guard;
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "unlearn pc=0x%08x code=%08x frame=%d learned=%d why=mostly_other_data in=%u out=%u\n", l->pc,
                    l->code, l_lk_frame, l->learn_frame, l->n_in, l->n_out);
        lk_remove(k);
        lk_sites_build();
        l_lk_changed = 1;
    }
}

static int l_lk_block_wrote = 0;   /* the read's guest block also wrote into a watched page this frame */
/* set while a fault learns (lk_fault): what lk_learn records for lk_verify */
static int l_lk_fault_tag = 0;
static uint32_t l_lk_fault_group, l_lk_fault_block, l_lk_fault_off, l_lk_fault_seq;

/* 1 if pc was added */
static int lk_learn(uint32_t pc, uint32_t off_min, uint32_t off_max, const char* how)
{
    const uint32_t code = lk_code_hash(pc);
    struct lk_learned cand;
    const char* why = NULL;
    uint32_t page;
    int k, walk_added;
    if (code == 0 || lk_is_rejected(pc, code))
        return 0;
    for (k = 0; k < l_lk_learned_count; ++k)
        if (l_lk_learned[k].pc == pc && l_lk_learned[k].code == code)
            return 0;
    memset(&cand, 0, sizeof(cand));
    cand.pc = pc;
    cand.code = code;
    cand.last_hit = l_lk_frame;
    cand.copy_frame = -1;
    cand.vframe = -1;
    cand.seed = lk_key_find(l_lk_seedkeys, l_lk_seedkey_count, pc, code) >= 0;   /* keeps its seed identity */
    lk_pair(&cand);
    walk_added = l_lk_walk_added;
    if (cand.ori1 && l_lk_log != NULL)
        fprintf(l_lk_log, "ori1 pc=0x%08x frame=%d nstores=%d\n", pc, l_lk_frame, (int)cand.nstores);
    if (cand.width == 0)
        why = "not_plain_load";
    else if (cand.nstores == 0)
        why = "no_store";
    else if (l_lk_block_wrote)
        why = "block_writes_buffer";
    for (page = off_min / TW_PAGE; why == NULL && page <= off_max / TW_PAGE && page < TW_PAGES; ++page)
        if (l_lk_wrote[page])
            why = "cpu_wrote_source";
    if (why != NULL
        )
    {
        /* the code's shape: for the session; the write rules depend on what the frame did: they expire */
        lk_reject_add(pc, code, 0, why[0] == 'c' || why[0] == 'b');   /* cpu_wrote_source, block_writes_buffer */
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "reject pc=0x%08x code=%08x frame=%d how=%s why=%s\n", pc, code, l_lk_frame, how, why);
        return 0;
    }
    if (l_lk_learned_count >= LK_MAX_LEARNED)
    {
        /* full: the entry whose load ran longest ago goes (its sites are restored) */
        int old = 0;
        for (k = 1; k < l_lk_learned_count; ++k)
            if (l_lk_learned[k].last_hit < l_lk_learned[old].last_hit)
                old = k;
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "evict pc=0x%08x code=%08x last_hit=%d frame=%d\n", l_lk_learned[old].pc,
                    l_lk_learned[old].code, l_lk_learned[old].last_hit, l_lk_frame);
        l_lk_learned[old] = l_lk_learned[--l_lk_learned_count];
        l_lk_slot[old] = l_lk_slot[l_lk_learned_count];
        memset(l_lk_slot_frame, 0, sizeof(l_lk_slot_frame));   /* indices moved: no old snapshot applies */
    }
    if (l_lk_fault_tag)
    {
        cand.pending = 1;
        l_lk_pending_any = 1;
        cand.learn_frame = l_lk_run_frame;
        cand.group = l_lk_fault_group;
        cand.block = l_lk_fault_block;
        cand.fault_off = l_lk_fault_off;
        cand.fault_seq = l_lk_fault_seq;
        cand.learn_hidden = (uint8_t)l_lk_run_hidden;
    }
    memset(&l_lk_slot[l_lk_learned_count], 0, sizeof(l_lk_slot[0]));
    l_lk_learned[l_lk_learned_count++] = cand;
    lk_sites_build();
    l_lk_changed = 1;   /* the file is written once it is verified (lk_verify_shown) */
    if (l_lk_log != NULL)
    {
        fprintf(l_lk_log, "learn pc=0x%08x code=%08x frame=%d how=%s width=%d stores=%d", pc, code, l_lk_frame, how,
                cand.width, cand.nstores);
        for (k = 0; k < cand.nstores; ++k)
            fprintf(l_lk_log, " 0x%08x", cand.store_pc[k]);
        fprintf(l_lk_log, "%s walk_added=%d\n", why != NULL ? " (learnall)" : "", walk_added);
    }
    return 1;
}

static int lk_is_learned(uint32_t pc)
{
    int k;
    for (k = 0; k < l_lk_learned_count; ++k)
        if (l_lk_learned[k].pc == pc)
            return 1;
    return 0;
}

/* Only the first load to touch a watched page faults; the loads next to it
 * (an unrolled copy loop) read through the page it opened. So with a learned
 * load come the plain loads of the same compiled guest block that have the
 * same width and base register, when they pair with a store too. */
static void lk_learn_siblings_in(uint32_t pc, uint32_t block, uint32_t slen, uint32_t off_min, uint32_t off_max)
{
    const uint32_t w = lk_word(pc);
    uint32_t k;
    if (!lk_is_learned(pc) || block == 0 || (block & UINT32_C(0xc0000000)) != UINT32_C(0x80000000))
        return;
    for (k = 0; k < slen && k < 1024; ++k)
    {
        const uint32_t at = block + 4 * k, v = lk_word(at);
        if (at == pc || lk_load_width(v) != lk_load_width(w) || ((v >> 21) & 31) != ((w >> 21) & 31) || lk_is_learned(at))
            continue;
        lk_learn(at, off_min, off_max, "sibling");
    }
}

static void lk_learn_siblings(uint32_t pc, const struct lk_agg* a)
{
    lk_learn_siblings_in(pc, a->block, a->slen, a->off_min, a->off_max);
}

/* An entry goes (rejected by a frame-end rule): its slots move with the last one. */
static void lk_remove(int k)
{
    int r;
    const int last = --l_lk_learned_count;
    l_lk_learned[k] = l_lk_learned[last];
    l_lk_slot[k] = l_lk_slot[last];
    for (r = 0; r < LK_RING; ++r)
        l_lk_slot_at[r][k] = l_lk_slot_at[r][last];
}

/* Drop the journal records of a group learned at a fault (not yet handed to the
 * frontend: rules run at the frame end before it takes rectangles). Returns the
 * oldest frame dropped. */
static int lk_journal_drop(uint32_t tag)
{
    int i, o = l_lk_journal_head, oldest = INT_MAX;
    for (i = l_lk_journal_head; i < l_lk_journal_count; ++i)
    {
        if (l_lk_journal[i].tag == tag)
        {
            if (l_lk_journal[i].frame < oldest)
                oldest = l_lk_journal[i].frame;
            continue;
        }
        l_lk_journal[o++] = l_lk_journal[i];
    }
    l_lk_journal_count = o;
    return oldest;
}

/* Loads learned at a fault since the last frame end: the rules that need the
 * whole frame (the block also writes the frame buffer; the CPU wrote the source).
 * A group that fails is rejected with its siblings and its records dropped. */
static void lk_verify(void)
{
    int k = 0;
    while (k < l_lk_learned_count)
    {
        struct lk_learned* l = &l_lk_learned[k];
        const uint32_t group = l->group;
        const char* why = NULL;
        int j, i;
        if (!l->pending)
        {
            ++k;
            continue;
        }
        if (l->learn_hidden)
        {
            /* The write flags this check reads belong to the shown frame (cleared when it
             * began), so a group learned in a re-run waits for a shown frame that copies with it; then
             * the order is that frame's: its first copy against the frame's first writes */
            uint32_t seq = UINT32_MAX;
            for (j = 0; j < l_lk_learned_count; ++j)
                if (l_lk_learned[j].pending && l_lk_learned[j].group == group && l_lk_learned[j].copy_frame == l_lk_frame &&
                    l_lk_learned[j].copy_seq < seq)
                    seq = l_lk_learned[j].copy_seq;
            if (seq == UINT32_MAX)
            {
                ++k;
                continue;
            }
            for (j = 0; j < l_lk_learned_count; ++j)
                if (l_lk_learned[j].pending && l_lk_learned[j].group == group)
                {
                    l_lk_learned[j].learn_hidden = 0;
                    l_lk_learned[j].fault_seq = seq;
                    if (l_lk_learned[j].copy_frame == l_lk_frame)
                        l_lk_learned[j].fault_off = l_lk_learned[j].src_min;
                }
        }
        {
            /* The group's copies in this shown frame, judged per page when they were made
             * (lk_access); it goes if most of them were dropped */
            uint32_t good = 0, bad = 0;
            for (j = 0; j < l_lk_learned_count && why == NULL; ++j)
            {
                const struct lk_learned* m = &l_lk_learned[j];
                if (!m->pending || m->group != group)
                    continue;
                for (i = 0; i < l_lk_agg_count; ++i)
                    if (l_lk_agg[i].kind == LK_WRITE && l_lk_agg[i].block != 0 && l_lk_agg[i].block == m->block)
                        why = "block_writes_buffer";
                if (m->copy_frame == l_lk_frame)
                {
                    good += m->n_good;
                    bad += m->n_bad;
                }
            }
            if (why == NULL && bad > good)
                why = "cpu_wrote_source";
        }
        if (why == NULL)
        {
            for (j = 0; j < l_lk_learned_count; ++j)
                if (l_lk_learned[j].pending && l_lk_learned[j].group == group)
                    l_lk_learned[j].pending = 0;
            continue;
        }
        for (j = 0; j < l_lk_learned_count;)
        {
            struct lk_learned* m = &l_lk_learned[j];
            if (!m->pending || m->group != group)
            {
                ++j;
                continue;
            }
            lk_reject_add(m->pc, m->code, 0, 1);
            lk_file_drop(m->pc, m->code);
            if (l_lk_log != NULL)
                fprintf(l_lk_log, "unlearn pc=0x%08x code=%08x frame=%d learned=%d why=%s\n", m->pc, m->code, l_lk_frame,
                        m->learn_frame, why);
            lk_remove(j);
        }
        {
            const int oldest = lk_journal_drop(group);
            if (oldest < l_lk_dirty_from)
                l_lk_dirty_from = oldest;
        }
        lk_sites_build();
        l_lk_changed = 1;   /* the file is unchanged: these entries were never written, the rejects stay in memory */
        k = 0;
    }
    l_lk_pending_any = 0;
    for (k = 0; k < l_lk_learned_count; ++k)
        if (l_lk_learned[k].pending)
            l_lk_pending_any = 1;
}

static void lk_file_add(const struct lk_learned* l)
{
    int k;
    for (k = 0; k < l_lk_file_count; ++k)
        if (l_lk_file[k].pc == l->pc && l_lk_file[k].code == l->code)
            return;
    if (l_lk_file_count >= LK_MAX_FILE || !l->paired || lk_key_find(l_lk_seedkeys, l_lk_seedkey_count, l->pc, l->code) >= 0)
        return;
    k = lk_key_find(l_lk_failed, l_lk_failed_count, l->pc, l->code);
    if (k >= 0)
        l_lk_failed[k] = l_lk_failed[--l_lk_failed_count];   /* verified again here: it may be written */
    l_lk_file[l_lk_file_count].pc = l->pc;
    l_lk_file[l_lk_file_count].code = l->code;
    l_lk_file[l_lk_file_count].width = l->width;
    l_lk_file[l_lk_file_count].nstores = l->nstores;
    memcpy(l_lk_file[l_lk_file_count].store_pc, l->store_pc, sizeof(l->store_pc));
    ++l_lk_file_count;
    l_lk_file_dirty = 1;
}

/* Every entry whose load copied in this shown frame, against the frame-end rules: it fails if most of its
 * copies came from pages the CPU wrote before their first read, or its block wrote a watched page. A failure
 * unlearns it for LK_REJECT_FRAMES and takes it out of the user file; after LK_VERIFY_FRAMES passing shown
 * frames it goes to the user file unless the seed has it. Records of re-runs are not checked here. */
static void lk_verify_shown(void)
{
    int k = 0, changed = 0;
    while (k < l_lk_learned_count)
    {
        struct lk_learned* l = &l_lk_learned[k];
        const char* why = NULL;
        int i;
        if (l->copy_frame != l_lk_frame || l->pending)
        {
            ++k;
            continue;
        }
        for (i = 0; i < l_lk_agg_count && why == NULL; ++i)
            if (l_lk_agg[i].kind == LK_WRITE && l_lk_agg[i].block != 0 && l->pc - l_lk_agg[i].block < 4 * l_lk_agg[i].slen)
                why = "block_writes_buffer";
        /* Pages written before their first read lost their records (lk_access); the load
         * goes only if most of its copy did */
        if (why == NULL && l->n_bad > l->n_good)
            why = "cpu_wrote_source";
        if (why == NULL)
        {
            /* A frame whose copies all came from unprotected edge pages or pages opened past
             * the step caps verifies nothing */
            if (l->vframe != l_lk_frame && l->n_good > 0)
            {
                l->vframe = l_lk_frame;
                if (++l->verified == LK_VERIFY_FRAMES && !l->seed)
                    lk_file_add(l);
            }
            ++k;
            continue;
        }
        ++l_lk_n_vfail;
        lk_reject_add(l->pc, l->code, 0, 1);
        lk_file_drop(l->pc, l->code);
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "unlearn pc=0x%08x code=%08x frame=%d learned=%d why=%s verified=%d seed=%d\n", l->pc, l->code,
                    l_lk_frame, l->learn_frame, why, l->verified, l->seed);
        lk_remove(k);
        changed = 1;
    }
    if (changed)
    {
        lk_sites_build();
        l_lk_changed = 1;
    }
}

/* dynamic verdicts that ran out: the load may be learned again; its sites go back to the fast path */
static void lk_expire(void)
{
    int k = 0;
    while (k < l_lk_rejected_count)
    {
        if (l_lk_rejected[k].until > l_lk_frame)
        {
            ++k;
            continue;
        }
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "expire pc=0x%08x code=%08x frame=%d fast=%d\n", l_lk_rejected[k].pc, l_lk_rejected[k].code,
                    l_lk_frame, l_lk_rejected[k].fast);
        l_lk_rejected[k] = l_lk_rejected[--l_lk_rejected_count];
        ++l_lk_n_expired;
        l_lk_changed = 1;
    }
    l_lk_reject_next = INT_MAX;
    for (k = 0; k < l_lk_rejected_count; ++k)
        if (l_lk_rejected[k].until < l_lk_reject_next)
            l_lk_reject_next = l_lk_rejected[k].until;
}

/* ---- the learned set on disk, per ROM -------------------------------------
 * <user data>/fblock/<ROM MD5>.txt: "learn pc code width stores..." and
 * "draw pc code width" lines. Loaded when a session starts on a ROM, written at a
 * frame end after it changed. An entry is used only when the code around its
 * pc hashes to its code, so a stale or foreign file is harmless. */
static int lk_persist_path(char* path, size_t size)
{
    const char* dir = ConfigGetUserDataPath();
    int n;
    if (dir == NULL || l_lk_rom[0] == '\0')
        return 0;
    n = snprintf(path, size, "%s%sfblock/%s.txt", dir,
                 (dir[0] != '\0' && dir[strlen(dir) - 1] != '/' && dir[strlen(dir) - 1] != '\\') ? "/" : "", l_lk_rom);
    return n > 0 && (size_t)n < size;
}

/* adds a draw site: a store that writes watched pages; returns its number */
static int lk_dsite_add(uint32_t pc, uint32_t code, int width)
{
    const int d = l_lk_dsite_count++;
    memset(&l_lk_dsites[d], 0, sizeof(l_lk_dsites[d]));
    l_lk_dsites[d].pc = pc;
    l_lk_dsites[d].code = code;
    l_lk_dsites[d].width = (uint8_t)width;
    l_lk_dsites[d].cframe = -1;
    if (l_lk_store_gate)
        l_lk_file_dirty = 1;
    return d;
}

/* one learned-set file: "learn" and "draw" lines ("reject" lines are ignored: a reject is re-derived at
 * its first fault). The code hash guards every entry: one that does not match the code in RDRAM is never
 * used. Entries are verified in the session like new ones (lk_verify_shown). */
static void lk_persist_read(const char* path, int seed)
{
    char line[512];
    FILE* f;
    int old_lines = 0;
    if (path == NULL || (f = osal_file_open(path, "r")) == NULL)
        return;
    while (fgets(line, sizeof(line), f) != NULL)
    {
        unsigned int pc = 0, code = 0, width = 0, st[LK_MAX_STORES];
        int n, k, dup = 0;
        if (strncmp(line, "reject", 6) == 0)
        {
            ++old_lines;   /* a "reject" line: ignored, dropped at the next write */
            continue;
        }
        if (strncmp(line, "draw ", 5) == 0)
        {
            /* A draw site ("draw pc code width"). Loaded whatever the store
             * gate; only a session with the gate on puts it on its stub (lk_sites_build), and only while the
             * code at its pc still hashes to its code (lk_dsite_live) */
            if (sscanf(line, "draw %x %x %u", &pc, &code, &width) == 3 && (width == 1 || width == 2 || width == 4 || width == 8) &&
                l_lk_dsite_count < LK_MAX_DSITES)
            {
                const int dirty = l_lk_file_dirty;
                for (k = 0; k < l_lk_dsite_count && !dup; ++k)
                    dup = l_lk_dsites[k].pc == pc && l_lk_dsites[k].code == code;
                if (!dup)
                    (void)lk_dsite_add(pc, code, (int)width);
                l_lk_file_dirty = dirty;
            }
            continue;
        }
        n = sscanf(line, "learn %x %x %u %x %x %x %x %x %x %x %x", &pc, &code, &width, &st[0], &st[1], &st[2], &st[3],
                   &st[4], &st[5], &st[6], &st[7]);
        if (n < 4 || !(width == 1 || width == 2 || width == 4 || width == 8))
            continue;
        if (seed && l_lk_seedkey_count < LK_MAX_FILE && lk_key_find(l_lk_seedkeys, l_lk_seedkey_count, pc, code) < 0)
        {
            l_lk_seedkeys[l_lk_seedkey_count].pc = pc;
            l_lk_seedkeys[l_lk_seedkey_count].code = code;
            ++l_lk_seedkey_count;
        }
        for (k = 0; k < l_lk_learned_count; ++k)
            if (l_lk_learned[k].pc == pc && l_lk_learned[k].code == code)
            {
                dup = 1;
                if (seed)
                    l_lk_learned[k].seed = 1;
            }
        if (!dup && !lk_is_rejected(pc, code) && l_lk_learned_count < LK_MAX_LEARNED)
        {
            struct lk_learned* l = &l_lk_learned[l_lk_learned_count];
            memset(l, 0, sizeof(*l));
            memset(&l_lk_slot[l_lk_learned_count], 0, sizeof(l_lk_slot[0]));
            l->pc = pc;
            l->code = code;
            l->width = (uint8_t)width;
            l->paired = 1;
            l->ori_check = 1;
            l->nstores = (uint8_t)(n - 3);
            for (k = 0; k < l->nstores; ++k)
                l->store_pc[k] = st[k];
            l->last_hit = -1;
            l->copy_frame = -1;
            l->vframe = -1;
            l->seed = (uint8_t)seed;
            if (!seed)
            {
                lk_file_add(l);   /* kept in the file unless it fails here */
                l_lk_file_dirty = 0;
            }
            ++l_lk_learned_count;
        }
    }
    fclose(f);
    if (old_lines > 0 && !seed)
        l_lk_file_dirty = 1;
}

/* At ROM start: this machine's learned set (user data), then the seed shipped with the build (shared
 * data, Data/fblock/<MD5>.seed.txt, read only), so the first copy a player sees is complete, e.g. the
 * rows of the Smash photo in the buffer's partial last page. */
static void lk_persist_load(void)
{
    char path[1024], name[64];
    if (!lk_persist_path(path, sizeof(path)))
        return;
    lk_persist_read(path, 0);
    snprintf(name, sizeof(name), "fblock/%s.seed.txt", l_lk_rom);
    lk_persist_read(ConfigGetSharedDataFilepath(name), 1);
    if (l_lk_log != NULL)
        fprintf(l_lk_log, "persist load learned=%d rejected=%d\n", l_lk_learned_count, l_lk_rejected_count);
}

/* A write is a snapshot of the set (a job), written by lk_persist_job on a short-lived worker
 * thread at the rate-limited point, or on the calling thread at session end and ROM switch. The job
 * re-reads the file and writes the union of its learns and the snapshot's (another instance of the
 * same ROM may have added some), minus the entries this instance saw fail and the seed's. */
struct lk_job
{
    char path[1024];
    int n, nf, ns;
    struct lk_file_entry e[LK_MAX_FILE * 2];
    struct lk_key failed[LK_MAX_FILE], seed[LK_MAX_FILE];
    /* draw sites: this instance's, the file's others, and the ones its guard put back (left out) */
    int nd, ndf;
    struct lk_key d[LK_MAX_DSITES * 2], dfast[LK_MAX_DSITES];
    uint8_t dw[LK_MAX_DSITES * 2];
};
static struct lk_job* l_lk_job = NULL;      /* the worker's job (owned by it while it runs) */
#ifdef OSAL_PAGEFAULT
static int l_lk_job_thread = 0;             /* the worker runs, or ran and wasn't joined yet */
#endif
static volatile long l_lk_job_state = 0;   /* 0 none, 1 running, 2 written, 3 failed */
static long long l_lk_n_writes = 0;
static long long l_lk_write_us = -1;        /* the last write point's frame-end cost (log) */

static int lk_persist_job(struct lk_job* j)
{
    char tmp[1040], line[512];
    FILE* f;
    int k, s, ok, n0 = j->n, nd0 = j->nd;
#ifdef _WIN32
    const unsigned long process = GetCurrentProcessId();
#else
    const unsigned long process = (unsigned long)getpid();
#endif
    snprintf(tmp, sizeof(tmp), "%s", j->path);
    *strrchr(tmp, '/') = '\0';
    osal_mkdirp(tmp, 0700);
    /* a name of its own: another instance may write the same set now */
    snprintf(tmp, sizeof(tmp), "%s.%lu.tmp", j->path, process);
    /* merge: the file's learns this snapshot lacks */
    if ((f = osal_file_open(j->path, "r")) != NULL)
    {
        while (fgets(line, sizeof(line), f) != NULL && j->n < LK_MAX_FILE * 2)
        {
            unsigned int pc = 0, code = 0, width = 0, st[LK_MAX_STORES];
            int dup = 0;
            int n;
            if (strncmp(line, "draw ", 5) == 0)
            {
                if (sscanf(line, "draw %x %x %u", &pc, &code, &width) == 3 && (width == 1 || width == 2 || width == 4 || width == 8) &&
                    j->nd < LK_MAX_DSITES * 2 && lk_key_find(j->d, nd0, pc, code) < 0 && lk_key_find(j->dfast, j->ndf, pc, code) < 0)
                {
                    j->d[j->nd].pc = pc;
                    j->d[j->nd].code = code;
                    j->dw[j->nd] = (uint8_t)width;
                    ++j->nd;
                }
                continue;
            }
            n = sscanf(line, "learn %x %x %u %x %x %x %x %x %x %x %x", &pc, &code, &width, &st[0], &st[1], &st[2],
                       &st[3], &st[4], &st[5], &st[6], &st[7]);
            if (n < 4 || !(width == 1 || width == 2 || width == 4 || width == 8))
                continue;
            for (k = 0; k < n0 && !dup; ++k)
                dup = j->e[k].pc == pc && j->e[k].code == code;
            if (dup || lk_key_find(j->failed, j->nf, pc, code) >= 0)
                continue;
            j->e[j->n].pc = pc;
            j->e[j->n].code = code;
            j->e[j->n].width = (uint8_t)width;
            j->e[j->n].nstores = (uint8_t)(n - 3);
            for (s = 0; s < n - 3; ++s)
                j->e[j->n].store_pc[s] = st[s];
            ++j->n;
        }
        fclose(f);
    }
    if ((f = osal_file_open(tmp, "w")) == NULL)
        return 0;
    /* learned entries only: verified in LK_VERIFY_FRAMES shown frames, or read from this
     * file and not failed; never the seed's */
    for (k = 0; k < j->n; ++k)
    {
        const struct lk_file_entry* l = &j->e[k];
        if (lk_key_find(j->seed, j->ns, l->pc, l->code) >= 0)
            continue;
        fprintf(f, "learn %08x %08x %u", l->pc, l->code, l->width);
        for (s = 0; s < l->nstores; ++s)
            fprintf(f, " %08x", l->store_pc[s]);
        fprintf(f, "\n");
    }
    for (k = 0; k < j->nd; ++k)
        fprintf(f, "draw %08x %08x %u\n", j->d[k].pc, j->d[k].code, j->dw[k]);
    /* temp file, then replace; on any error the old file stays */
    ok = fflush(f) == 0 && !ferror(f);
    ok = fclose(f) == 0 && ok;
    ok = ok && osal_file_replace(tmp, j->path) == 0;
    if (!ok)
        remove(tmp);
    return ok;
}

#ifdef OSAL_PAGEFAULT
static void lk_persist_thread(void* arg)
{
    osal_atomic_set(&l_lk_job_state, lk_persist_job((struct lk_job*)arg) ? 2 : 3);
}
#endif

/* the worker's end: its job freed; a failed write makes the set dirty again (wait: block until it ends) */
static void lk_persist_reap(int wait)
{
#ifdef OSAL_PAGEFAULT
    if (!l_lk_job_thread)
        return;
    if (!wait && l_lk_job_state == 1)
        return;
    osal_worker_join();
    l_lk_job_thread = 0;
    if (l_lk_job_state == 3)
        l_lk_file_dirty = 1;
    l_lk_job_state = 0;
    free(l_lk_job);
    l_lk_job = NULL;
#else
    (void)wait;
#endif
}

/* background: on a worker thread (the rate-limited point); else on this thread (session end, ROM switch) */
static void lk_persist_save_ex(int background)
{
    struct lk_job* j;
    const char* readOnly = getenv("RMGK_READ_ONLY_USER_FILES");
    lk_persist_reap(1);   /* one write at a time, in order */
    l_lk_file_dirty = 0;
    /* a live replay viewer window: the main window owns the user's files (api/config.c) */
    if (readOnly != NULL && readOnly[0] != '\0' && readOnly[0] != '0')
        return;
    if ((j = (struct lk_job*)malloc(sizeof(*j))) == NULL)
    {
        l_lk_file_dirty = 1;
        return;
    }
    if (!lk_persist_path(j->path, sizeof(j->path)))
    {
        free(j);
        return;
    }
    j->n = l_lk_file_count;
    memcpy(j->e, l_lk_file, sizeof(l_lk_file[0]) * (size_t)l_lk_file_count);
    j->nf = l_lk_failed_count;
    memcpy(j->failed, l_lk_failed, sizeof(l_lk_failed[0]) * (size_t)l_lk_failed_count);
    j->ns = l_lk_seedkey_count;
    memcpy(j->seed, l_lk_seedkeys, sizeof(l_lk_seedkeys[0]) * (size_t)l_lk_seedkey_count);
    {
        int k;
        j->nd = j->ndf = 0;
        for (k = 0; k < l_lk_dsite_count; ++k)
        {
            struct lk_key* key = l_lk_dsites[k].fast ? &j->dfast[j->ndf++] : &j->d[j->nd];
            key->pc = l_lk_dsites[k].pc;
            key->code = l_lk_dsites[k].code;
            if (!l_lk_dsites[k].fast)
                j->dw[j->nd++] = l_lk_dsites[k].width;
        }
    }
    ++l_lk_n_writes;
#ifdef OSAL_PAGEFAULT
    if (background)
    {
        l_lk_job = j;
        l_lk_job_state = 1;
        l_lk_job_thread = osal_worker_start(lk_persist_thread, j);
        if (l_lk_job_thread)
            return;
        l_lk_job = NULL;
        l_lk_job_state = 0;
    }
#else
    (void)background;
#endif
    if (!lk_persist_job(j))
        l_lk_file_dirty = 1;   /* tried again at the next write point */
    free(j);
}

static void lk_persist_save(void)
{
    lk_persist_save_ex(0);
}

/* The frame's reads by game code (shown, hidden or between frames): learn
 * their loads. A read inside a C memory function names the instruction after
 * the load (the stub passes pc + 4). A fault in a delay slot is resolved to
 * the branch before it: the load is the slot. Then the recompiler is told. */
static void lk_learn_frame(void)
{
    int i;
    const int count = l_lk_agg_count;
    const int activity = l_lk_activity;
    if (!l_lk_session)
        return;
    if (l_lk_job_state >= 2)
        lk_persist_reap(0);   /* the worker ended: a failed write is due again */
    l_lk_activity = 0;
    /* An ordinary frame (no fault, no learned load or store ran, nothing pending, no guard
     * window end, no verdict due, nothing to write or patch) has nothing to check */
    if (count == 0 && !activity && !l_lk_pending_any && !l_lk_changed && !l_lk_file_dirty &&
        !(l_lk_frame > 0 && l_lk_frame % LK_GUARD_WINDOW == 0) && l_lk_frame < l_lk_reject_next)
        return;
    for (i = 0; i < count; ++i)
    {
        const struct lk_agg* a = &l_lk_agg[i];
        uint32_t pc;
        if (a->pc == 0 || (a->kind != LK_GAME_READ && a->kind != LK_HIDDEN_READ))   /* not LK_OUTSIDE: host reads with a stale pc */
            continue;
        if (a->via == 0)
            pc = a->pc;
        else if (a->via == 1)
            pc = a->pc - 4;
        else
            continue;
        if ((pc & UINT32_C(0xc0000000)) != UINT32_C(0x80000000))
            continue;
        if (a->via == 0 && lk_is_branch(lk_word(pc)) && lk_load_width(lk_word(pc + 4)) != 0)
            pc += 4;
        if (a->via == 1 && lk_load_width(lk_word(pc)) == 0)
            continue;   /* a C function that is no load's stub (DMA) */
        {
            int j;
            l_lk_block_wrote = 0;
            for (j = 0; j < count; ++j)
                if (l_lk_agg[j].kind == LK_WRITE && l_lk_agg[j].block == a->block && a->block != 0)
                    l_lk_block_wrote = 1;
        }
        lk_learn(pc, a->off_min, a->off_max, "read");
        lk_learn_siblings(pc, a);
    }
    lk_verify();
    lk_verify_shown();
    lk_shared_check();
    lk_expire();
    /* the file is written at most every 30 s of play here, and at session end or ROM switch
     * (RmgkLockSession): no file I/O on most frame ends, however often the set changes */
    if (l_lk_file_dirty && l_lk_saved_frame < 0)
        l_lk_saved_frame = l_lk_frame;   /* the first change starts the clock; nothing is written at once */
    else if (l_lk_file_dirty && l_lk_frame - l_lk_saved_frame >= 1800)
    {
#ifdef OSAL_PAGEFAULT
        const long long t0 = osal_ticks();
#endif
        lk_persist_save_ex(1);   /* on a worker thread: the frame does not wait for the disk */
        l_lk_saved_frame = l_lk_frame;
#ifdef OSAL_PAGEFAULT
        l_lk_write_us = osal_ticks_us(osal_ticks() - t0);
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "persist write frame=%d entries=%d frame_end_us=%lld\n", l_lk_frame, l_lk_file_count,
                    l_lk_write_us);
#endif
    }
    if (l_lk_changed)
    {
        l_lk_changed = 0;
        l_lk_learned_now = 1;
        lk_sites_build();   /* expired or guard-released rejects leave the stub table */
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
        new_dynarec_lk_repatch();
#endif
    }
}


/* The frontend: a rollback session starts (on, with its deepest rollback in frames; emulation thread,
 * between frames) or ends (any thread). On: the compiled code is patched for the learned set. Off: no
 * learning, hooks or journal; patched sites stay on their stubs (which do what the fast path does) until
 * the code cache is reset or the next session patches again. The learned set is kept for the same ROM. */
/* per frame (the "faults" line): reads that reached lk_fault (game code), of them resumed at a stub,
 * of loads rejected before, returned to open the page; whole-cache repatches; block-local patches;
 * time inside lk_fault. A line only for a frame with any. */
static long long l_lkf_reads, l_lkf_resumed, l_lkf_rejected, l_lkf_opened, l_lkf_repatch, l_lkf_local, l_lkf_ticks;
static void lk_faults_line(void)
{
    if (l_lkf_reads == 0 && l_lkf_repatch == 0 && l_lkf_steps == 0 && l_lkf_unknown == 0 && l_lk_n_dropped == 0 &&
        l_lkf_rearm == 0 && l_lkf_rejcalls == 0 && l_lk_n_unverified == 0 && l_lkf_rofast == 0)
        return;
    if (l_lk_log != NULL)
    {
        long long us = 0, step_us = 0, rearm_us = 0;
#ifdef OSAL_PAGEFAULT
        us = osal_ticks_us(l_lkf_ticks);
        step_us = osal_ticks_us(l_lkf_step_ticks);
        rearm_us = osal_ticks_us(l_lkf_rearm_ticks);
#endif
        fprintf(l_lk_log, "faults frame=%d reads=%lld resumed=%lld rejected=%lld opened=%lld repatch=%lld local=%lld us=%lld "
                          "stepped=%lld step_us=%lld unknown=%lld dropped=%lld rearm=%lld rearm_calls=%lld rearm_us=%lld "
                          "rejcalls=%lld rejfast=%lld unverified=%lld rofast=%lld\n",
                l_lk_frame, l_lkf_reads, l_lkf_resumed, l_lkf_rejected, l_lkf_opened, l_lkf_repatch, l_lkf_local, us,
                l_lkf_steps, step_us, l_lkf_unknown, l_lk_n_dropped, l_lkf_rearm, l_lkf_rearm_calls, rearm_us,
                l_lkf_rejcalls, l_lkf_rejfast, l_lk_n_unverified, l_lkf_rofast);
    }
    l_lkf_reads = l_lkf_resumed = l_lkf_rejected = l_lkf_opened = l_lkf_repatch = l_lkf_local = l_lkf_ticks = 0;
    l_lkf_steps = l_lkf_unknown = l_lk_n_dropped = l_lkf_step_ticks = 0;
    l_lkf_rearm = l_lkf_rearm_calls = l_lkf_rearm_ticks = l_lkf_rejcalls = l_lkf_rejfast = l_lk_n_unverified = l_lkf_rofast = 0;
}

EXPORT void CALL RmgkLockSession(int on, int horizon)
{
    if (!lk_on())
        return;
    if (on)
    {
        if (strncmp(l_lk_rom, ROM_SETTINGS.MD5, 32) != 0)
        {
            if (l_lk_file_dirty && l_lk_rom[0] != '\0')
                lk_persist_save();   /* the previous ROM's set, under its own name */
            l_lk_saved_frame = -1;
            l_lk_learned_count = 0;
            l_lk_rejected_count = 0;
            l_lk_dsite_count = 0;
            l_lk_file_count = 0;
            l_lk_file_dirty = 0;
            l_lk_seedkey_count = 0;
            l_lk_failed_count = 0;
            snprintf(l_lk_rom, sizeof(l_lk_rom), "%.32s", ROM_SETTINGS.MD5);
            lk_persist_load();
        }
        l_lk_horizon = horizon > 0 ? horizon : 16;
        g_fblock_lk_restore = 0;
    }
    else if (l_lk_session)
    {
        if (l_lk_log != NULL)
        {
            static const char* const shape[4] = { "sb", "sh", "sw", "sd" };
            int a, b, c;
            fprintf(l_lk_log, "session_end frame=%d learned=%d rejected=%d file=%d guard=%lld expired=%lld verify_failed=%lld walk_full=%lld\n",
                    l_lk_frame, l_lk_learned_count, l_lk_rejected_count, l_lk_file_count, l_lk_n_guard, l_lk_n_expired,
                    l_lk_n_vfail, l_lk_n_walk_full);
            int nfast = 0;
            for (a = 0; a < l_lk_dsite_count; ++a)
                nfast += l_lk_dsites[a].fast;
            fprintf(l_lk_log, "store_faults learn=%d gate=%d draw_sites=%d fast=%d c_path=%lld seen=%lld nosite=%lld mapped=%lld other=%lld full=%lld\n",
                    l_lk_store_learn, l_lk_store_gate, l_lk_dsite_count, nfast, l_lk_n_dcpath, l_lk_sf_seen, l_lk_sf_nosite,
                    l_lk_sf_mapped, l_lk_sf_other, l_lk_sf_full);
            for (a = 0; a < 4; ++a)
                for (b = 0; b < 2; ++b)
                    for (c = 0; c < 2; ++c)
                        if (l_lk_sres[a][b][c] != 0)
                            fprintf(l_lk_log, "store_resumes shape=%s fixup=%d tlb=%d n=%lld\n", shape[a], b, c, l_lk_sres[a][b][c]);
        }
        if (l_lk_file_dirty)
            lk_persist_save();
        lk_persist_reap(1);   /* no write is left running */
        g_fblock_lk_restore = 1;   /* back to the fast path at the next compile (emulation thread) */
    }
    l_lk_session = on != 0;
    l_lk_journal_head = l_lk_journal_count = 0;
    l_lk_draw_head = l_lk_draw_count = 0;
    l_lk_draw_page = -1;
    {
        int k;
        for (k = 0; k < l_lk_dsite_count; ++k)
            l_lk_dsites[k].cframe = -1;   /* frame numbers start again */
    }
    l_lk_final_frame = -1;
    l_lk_dirty_from = INT_MAX;
    l_lk_last_started = -1;
    l_lk_run_frame = -1;
    memset(l_lk_slot, 0, sizeof(l_lk_slot));
    memset(l_lk_slot_frame, 0, sizeof(l_lk_slot_frame));
    memset(l_lk_wrote, 0, sizeof(l_lk_wrote));
    l_lk_wrote_any = 0;
    memset(l_lk_ever_want, 0, sizeof(l_lk_ever_want));
    l_lk_run_hidden = 0;
    {
        int k;
        for (k = 0; k < l_lk_learned_count; ++k)
        {
            l_lk_learned[k].copy_frame = -1;   /* frame numbers start again */
            l_lk_learned[k].vframe = -1;
        }
        for (k = 0; k < l_lk_rejected_count;)
            if (l_lk_rejected[k].until != INT_MAX)
                l_lk_rejected[k] = l_lk_rejected[--l_lk_rejected_count];   /* dynamic: this session's frames */
            else
            {
                l_lk_rejected[k].cframe = -1;
                ++k;
            }
        l_lk_reject_next = INT_MAX;   /* only static verdicts are left */
    }
    l_lk_saved_frame = -1;   /* frame numbers start again */
    /* copy sources and step state are per session */
    memset(l_lk_src_page, 0, sizeof(l_lk_src_page));
    l_lk_src_any = 0;
    memset(l_lk_stepc_run, 0, sizeof(l_lk_stepc_run));
    lk_step_reset();
    l_lk_store_learn = l_lk_session && l_lk_store_gate;
    lk_sites_build();
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
    if (on)
        new_dynarec_lk_repatch();
#endif
}

/* The frontend, before RmgkLockSession(1): the store gate (LK_GATE_), the answer of the plugin's
 * RmgkSplitStoreGate, which depends only on the game's own entry in its shipped per-game ini. Off, no draw site
 * is learned or put on its stub and the fault path is unchanged. Takes effect at the next session start. */
EXPORT void CALL RmgkLockStoreGate(int on)
{
    l_lk_store_gate = on;
}

/* The plugin: the store gate (LK_GATE_) while this session learns draw sites, else 0 */
EXPORT int CALL RmgkLockStoreOn(void)
{
    return lk_on() && l_lk_store_learn ? l_lk_store_gate : 0;
}

/* The plugin (through the frontend's draw hook): the draw records not taken yet, oldest first, as pairs
 * (RDRAM offset, bytes); they are removed. LK_GATE_LAST: only those in the buffer the VI scans, the others wait.
 * Returns how many pairs, at most max. */
EXPORT int CALL RmgkLockTakeDraws(uint32_t* out, int max)
{
    int n = 0;
    if (!lk_on() || out == NULL || max <= 0)
        return 0;
    if (l_lk_store_gate == LK_GATE_LAST)
    {
        int i, kept = l_lk_draw_head;
        for (i = l_lk_draw_head; i < l_lk_draw_count; ++i)
        {
            const struct lk_draw r = l_lk_draws[i];
            if (n < max && lk_draw_scanned(&r))
            {
                out[n * 2] = r.dst;
                out[n * 2 + 1] = r.len;
                ++n;
            }
            else
                l_lk_draws[kept++] = r;
        }
        l_lk_draw_count = kept;
        for (i = 0; n > 0 && i < l_lk_dsite_count; ++i)
            if (l_lk_dsites[i].waits)
                l_lk_dsites[i].waits = l_lk_dsites[i].drops = 0;
    }
    else while (l_lk_draw_head < l_lk_draw_count && n < max)
    {
        out[n * 2] = l_lk_draws[l_lk_draw_head].dst;
        out[n * 2 + 1] = l_lk_draws[l_lk_draw_head].len;
        ++l_lk_draw_head;
        ++n;
    }
    if (l_lk_draw_head == l_lk_draw_count)
        l_lk_draw_head = l_lk_draw_count = 0;
    return n;
}

/* The frontend: the session's rollback horizon changed (frames). */
EXPORT void CALL RmgkLockHorizon(int horizon)
{
    if (lk_on() && horizon > 0)
        l_lk_horizon = horizon;
}

/* The frontend: the match goes on in a new session, whose frames start again at 0. What
 * stays gets a frame before 0, so nothing kept counts as a frame of the new session. */
EXPORT void CALL RmgkLockRestartFrames(void)
{
    const int past = l_lk_frame + 1;
    int k;
    if (!lk_on() || !l_lk_session || past <= 0)
        return;
    for (k = 0; k < l_lk_learned_count; ++k)
    {
        l_lk_learned[k].last_hit -= past;
        l_lk_learned[k].copy_frame = -1;
        l_lk_learned[k].vframe = -1;
    }
    for (k = 0; k < l_lk_rejected_count; ++k)
    {
        if (l_lk_rejected[k].until != INT_MAX)
            l_lk_rejected[k].until -= past;
        l_lk_rejected[k].cframe = -1;
    }
    if (l_lk_reject_next != INT_MAX)
        l_lk_reject_next -= past;
    for (k = 0; k < l_lk_dsite_count; ++k)
        l_lk_dsites[k].cframe = -1;
    /* the frontend has the journal's copies; draws not taken yet are still to come */
    l_lk_journal_head = l_lk_journal_count = 0;
    for (k = l_lk_draw_head; k < l_lk_draw_count; ++k)
        l_lk_draws[k].frame = -1;
    /* the values in flight go on into frame 0, no older ones are put back */
    memset(l_lk_slot_frame, 0, sizeof(l_lk_slot_frame));
    l_lk_last_started = -1;
    l_lk_final_frame = -1;
    l_lk_saved_frame = -1;
    l_lk_run_frame = -1;
    l_lk_frame = -1;
}

/* The frontend: a shown frame starts (after RmgkLockArm). */
EXPORT void CALL RmgkLockFrameBegin(int frame)
{
    if (!lk_on())
        return;
    l_lk_frame = frame;
    l_lk_run_hidden = 0;
    lk_run_frame(frame);
    if (l_lk_wrote_any)
    {
        memset(l_lk_wrote, 0, sizeof(l_lk_wrote));
        l_lk_wrote_any = 0;
    }
}

/* The plugin: for pages first .. first + count - 1, out[i] = 0 if since mark 'since' only journaled
 * draws wrote the page (their records reach the plugin; its picture there needs no page from RDRAM), else 1.
 * Returns the mark now (pass it back as 'since' later), 0 when lockstep is off. */
EXPORT uint32_t CALL RmgkLockPagePathSince(uint32_t first, uint32_t count, uint32_t since, unsigned char* out)
{
    uint32_t i;
    if (!lk_on() || out == NULL)
        return 0;
    for (i = 0; i < count; ++i)
    {
        const uint32_t p = first + i;
        out[i] = p >= TW_PAGES || !l_lk_store_learn || l_lk_dr_seq[p] <= since || l_lk_pp_seq[p] > since;
    }
    return l_lk_mark_seq;
}

/* The frontend: the watched pages the CPU wrote since the shown frame began
 * (for the plugin, RmgkGfxLockCpuWrote). Returns how many, at most max. */
EXPORT int CALL RmgkLockWrotePages(uint32_t* pages, int max)
{
    int i, n = 0;
    if (!lk_on() || pages == NULL || !l_lk_wrote_any)
        return 0;
    for (i = 0; i < TW_PAGES && n < max; ++i)
        if (l_lk_wrote[i])
            pages[n++] = (uint32_t)i;
    return n;
}

/* The frontend: a hidden frame (a rollback's re-run) starts. */
EXPORT void CALL RmgkLockRunFrame(int frame)
{
    if (!lk_on())
        return;
    l_lk_run_hidden = 1;
    lk_run_frame(frame);
    /* A page a read opened in an earlier run is watched again, if it held a copy's source:
     * the re-run's writes to it before the copy are seen (a counter check when none is open) */
    if (l_lk_src_any)
        lk_rearm_sources();
}

/* The frontend: the shown frame ended (before RmgkLockTakeStats). Writes the
 * frame's events: one line per fault, then the code of each block not dumped
 * before. Events between frames (rollback saves, loads, hidden re-runs) are
 * logged with the next frame, tagged by kind. */
EXPORT int CALL RmgkLockFrameEnd(void)
{
    int i, n = l_lk_event_count;
    if (!lk_on())
        return 0;
#ifdef OSAL_PAGEFAULT
    if (l_lk_log != NULL)
    {
        lk_frame_counters(l_lk_log);
        if (n == 0 && l_lk_events_lost == 0 && l_lk_agg_count == 0)
            fflush(l_lk_log);
    }
#endif
    if (l_lk_log != NULL && (n > 0 || l_lk_events_lost > 0 || l_lk_agg_count > 0))
    {
        static const char* kinds[] = { "read", "hidden", "write", "outside", "other", "plugin", "save" };
        fprintf(l_lk_log, "frame %d events=%d lost=%lld\n", l_lk_frame, n, l_lk_events_lost);
        for (i = 0; i < l_lk_agg_count; ++i)
        {
            const struct lk_agg* a = &l_lk_agg[i];
            fprintf(l_lk_log, "agg %s pc=0x%08x code=%08x block=0x%08x slen=%u via=%u n=%u count=%u..%u exc=%llu..%llu off=0x%06x..0x%06x\n",
                    kinds[a->kind], a->pc, lk_code_hash(a->pc), a->block, a->slen, a->via, a->n, a->count_first,
                    a->count_last, a->exc_first, a->exc_last, a->off_min, a->off_max);
        }
        for (i = 0; i < n; ++i)
        {
            const struct lk_event* e = &l_lk_events[i];
            char name[260] = "-";
#ifdef OSAL_PAGEFAULT
            if (e->module != 0)
            {
                char full[260];
                const char* slash;
                if (osal_module_name(e->module, full, sizeof(full)))
                {
                    slash = strrchr(full, OSAL_DIR_SEPARATORS[0]);
                    snprintf(name, sizeof(name), "%s", slash != NULL ? slash + 1 : full);
                }
            }
#endif
            fprintf(l_lk_log, "ev %s off=0x%06x page=%u pc=0x%08x block=0x%08x slen=%u via=%u count=%u exc=%llu rip=%s+0x%x\n",
                    kinds[e->kind], e->offset, e->offset / TW_PAGE, e->pc, e->block, e->slen, e->via, e->count,
                    e->exceptions, name, e->rip_mod);
        }
        for (i = 0; i < n; ++i)
            if (l_lk_events[i].block != 0)
                lk_dump_block(l_lk_events[i].block, l_lk_events[i].slen);
        fflush(l_lk_log);
    }
    lk_learn_frame();
    lk_journal_final(l_lk_frame - l_lk_horizon);
    /* draws nobody took that no rollback can reach any more */
    while (l_lk_draw_head < l_lk_draw_count && l_lk_draws[l_lk_draw_head].frame <= l_lk_frame - l_lk_horizon)
    {
        /* never drawn by the plugin: the page path shows the page */
        const struct lk_draw* r = &l_lk_draws[l_lk_draw_head];
        uint32_t page;
        for (page = r->dst / TW_PAGE; page <= (r->dst + r->len - 1) / TW_PAGE && page < TW_PAGES; ++page)
            l_lk_pp_seq[page] = ++l_lk_mark_seq;
        ++l_lk_draw_head;
    }
    if (l_lk_draw_head == l_lk_draw_count)
        l_lk_draw_head = l_lk_draw_count = 0;
    if (l_lk_log != NULL && (l_lk_n_draws | l_lk_n_draws_out | l_lk_n_dguard | l_lk_n_draws_lost) != 0)
    {
        fprintf(l_lk_log, "draws frame=%d added=%lld outside=%lld guard=%lld lost=%lld sites=%d pending=%d\n", l_lk_frame,
                l_lk_n_draws, l_lk_n_draws_out, l_lk_n_dguard, l_lk_n_draws_lost, l_lk_dsite_count,
                l_lk_draw_count - l_lk_draw_head);
        l_lk_n_draws = l_lk_n_draws_out = l_lk_n_dguard = l_lk_n_draws_lost = 0;
    }
    if (l_lk_log != NULL && (l_lk_n_loads | l_lk_n_copies | l_lk_n_computed | l_lk_n_unmapped) != 0)
    {
        long long hook_us = -1, hook_calls = -1;
        unsigned int tlb_skipped = 0;
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
        tlb_skipped = new_dynarec_lk_tlb_skipped();
#endif
        fprintf(l_lk_log, "hooks frame=%d loads=%lld copies=%lld computed=%lld unmapped=%lld journal=%d tlb_patched=%u hook_us=%lld hook_calls=%lld\n",
                l_lk_frame, l_lk_n_loads, l_lk_n_copies, l_lk_n_computed, l_lk_n_unmapped,
                l_lk_journal_count - l_lk_journal_head, tlb_skipped, hook_us, hook_calls);
        l_lk_n_loads = l_lk_n_copies = l_lk_n_computed = l_lk_n_unmapped = 0;
    }
    lk_faults_line();
    l_lk_event_count = 0;
    l_lk_events_lost = 0;
    l_lk_agg_count = 0;
    n = l_lk_learned_now;
    l_lk_learned_now = 0;
    return n;
}


static int l_enabled = -1;

int fblock_enabled(void)
{
    if (l_enabled < 0)
    {
#ifdef OSAL_PAGEFAULT
        const char* split = getenv("RMGK_FBSPLIT");
        const char* block = getenv("RMGK_FBLOCK");
        /* the read detector and the plugin brackets serve lockstep */
        l_enabled = split != NULL && split[0] == '1' && block != NULL && block[0] == '1';
#else
        l_enabled = 0;
#endif
    }
    return l_enabled;
}

/* ---- read detector ---------------------------------------------------- */

/* The watched pages (RDRAM pages of the main colour buffers the frontend names) stay inaccessible across
 * frames. A page that faults is opened, counted and armed again at the next shown frame, or when the host
 * call that opened it ends. The plugin reads armed pages from a shadow copy taken when they were armed
 * (RmgkLockView), so it never faults. */

#ifdef OSAL_PAGEFAULT
static volatile long l_host_depth = 0;
static uintptr_t l_emu_tid = 0;
static int l_installed = 0;                /* tw_fault_any is installed */
static unsigned char l_want[TW_PAGES];     /* watched */
static unsigned char l_armed[TW_PAGES];    /* watched and inaccessible now */
/* pages excluded from the detector (none: games also write their frame buffers
 * with the CPU, so a write is no reason to exclude a page) */
static unsigned char l_excluded[TW_PAGES];
static uint8_t* l_shadow = NULL;
static uint16_t l_open[TW_PAGES];          /* opened by game code or another thread */
static int l_open_count = 0;
static uint16_t l_host_open[TW_PAGES];     /* opened by host code in the current call */
static int l_host_open_count = 0;
static uint16_t l_list[TW_PAGES];
static int l_armed_now = 0;
/* A page's l_armed, its protection and the lists of open pages change together under this lock: another thread,
 * e.g. a script's, may read RDRAM at any time (tw_fault_any). It exists while l_installed is set. */
/* 1 from RmgkLockArm (a shown frame starts) to RmgkLockTakeStats (it ended):
 * only game reads in that window count; a fault outside it (code between
 * frames) just opens the page until the next shown frame */
static int l_counting = 0;
static long long l_outside_faults = 0;
static long long l_game_reads = 0, l_game_writes = 0, l_host_faults = 0, l_other_faults = 0;
static long long l_hidden_reads = 0, l_protect_calls = 0;
static long long l_first_read = -1;
static long long l_lk_pages_changed = 0, l_lk_plugin_faults = 0;
static int l_lk_plugin_depth = 0;    /* inside a graphics plugin call (else host = save/load) */
static int l_want_count = 0;   /* pages set in l_want (no per-frame scan of the 2 KB array) */
static int l_arm_last_count = -1;   /* buffer ranges at the last arm (RmgkLockArm); -1 none */
static int lk_armed_pages(void)
{
    return l_want_count;
}
static uint32_t l_read_pages[64];
static int l_read_page_count = 0;

enum { TW_HOST_BULK = 8 };

static void tw_lock(void)
{
    if (l_installed)
        osal_fault_lock();
}

static void tw_unlock(void)
{
    if (l_installed)
        osal_fault_unlock();
}

static int tw_protect(uint32_t page, uint32_t count, int protect)
{
    uint8_t* ram = (uint8_t*)g_dev.rdram.dram;
    const int done = osal_page_protect(ram + (size_t)page * TW_PAGE, (size_t)count * TW_PAGE, protect);
    ++l_protect_calls;
    l_lk_pages_changed += count;
    /* not for a fault on another thread: the lock is for the emulation thread only */
    if (protect == OSAL_PAGE_READWRITE && osal_thread_id() == l_emu_tid)
        mem_base_rdram_relock(g_mem_base, page, count);
    return done;
}

/* lockstep log: the trigger's own cost over the frame (shown frame start to
 * shown frame start), so an idle frame's protection changes and faults show */
static void lk_frame_counters(FILE* f)
{
    fprintf(f, "cost frame=%d protect_calls=%lld pages_changed=%lld faults read=%lld write=%lld hidden=%lld outside=%lld "
               "plugin=%lld save=%lld other_thread=%lld armed_pages=%d\n",
            l_lk_frame, l_protect_calls, l_lk_pages_changed, l_game_reads, l_game_writes, l_hidden_reads, l_outside_faults,
            l_lk_plugin_faults, l_host_faults - l_lk_plugin_faults, l_other_faults, lk_armed_pages());
    l_lk_pages_changed = 0;
    l_lk_plugin_faults = 0;
}

static int tw_page_order(const void* a, const void* b)
{
    return (int)*(const uint16_t*)a - (int)*(const uint16_t*)b;
}

/* Arms the listed pages that are watched and open: shadow copy, then one
 * protection change per stretch of consecutive pages. */
/* Invariant: an armed page equals its copy (saves, loads and lockstep's reads go through the copy). It
 * holds because only the emulation thread writes RDRAM in split mode and every write to an armed page
 * faults first; a new RDRAM writer on another thread would break it. */
static void tw_arm_pages(uint16_t* pages, int count)
{
    const uint8_t* ram = (const uint8_t*)g_dev.rdram.dram;
    int i = 0;
    if (count <= 0 || l_shadow == NULL)
        return;
    qsort(pages, (size_t)count, sizeof(pages[0]), tw_page_order);
    while (i < count)
    {
        const uint32_t first = pages[i];
        uint32_t end;
        if (!l_want[first] || l_armed[first])
        {
            ++i;
            continue;
        }
        end = first + 1;
        ++i;
        for (;;)
        {
            while (i < count && pages[i] < end)
                ++i;    /* listed twice */
            if (i < count && pages[i] == end && end < TW_PAGES && l_want[end] && !l_armed[end])
            {
                ++end;
                ++i;
            }
            else
            {
                break;
            }
        }
        memcpy(l_shadow + (size_t)first * TW_PAGE, ram + (size_t)first * TW_PAGE, (size_t)(end - first) * TW_PAGE);
        memset(l_armed + first, 1, end - first);
        if (!tw_protect(first, end - first, OSAL_PAGE_NONE))
        {
            /* not watched in this frame, tried again at the next arm */
            uint32_t page;
            memset(l_armed + first, 0, end - first);
            tw_protect(first, end - first, OSAL_PAGE_READWRITE);
            for (page = first; page < end && l_open_count < TW_PAGES; ++page)
                l_open[l_open_count++] = (uint16_t)page;
        }
    }
}

/* Opens every armed page (one change per stretch) and lists them. */
static void tw_open_all(uint16_t* list, int* count)
{
    uint32_t i = 0;
    while (i < TW_PAGES)
    {
        uint32_t j = i;
        if (!l_armed[i])
        {
            ++i;
            continue;
        }
        while (j < TW_PAGES && l_armed[j])
        {
            if (list != NULL && *count < TW_PAGES)
                list[(*count)++] = (uint16_t)j;
            ++j;
        }
        memset(l_armed + i, 0, j - i);
        tw_protect(i, j - i, OSAL_PAGE_READWRITE);
        i = j;
    }
}

static int64_t l_lk_step_page = -1;   /* the page of the read being stepped over, -1 none */
const uint8_t* fblock_save_view(uint32_t page)
{
    if (!lk_on() || l_shadow == NULL || page >= TW_PAGES || !l_armed[page])
        return NULL;
    return l_shadow + (size_t)page * TW_PAGE;
}

int fblock_save_rdram(unsigned char* dst, const unsigned char* rdram, size_t bytes)
{
    size_t at;
    if (!lk_on() || l_shadow == NULL)
        return 0;
    for (at = 0; at < bytes; at += TW_PAGE)
    {
        const uint8_t* view = fblock_save_view((uint32_t)(at / TW_PAGE));
        const size_t n = bytes - at < TW_PAGE ? bytes - at : TW_PAGE;
        memcpy(dst + at, view != NULL ? view : rdram + at, n);
    }
    return 1;
}

/* host is inside the recompiler's generated code (not host C code such as memcpy, DMA, HLE) */
static int lk_in_code(uintptr_t host)
{
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
    return new_dynarec_lk_in_code(host);
#else
    (void)host;
    return 0;
#endif
}

#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
static long long l_lk_fault_resumes = 0;
/* Learning at the fault: a game read of an armed page by an inline load of compiled code. The load is
 * classified with the static scan and the rules known so far (lk_verify applies the frame-end ones).
 * Learned: its sites and its siblings' are patched and the load resumes at its own stub (an address xor
 * between the jcc and the load is undone here). The page stays armed. Returns 1 if it resumes at its stub. */
static int lk_fault_body(void* ctx, uint32_t offset, int kind);
static int lk_fault(void* ctx, uint32_t offset, int kind)
{
    const long long t0 = osal_ticks();
    int r;
    ++l_lkf_reads;
    r = lk_fault_body(ctx, offset, kind);
    if (r)
        ++l_lkf_resumed;
    else
        ++l_lkf_opened;
    l_lkf_ticks += osal_ticks() - t0;
    return r;
}

static int lk_fault_body(void* ctx, uint32_t offset, int kind)
{
    struct new_dynarec_lk_fault f;
    uint32_t code;
    int k, known = 0, j;
    const long long t0 = osal_ticks();
    if (!l_lk_session || !new_dynarec_lk_fault_site(osal_context_ip(ctx), &f))
        return 0;
    if ((f.pc & UINT32_C(0xc0000000)) != UINT32_C(0x80000000))
        return 0;
    code = lk_code_hash(f.pc);
    if (code == 0)
        return 0;
    j = lk_is_rejected(f.pc, code);
    if (j == 2)
    {
        l_lk_fault_fast = 1;   /* not stepped either */
        return 0;   /* a shared copy routine: stays on the fast path, the page opens normally */
    }
    if (j == 1)
    {
        known = 2;   /* rejected before (or loaded as rejected): only moved onto its stub */
        ++l_lkf_rejected;
    }
    for (k = 0; k < l_lk_learned_count; ++k)
        if (l_lk_learned[k].pc == f.pc && l_lk_learned[k].code == code)
            known = 1;
    if (!known)
    {
        int learned;
        l_lk_block_wrote = 0;
        for (j = 0; j < l_lk_agg_count; ++j)
            if (l_lk_agg[j].kind == LK_WRITE && l_lk_agg[j].block == f.start)
                l_lk_block_wrote = 1;
        l_lk_fault_tag = 1;
        l_lk_fault_group = f.pc;
        l_lk_fault_block = f.start;
        l_lk_fault_off = offset;
        l_lk_fault_seq = ++l_lk_seq;
        learned = lk_learn(f.pc, offset, offset, "fault");
        if (learned)
            lk_learn_siblings_in(f.pc, f.start, f.slen, offset, offset);
        l_lk_fault_tag = 0;
        if (!learned && lk_is_rejected(f.pc, code) != 1)
            return 0;
        if (!learned)
            known = 2;   /* rejected just now */
    }
    if (known == 0)
    {
        /* a new learn (with siblings): every compiled copy of its code goes on its stubs */
        new_dynarec_lk_repatch();
        ++l_lkf_repatch;
        l_lk_changed = 0;
    }
    else
    {
        /* known or rejected: only this block, no walk of the code cache. Afterwards the
         * load is on its stub and this block faults no more. */
        new_dynarec_lk_patch_at(osal_context_ip(ctx));
        ++l_lkf_local;
    }
    if (!new_dynarec_lk_jcc_patched(f.jcc))
        return 0;
    lk_note(ctx, offset, kind);
    if (f.xreg >= 0 && f.xreg < 16)
    {
        uint64_t* r = osal_context_reg(ctx, f.xreg);
        *r = (uint32_t)((uint32_t)*r ^ f.xmask);
    }
    osal_context_set_ip(ctx, f.stub);
    ++l_lk_fault_resumes;
    if (l_lk_log != NULL && known == 0)   /* a learn: one line; the others count on the frame's faults line */
    {
        fprintf(l_lk_log, "fault resume pc=0x%08x frame=%d run=%d off=0x%06x known=%d us=%lld\n", f.pc, l_lk_frame,
                l_lk_run_frame, offset, known, osal_ticks_us(osal_ticks() - t0));
    }
    return 1;
}

/* A fault inside a C memory function on the emulation thread. If a store's stub called it (its pc,
 * hot pcaddr - 4, holds SB/SH/SW/SD and the address it is storing to, hot address, lies in the faulting page),
 * that store is learned as a draw site; its compiled copies go on their stubs at the frame end (no code is
 * patched while a stub's call runs). The access itself goes on through the C path. */
static void lk_store_cpath(uint32_t page)
{
    const struct new_dynarec_hot_state* hot = &g_dev.r4300.new_dynarec_hot_state;
    const uint32_t pc = (uint32_t)(hot->pcaddr & ~1) - 4, a = (uint32_t)hot->address;
    uint32_t code;
    int width, k;
    if ((pc & UINT32_C(0xc0000000)) != UINT32_C(0x80000000) || (a & UINT32_C(0xc0000000)) != UINT32_C(0x80000000) ||
        (a & UINT32_C(0x1fffffff)) / TW_PAGE != page)
        return;
    width = lk_store_width(lk_word(pc));
    code = lk_code_hash(pc);
    if (width == 0 || code == 0 || l_lk_dsite_count >= LK_MAX_DSITES)
        return;
    for (k = 0; k < l_lk_dsite_count; ++k)
        if (l_lk_dsites[k].pc == pc && l_lk_dsites[k].code == code)
            return;   /* known (on its stub, or put back on its fast path) */
    (void)lk_dsite_add(pc, code, width);
    ++l_lk_n_dcpath;
    l_lk_changed = 1;
    if (l_lk_log != NULL)
        fprintf(l_lk_log, "draw learn pc=0x%08x code=%08x width=%d c_path=1 frame=%d run=%d page=0x%x\n", pc, code, width,
                l_lk_frame, l_lk_run_frame, page);
}

/* Learning a draw site at the fault: a write of an armed page by an inline store of compiled code at a
 * KSEG0/KSEG1 pc. The site (and every compiled copy of it) goes on its stub and the store resumes there (an
 * address xor between the jcc and the store is undone after the patch is checked); the stub's C function
 * writes RDRAM as the fast path would, which opens the page. Returns 1 if it resumes. */
static int lk_store_fault(void* ctx, uint32_t offset)
{
    struct new_dynarec_lk_fault f;
    uint32_t code, w;
    int k, d = -1, width, op;
    (void)offset;
    ++l_lk_sf_seen;
    if (!l_lk_session || !new_dynarec_lk_fault_store_site(osal_context_ip(ctx), &f))
    {
        ++l_lk_sf_nosite;
        return 0;
    }
    if ((f.pc & UINT32_C(0xc0000000)) != UINT32_C(0x80000000))
    {
        ++l_lk_sf_mapped;
        return 0;
    }
    code = lk_code_hash(f.pc);
    w = lk_word(f.pc);
    width = lk_store_width(w);
    if (code == 0 || width == 0)
    {
        ++l_lk_sf_other;
        return 0;
    }
    for (k = 0; k < l_lk_dsite_count; ++k)
        if (l_lk_dsites[k].pc == f.pc && l_lk_dsites[k].code == code)
            d = k;
    if (d >= 0 && l_lk_dsites[d].fast)
        return 0;   /* put back on its fast path: the page opens normally */
    if (d < 0)
    {
        if (l_lk_dsite_count >= LK_MAX_DSITES)
        {
            ++l_lk_sf_full;
            return 0;
        }
        d = lk_dsite_add(f.pc, code, width);
        if (l_lk_log != NULL)
            fprintf(l_lk_log, "draw learn pc=0x%08x code=%08x width=%d tlb=%d xreg=%d frame=%d run=%d off=0x%06x\n", f.pc,
                    code, width, (int)f.tlb, (int)f.xreg, l_lk_frame, l_lk_run_frame, offset);
        if (l_lk_store_gate)
        {
            /* The block's other store sites at once (a site that always stores after this one on the
             * same page would never fault: the page is open by then) */
            unsigned int pcs[64];
            const int np = new_dynarec_lk_block_store_pcs(osal_context_ip(ctx), pcs, 64);
            int j, m;
            for (j = 0; j < np; ++j)
            {
                const uint32_t c2 = lk_code_hash(pcs[j]);
                const int w2 = lk_store_width(lk_word(pcs[j]));
                if ((pcs[j] & UINT32_C(0xc0000000)) != UINT32_C(0x80000000) || c2 == 0 || w2 == 0)
                    continue;
                for (m = 0; m < l_lk_dsite_count; ++m)
                    if (l_lk_dsites[m].pc == pcs[j] && l_lk_dsites[m].code == c2)
                        break;
                if (m == l_lk_dsite_count && l_lk_dsite_count < LK_MAX_DSITES)
                    (void)lk_dsite_add(pcs[j], c2, w2);
            }
        }
        lk_sites_build();
        /* every compiled copy of their code goes on its stub */
        new_dynarec_lk_repatch();
    }
    else
        new_dynarec_lk_patch_at(osal_context_ip(ctx));   /* a known site in a block not patched yet */
    if (!new_dynarec_lk_jcc_patched(f.jcc))
        return 0;
    if (f.xreg >= 0 && f.xreg < 16)
    {
        uint64_t* r = osal_context_reg(ctx, f.xreg);
        *r = (uint32_t)((uint32_t)*r ^ f.xmask);
    }
    osal_context_set_ip(ctx, f.stub);
    op = width == 1 ? 0 : width == 2 ? 1 : width == 4 ? 2 : 3;
    ++l_lk_sres[op][f.xreg >= 0 ? 1 : 0][f.tlb ? 1 : 0];
    return 1;
}
#endif

/* the page is opened until the next shown frame's arm */
static void tw_open_page(uint32_t page)
{
    l_armed[page] = 0;
    tw_protect(page, 1, OSAL_PAGE_READWRITE);
    if (l_open_count < TW_PAGES)
        l_open[l_open_count++] = (uint16_t)page;
}

/* The emulation thread's access to an armed page, at an RDRAM offset */
static void tw_fault(void* ctx, uint32_t offset, uint32_t page, int write)
{
    if (l_host_depth > 0)
    {
        /* host code (a state load or save, the plugin): the page is open for the
         * rest of the call; past a few pages, all of them at once */
        ++l_host_faults;
        if (l_lk_plugin_depth > 0)
            ++l_lk_plugin_faults;
        lk_note(ctx, offset, l_lk_plugin_depth > 0 ? LK_HOST_PLUGIN : LK_HOST_SAVE);
        /* Not a journaled writer. A plugin read in a shown frame writes nothing and its pages are
         * armed again when the call returns (fblock_host_leave), before any game code runs: no mark */
        const int mark = write || l_lk_plugin_depth == 0 || !l_counting;
        if (mark)
            l_lk_pp_seq[page] = ++l_lk_mark_seq;
        if (l_host_open_count >= TW_HOST_BULK)
        {
            uint32_t p;
            for (p = 0; p < TW_PAGES; ++p)
                if (l_armed[p] && mark)
                    l_lk_pp_seq[p] = l_lk_mark_seq;
            tw_open_all(l_host_open, &l_host_open_count);
        }
        else
        {
            l_armed[page] = 0;
            tw_protect(page, 1, OSAL_PAGE_READWRITE);
            l_host_open[l_host_open_count++] = (uint16_t)page;
        }
        return;
    }
    l_lk_fault_fast = 0;
    if (!write)
        lk_note_read(page);
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
    /* the gate first; off, nothing below is looked up and the page opens normally */
    if (write && l_lk_store_learn &&
        lk_in_code(osal_context_ip(ctx)) && lk_store_fault(ctx, offset))
        return;   /* the page stays armed: the stub's write opens it */
    if (!write &&
        lk_fault(ctx, offset,
                 !l_counting ? LK_OUTSIDE : (main_rollback_hidden_frame_active() ? LK_HIDDEN_READ : LK_GAME_READ)))
        return;   /* the page stays armed */
#endif
    if (!write && lk_on() && l_lk_session)
    {
        /* A read no stub can take (a constant-address load, a shared copy routine): step over this one instruction
         * with the page read-only instead of opening it for the rest of the frame, where it would hide later CPU
         * writes. Only for reads by generated code on a page that held a copy's source this session, not for
         * loads the shared-routine guard put back, at most LK_STEP_PAGE_MAX per page and LK_STEP_MAX per run.
         * Otherwise the page opens and copies from it are not journaled in this run. */
        if (l_lk_stepc_run[page] != l_lk_run_id)
        {
            l_lk_stepc_run[page] = l_lk_run_id;
            l_lk_stepc[page] = 0;
        }
        if (l_lk_fault_fast && l_lk_step_page < 0 && lk_in_code(osal_context_ip(ctx)) &&
            (l_lk_ro_run[page] == l_lk_run_id || l_lk_ro_count < TW_PAGES))
        {
            /* A load rejected and put back on the fast path reads at full speed from
             * here on, but the page stays write-protected: the game's later writes to it are still seen,
             * so copies from it keep their verdicts (opening it made them unknown for the run) */
            tw_protect(page, 1, OSAL_PAGE_READ);
            if (l_lk_ro_run[page] != l_lk_run_id)
            {
                l_lk_ro_run[page] = l_lk_run_id;   /* listed once per run */
                l_lk_ro[l_lk_ro_count++] = (uint16_t)page;
            }
            ++l_lkf_rofast;
            goto counted;
        }
        if (l_lk_step_page < 0 && l_lk_src_page[page] && !l_lk_fault_fast &&
            lk_in_code(osal_context_ip(ctx)) && l_lk_step_n < LK_STEP_MAX &&
            l_lk_stepc[page] < LK_STEP_PAGE_MAX)
        {
            l_lk_step_t0 = osal_ticks();
            ++l_lk_step_n;
            ++l_lk_stepc[page];
            ++l_lkf_steps;
            l_lk_step_page = page;
            tw_protect(page, 1, OSAL_PAGE_READ);
            osal_context_step(ctx, 1);
            goto counted;
        }
        if (l_lk_pu_run[page] != l_lk_run_id)
            ++l_lkf_unknown;
        l_lk_pu_run[page] = l_lk_run_id;
    }
    /* The page opens. Opened by a journaled draw's own write (its stub's C function, right after
     * the hook journaled it), later stores there are not seen; opened by anything else, the page path shows
     * it. A C memory function's fault with the store gate on: the stub's store (hot pcaddr) is learned too. */
    if (l_lk_store_learn && (int)page == l_lk_draw_page &&
        !lk_in_code(osal_context_ip(ctx)))
        l_lk_draw_page = -1;
    else
    {
        l_lk_pp_seq[page] = ++l_lk_mark_seq;
#if defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
        if (l_lk_store_gate && l_lk_store_learn &&
            !lk_in_code(osal_context_ip(ctx)))
            lk_store_cpath(page);
#endif
    }
    tw_open_page(page);
counted:
    if (!l_counting)
    {
        ++l_outside_faults;
        if (write)
        {
            lk_page_wrote(page);
            l_lk_wrote[page] = 1;
            l_lk_wrote_any = 1;
        }
        lk_note(ctx, offset, LK_OUTSIDE);
    }
    else if (write)
    {
        ++l_game_writes;
        lk_page_wrote(page);
        l_lk_wrote[page] = 1;
        l_lk_wrote_any = 1;
        lk_note(ctx, offset, LK_WRITE);
    }
    else if (main_rollback_hidden_frame_active())
    {
        /* a frame a rollback runs again: its first run already decided */
        ++l_hidden_reads;
        lk_note(ctx, offset, LK_HIDDEN_READ);
    }
    else
    {
        lk_note(ctx, offset, LK_GAME_READ);
        if (l_game_reads == 0)
            l_first_read = (long long)offset;
        ++l_game_reads;
        if (l_read_page_count < (int)(sizeof(l_read_pages) / sizeof(l_read_pages[0])))
            l_read_pages[l_read_page_count++] = page;
    }
}

/* Any thread's fault, or the end of the read stepped over. 0: not the detector's. */
static int tw_fault_any(struct osal_fault* fault)
{
    const int emulation = osal_thread_id() == l_emu_tid;
    uintptr_t base;
    uint32_t page;
    int result = 1;
    if (fault->step)
    {
        /* The read stepped over is done; the page is inaccessible again unless a write
         * opened it meanwhile (a read-modify-write faults as a write on the read-only page) */
        const uint32_t p = (uint32_t)l_lk_step_page;
        if (!emulation || l_lk_step_page < 0)
            return 0;
        l_lk_step_page = -1;
        osal_context_step(fault->context, 0);
        osal_fault_lock();
        if (l_armed[p])
            tw_protect(p, 1, OSAL_PAGE_NONE);
        osal_fault_unlock();
        l_lkf_step_ticks += osal_ticks() - l_lk_step_t0;
        return 1;
    }
    base = (uintptr_t)g_dev.rdram.dram;
    if (base == 0 || fault->address < base || fault->address >= base + RDRAM_MAX_SIZE)
        return 0;
    page = (uint32_t)((fault->address - base) / TW_PAGE);
    osal_fault_lock();
    if (!l_armed[page])
        /* two threads wanted the page at the same moment and the other one was first: the access is tried again */
        result = osal_page_is_open((void*)fault->address);
    else if (emulation)
        tw_fault(fault->context, (uint32_t)(fault->address - base), page, fault->write);
    else
    {
        /* another thread, e.g. a script's. No events: the log belongs to the emulation thread */
        ++l_other_faults;
        l_lk_pp_seq[page] = ++l_lk_mark_seq;
        tw_open_page(page);
    }
    osal_fault_unlock();
    return result;
}
#endif

#ifdef OSAL_PAGEFAULT
/* The read-only pages of fast rejected loads are inaccessible again. A page a write
 * opened meanwhile is no longer armed and is listed for the next arm as usual. */
static void lk_ro_close(void)
{
    int i = 0;
    for (i = 0; i < l_lk_ro_count; ++i)
        l_lk_ro_run[l_lk_ro[i]] = 0;   /* listed again if it faults again in this run */
    i = 0;
    if (l_lk_ro_count > 1)
        qsort(l_lk_ro, (size_t)l_lk_ro_count, sizeof(l_lk_ro[0]), tw_page_order);
    while (i < l_lk_ro_count)
    {
        /* one change per stretch of consecutive pages */
        const uint32_t first = l_lk_ro[i];
        uint32_t end = first + 1;
        ++i;
        if (!l_armed[first])
            continue;
        while (i < l_lk_ro_count && l_lk_ro[i] == end && l_armed[end])
        {
            ++end;
            ++i;
        }
        tw_protect(first, end - first, OSAL_PAGE_NONE);
    }
    l_lk_ro_count = 0;
}
#endif

/* No step pending (run start, session start and end, disarm, rollback load) */
static void lk_step_reset(void)
{
#ifdef OSAL_PAGEFAULT
    tw_lock();
    if (l_lk_step_page >= 0)
    {
        const uint32_t p = (uint32_t)l_lk_step_page;
        l_lk_step_page = -1;
        if (l_armed[p])
            tw_protect(p, 1, OSAL_PAGE_NONE);
    }
    lk_ro_close();
    tw_unlock();
#endif
    l_lk_step_n = 0;
}

/* At a re-run's start, the open pages that held a copy's source this session are armed again */
static void lk_rearm_sources(void)
{
#ifdef OSAL_PAGEFAULT
    long long t0, calls;
    int i, n = 0, keep = 0;
    if (l_open_count <= 0 || !l_armed_now)
        return;
    tw_lock();
    t0 = osal_ticks();
    calls = l_protect_calls;
    for (i = 0; i < l_open_count && i < TW_PAGES; ++i)
    {
        const uint16_t p = l_open[i];
        if (l_lk_src_page[p] && l_want[p] && !l_armed[p])
            l_list[n++] = p;
        else
            l_open[keep++] = p;   /* armed at the next shown frame's arm */
    }
    l_open_count = keep;
    if (n > 0)
    {
        tw_arm_pages(l_list, n);
        l_lkf_rearm += n;
        l_lkf_rearm_calls += l_protect_calls - calls;
    }
    l_lkf_rearm_ticks += osal_ticks() - t0;
    tw_unlock();
#endif
}


static void lk_plugin_enter(void)
{
#ifdef OSAL_PAGEFAULT
    ++l_lk_plugin_depth;
#endif
}

static void lk_plugin_leave(void)
{
#ifdef OSAL_PAGEFAULT
    --l_lk_plugin_depth;
#endif
}

void fblock_host_enter(void)
{
#ifdef OSAL_PAGEFAULT
    ++l_host_depth;
#endif
}

void fblock_host_leave(void)
{
#ifdef OSAL_PAGEFAULT
    if (--l_host_depth != 0)
        return;
    if (l_lk_step_page >= 0)
        lk_step_reset();   /* a save or rollback load leaves no step pending */
    /* the pages the host opened are armed again: now if inside a shown frame (a later game read must fault);
     * between frames (rollback saves, loads and re-runs) at the next shown frame's arm, so a rollback's many
     * saves and loads do not copy and protect the same pages again and again. */
    if (l_host_open_count > 0)
    {
        tw_lock();
        if (l_counting)
        {
            tw_arm_pages(l_host_open, l_host_open_count);
        }
        else
        {
            int i;
            for (i = 0; i < l_host_open_count && l_open_count < TW_PAGES; ++i)
                l_open[l_open_count++] = l_host_open[i];
        }
        l_host_open_count = 0;
        tw_unlock();
    }
#endif
}

EXPORT int CALL RmgkLockAvailable(void)
{
#if defined(OSAL_PAGEFAULT) && defined(NEW_DYNAREC) && NEW_DYNAREC == NEW_DYNAREC_X64 && !defined(RECOMP_DBG)
    return 1;
#else
    return 0;
#endif
}

EXPORT int CALL RmgkLockArm(const uint32_t* ranges, int count)
{
#ifdef OSAL_PAGEFAULT
    static unsigned char next[TW_PAGES];
    int i, n = 0;
    if (!fblock_enabled() || g_dev.rdram.dram == NULL)
        return 0;
    if (!l_installed && !osal_fault_lock_init())
        return 0;
    if (!osal_fault_install(tw_fault_any))
    {
        if (!l_installed)
            osal_fault_lock_free();
        return 0;
    }
    l_installed = 1;
    if (l_shadow == NULL)
        l_shadow = (uint8_t*)malloc(RDRAM_MAX_SIZE);
    if (l_shadow == NULL)
        return 0;
    tw_lock();
    l_emu_tid = osal_thread_id();
    lk_ro_close();
    /* the listed buffers' byte ranges: draws are journaled inside them only */
    l_lk_buf_count = 0;
    for (i = 0; i < count && i < 16; ++i)
    {
        l_lk_buf[i][0] = ranges[2 * i];
        l_lk_buf[i][1] = ranges[2 * i + 1];
        l_lk_buf_count = i + 1;
    }
    l_lk_draw_page = -1;
    /* the same buffers as at the last arm (most frames): only the pages opened since are
     * armed again. The page arrays are cold in the cache by now; scanning them costs
     * microseconds a frame. */
    {
        static uint32_t last[2 * 16];
        int last_count = l_arm_last_count;
        if (count == last_count && count <= 16 && memcmp(ranges, last, (size_t)count * 2 * sizeof(uint32_t)) == 0)
        {
            for (i = 0; i < l_open_count; ++i)
                l_list[n++] = l_open[i];
            l_open_count = 0;
            tw_arm_pages(l_list, n);
            l_counting = 1;
            l_armed_now = l_want_count > 0;
            tw_unlock();
            return l_want_count;
        }
        l_arm_last_count = count <= 16 ? count : -1;
        if (count <= 16)
            memcpy(last, ranges, (size_t)count * 2 * sizeof(uint32_t));
    }
    memset(next, 0, sizeof(next));
    for (i = 0; i < count; ++i)
    {
        /* whole pages inside the range only: an edge page can hold other data */
        const uint32_t first = (ranges[2 * i] + TW_PAGE - 1) / TW_PAGE;
        uint32_t end = ranges[2 * i + 1] / TW_PAGE;
        uint32_t page;
        if (end > TW_PAGES)
            end = TW_PAGES;
        for (page = first; page < end; ++page)
            next[page] = !l_excluded[page];
    }
    if (memcmp(next, l_want, sizeof(next)) != 0)
    {
        /* the buffers changed: pages no longer watched open, new ones armed */
        uint32_t p = 0;
        while (p < TW_PAGES)
        {
            uint32_t q = p;
            if (!(l_armed[p] && !next[p]))
            {
                ++p;
                continue;
            }
            while (q < TW_PAGES && l_armed[q] && !next[q])
                ++q;
            memset(l_armed + p, 0, q - p);
            tw_protect(p, q - p, OSAL_PAGE_READWRITE);
            p = q;
        }
        memcpy(l_want, next, sizeof(next));
        l_want_count = 0;
        for (p = 0; p < TW_PAGES; ++p)
        {
            l_lk_ever_want[p] |= l_want[p];
            l_want_count += l_want[p];
            if (l_want[p] && !l_armed[p])
                l_list[n++] = (uint16_t)p;
        }
        l_open_count = 0;
    }
    else
    {
        /* only the pages that faulted since */
        for (i = 0; i < l_open_count; ++i)
            l_list[n++] = l_open[i];
        l_open_count = 0;
    }
    tw_arm_pages(l_list, n);
    l_counting = 1;
    l_armed_now = l_want_count > 0;
    tw_unlock();
    return l_want_count;
#else
    (void)ranges;
    (void)count;
    return 0;
#endif
}

EXPORT void CALL RmgkLockDisarm(void)
{
#ifdef OSAL_PAGEFAULT
    lk_step_reset();
    if (!l_armed_now)
        return;
    tw_lock();
    tw_open_all(NULL, NULL);
    memset(l_want, 0, sizeof(l_want));
    l_want_count = 0;
    l_lk_buf_count = 0;
    l_arm_last_count = -1;
    l_armed_now = 0;
    l_open_count = 0;
    l_host_open_count = 0;
    tw_unlock();
#endif
}

/* For the graphics plugin: armed[page] is 1 while a page is inaccessible, and
 * then its bytes are at shadow + its RDRAM offset. */
EXPORT int CALL RmgkLockView(const unsigned char** armed, const unsigned char** shadow)
{
#ifdef OSAL_PAGEFAULT
    /* the game's copies are found in the recompiler's code only; the compressed memory
     * base (init_mem_base) need not start on a page */
    if (g_dev.r4300.emumode != EMUMODE_DYNAREC || ((uintptr_t)g_dev.rdram.dram & (TW_PAGE - 1)) != 0)
        return 0;
    if (l_shadow == NULL)
        l_shadow = (uint8_t*)malloc(RDRAM_MAX_SIZE);
    if (armed != NULL)
        *armed = l_armed;
    if (shadow != NULL)
        *shadow = l_shadow;
    return l_shadow != NULL ? TW_PAGES : 0;
#else
    (void)armed;
    (void)shadow;
    return 0;
#endif
}

/* Graphics plugin, split mode (picture only): out[i] = 1 (out may be NULL) for the RDRAM pages first ..
 * first + count - 1 that anything wrote (CPU, DMA, RSP, state loads) after the stamp since. Returns the stamp
 * for now; 0 = unknown (writes not tracked, or no delta saves reset the tracking each frame). Reads the write
 * tracking without resetting it: saved states and delta saves are unchanged. */
EXPORT unsigned int CALL RmgkPagesWrittenSince(unsigned int first, unsigned int count, unsigned int since, unsigned char* out)
{
    if (!rollback_delta_active())
        return 0;
    return mem_base_pages_written_since(g_mem_base, first, count, since, out);
}

/* Graphics plugin, split mode (picture only): the stamp for "the chip drew pages
 * first .. first + count - 1 now", as RmgkPagesWrittenSince returns, but a CPU
 * write to those pages later in the same frame then reads as written since it
 * (mem_base_pages_mark). Delta saves get the same pages as without it. */
EXPORT unsigned int CALL RmgkPagesMark(unsigned int first, unsigned int count)
{
    if (!rollback_delta_active())
        return 0;
    return mem_base_pages_mark(g_mem_base, first, count);
}

/* Graphics plugin, split mode (picture only): RmgkPagesWrittenSince and RmgkPagesMark
 * in one OS query. out[i] is 1 for the pages of first .. first + count - 1 written after
 * since, and a write after this call reads as newer than the stamp returned, also within
 * the frame (the plugin's per-list check of its buffers' pages). 0 = unknown. */
EXPORT unsigned int CALL RmgkPagesCheck(unsigned int first, unsigned int count, unsigned int since, unsigned char* out)
{
    if (!rollback_delta_active())
        return 0;
    return mem_base_pages_check(g_mem_base, first, count, since, out);
}

/* Graphics plugin (picture only): the RDRAM ranges PI, SP and SI DMA and the HLE
 * RSP wrote after sequence since (fb.h rmgk_dma_read). Never saved or hashed. */
EXPORT unsigned int CALL RmgkDmaWrites(unsigned int since, struct rmgk_dma_range* out, unsigned int max, unsigned int* now)
{
    uint32_t n = 0;
    const uint32_t r = rmgk_dma_read(since, out, max, &n);
    *now = n;
    return r;
}

/* Graphics plugin (picture only): the pages whose DMA writes it wants noted (fb.h rmgk_dma_watch);
 * the array stays the plugin's and may change at any time. */
EXPORT void CALL RmgkDmaWatch(const unsigned char* pages, unsigned int count)
{
    rmgk_dma_watch(pages, count);
}

/* RSP plugin (HLE, picture only): whether its writes are wanted at all (0: none, nothing is noted yet), and
 * the page filter (fb.h; NULL: every page), so it skips the rest without collecting them. */
EXPORT int CALL RmgkDmaWatchGet(const unsigned char** pages, unsigned int* count)
{
    uint32_t n = 0;
    const int on = rmgk_dma_watch_get(pages, &n);
    *count = n;
    return on;
}

/* RSP plugin (HLE, picture only): it wrote RDRAM [start, start + length) itself. */
EXPORT void CALL RmgkRspWrote(unsigned int start, unsigned int length)
{
    rmgk_dma_note(start, length);
}

EXPORT int CALL RmgkLockTakeStats(long long* stats, int count, uint32_t* pages, int maxPages)
{
#ifdef OSAL_PAGEFAULT
    int i;
    long long armedPages = 0;
    const long long reads = l_game_reads;
    armedPages = l_want_count;
    if (count > 0) stats[0] = l_game_reads;
    if (count > 1) stats[1] = l_game_writes;
    if (count > 2) stats[2] = l_host_faults;
    if (count > 3) stats[3] = l_other_faults;
    if (count > 4) stats[4] = l_first_read;
    if (count > 5) stats[5] = armedPages;
    if (count > 6) stats[6] = l_read_page_count;
    if (count > 7) stats[7] = l_hidden_reads;
    if (count > 8) stats[8] = l_protect_calls;
    if (count > 9) stats[9] = l_outside_faults;
    for (i = 0; i < l_read_page_count && i < maxPages; ++i)
        pages[i] = l_read_pages[i];
    l_game_reads = l_game_writes = l_host_faults = l_other_faults = 0;
    l_hidden_reads = l_protect_calls = l_outside_faults = 0;
    l_counting = 0;
    l_first_read = -1;
    l_read_page_count = 0;
    return (int)reads;
#else
    (void)stats;
    (void)count;
    (void)pages;
    (void)maxPages;
    return 0;
#endif
}

/* ---- graphics plugin wrappers ----------------------------------------- */

static ptr_ProcessDList l_processDList = NULL;
static ptr_ProcessRDPList l_processRDPList = NULL;
static ptr_UpdateScreen l_updateScreen = NULL;
static ptr_ShowCFB l_showCFB = NULL;

static void tw_processDList(void)
{
    const int shown = !main_rollback_hidden_frame_active() || l_lk_run_draws;
    fblock_host_enter();
    lk_plugin_enter();
    ++l_lk_seg;   /* list-start delivery: records before this list never join records after it */
    lk_draw_drop();
    if (shown)
        lk_dl_start();
    l_processDList();
    lk_plugin_leave();
    fblock_host_leave();
}

static void tw_processRDPList(void)
{
    const int shown = !main_rollback_hidden_frame_active() || l_lk_run_draws;
    fblock_host_enter();
    lk_plugin_enter();
    ++l_lk_seg;
    lk_draw_drop();
    if (shown)
        lk_dl_start();
    l_processRDPList();
    lk_plugin_leave();
    fblock_host_leave();
}

static void tw_updateScreen(void)
{
    const int shown = !main_rollback_hidden_frame_active();
    fblock_host_enter();
    lk_plugin_enter();
    if (shown)
        lk_draw_deliver();
    l_updateScreen();
    lk_plugin_leave();
    fblock_host_leave();
}

static void tw_showCFB(void)
{
    fblock_host_enter();
    lk_plugin_enter();
    l_showCFB();
    lk_plugin_leave();
    fblock_host_leave();
}

void fblock_wrap_gfx(void)
{
    /* host readers of RDRAM (saves, hashes) read watched pages from the copy */
    g_rdram_page_view = fblock_save_view;
    if (!fblock_enabled())
        return;
    l_processDList = gfx.processDList;
    l_processRDPList = gfx.processRDPList;
    l_updateScreen = gfx.updateScreen;
    l_showCFB = gfx.showCFB;
    gfx.processDList = tw_processDList;
    gfx.processRDPList = tw_processRDPList;
    gfx.updateScreen = tw_updateScreen;
    gfx.showCFB = tw_showCFB;
}

void fblock_shutdown(void)
{
#ifdef OSAL_PAGEFAULT
    if (!l_installed)
        return;
    osal_fault_remove();
    l_installed = 0;
    osal_fault_lock_free();
#endif
}

#ifndef OSAL_PAGEFAULT
const uint8_t* fblock_save_view(uint32_t page)
{
    (void)page;
    return NULL;
}

int fblock_save_rdram(unsigned char* dst, const unsigned char* rdram, size_t bytes)
{
    (void)dst;
    (void)rdram;
    (void)bytes;
    return 0;
}
#endif
