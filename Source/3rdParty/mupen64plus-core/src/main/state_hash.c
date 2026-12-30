/* Section hashes of a rollback save (see state_hash.h). */

#include "state_hash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backends/api/storage_backend.h"
#include "device/device.h"
#include "device/memory/memory.h"
#include "main/main.h"
#include "main/rollback_delta.h"
#include "main/session_controllers.h"

#define XXH_INLINE_ALL
#include <xxhash.h>

enum
{
    SH_PAGE = 4096,
    SH_PAGES = RDRAM_MAX_SIZE / SH_PAGE,
    SH_CHUNK = 64 * 1024,
    SH_PAGES_PER_CHUNK = SH_CHUNK / SH_PAGE,
    SH_RDRAM_CHUNKS = RDRAM_MAX_SIZE / SH_CHUNK,
    SH_EXTRA_CHUNKS = 256,           /* RAM past 8 MB: up to 16 MB of it */
    SH_PAKS = 4,                     /* controllers */
    SH_PAK_FIRST = 11,               /* controller paks 1-4, then transfer pak cartridge RAM 1-4 */
    SH_GPR = SH_PAK_FIRST + 2 * SH_PAKS, /* GPRs, LO, HI: kept apart, see RmgkStateHash */
    SH_RCP,                          /* RSP and RDP registers */
    SH_FIXED,
    SH_SECTIONS = SH_FIXED + SH_RDRAM_CHUNKS + SH_EXTRA_CHUNKS,
    /* the extra state block: the cartridge RTC (control, padding, now,
     * last_update_rtc) sits at a fixed place in it, see savestates_save_m64p */
    SH_RTC_BEGIN = 20,
    SH_RTC_END = 40
};

static const char* const l_fixed_names[SH_FIXED] = {
    "device registers (RDRAM, MI, PI, SI, VI, RI, AI)",
    "RSP DMEM/IMEM",
    "PIF RAM",
    "CPU other (PC, CP0 incl. Count, FPU, llbit, TLB entries, next interrupt)",
    "event queue",
    "device state (AI, controllers, paks, PIF channels, SI/DP/VI, RDRAM modules, 64DD, SP DMA, FlashRAM controller, latches, RSP status)",
    "cartridge RTC (host clock)",
    "AI FIFO addresses",
    "SRAM",
    "EEPROM",
    "FlashRAM",
    "controller pak 1",
    "controller pak 2",
    "controller pak 3",
    "controller pak 4",
    "transfer pak 1 GB cartridge RAM",
    "transfer pak 2 GB cartridge RAM",
    "transfer pak 3 GB cartridge RAM",
    "transfer pak 4 GB cartridge RAM",
    "CPU GPR/HI/LO",
    "RSP and RDP registers",
};

/* the running game's paks (main.c, session_controllers.c) */
static struct
{
    const uint8_t* data;
    size_t size;
} l_mempak[SH_PAKS];
static int l_transferpak[SH_PAKS];

void state_hash_clear_paks(void)
{
    memset(l_mempak, 0, sizeof(l_mempak));
    memset(l_transferpak, 0, sizeof(l_transferpak));
}

void state_hash_set_mempak(int i, const uint8_t* data, size_t size)
{
    if (i >= 0 && i < SH_PAKS)
    {
        l_mempak[i].data = data;
        l_mempak[i].size = data != NULL ? size : 0;
    }
}

void state_hash_set_transferpak(int i)
{
    if (i >= 0 && i < SH_PAKS)
        l_transferpak[i] = 1;
}

static struct
{
    const void* data;
    uint32_t marks[STATE_HASH_MARKS];
    int delta;
    int valid;
} l_layout;

/* hash of each RDRAM page as of the last RmgkStateHash */
static uint64_t l_page_hash[SH_PAGES];
/* pages that may have changed since then */
static uint64_t l_dirty[SH_PAGES / 64];
static int l_all_dirty = 1;
static int l_wanted = 0;

void state_hash_set_layout(const void* data, const uint32_t* marks, int delta)
{
    l_layout.data = data;
    memcpy(l_layout.marks, marks, sizeof(l_layout.marks));
    l_layout.delta = delta;
    l_layout.valid = 1;
}

void state_hash_mark_page(unsigned int page)
{
    if (page < SH_PAGES)
        l_dirty[page / 64] |= UINT64_C(1) << (page % 64);
}

void state_hash_mark_all(void)
{
    l_all_dirty = 1;
}

void state_hash_stop(void)
{
    l_wanted = 0;
    l_layout.valid = 0;
}

int state_hash_wanted(void)
{
    return l_wanted;
}

static uint64_t hash_range(const unsigned char* base, uint32_t from, uint32_t to, uint64_t seed)
{
    return to > from ? XXH3_64bits_withSeed(base + from, to - from, seed) : XXH3_64bits_withSeed(NULL, 0, seed);
}

/* Several pieces of the save as one section: the hash of the pieces' hashes. */
static uint64_t hash_pieces(const unsigned char* base, const uint32_t* ranges, int pieces, uint64_t seed)
{
    uint64_t parts[4];
    int i;
    for (i = 0; i < pieces && i < 4; ++i)
        parts[i] = hash_range(base, ranges[i * 2], ranges[i * 2 + 1], seed + (uint64_t)i);
    return XXH3_64bits_withSeed(parts, (size_t)i * sizeof(parts[0]), seed);
}

/* A page's bytes as of now. Pages the Enhanced frame buffer keeps inaccessible
 * are read through g_rdram_page_view (memory.h), which returns the same bytes,
 * so the hash takes no faults and doesn't look like a read by the game. */
static const unsigned char* page_now(const unsigned char* rdram, int page)
{
    const unsigned char* view = g_rdram_page_view != NULL ? g_rdram_page_view((uint32_t)page) : NULL;
    return view != NULL ? view : rdram + (size_t)page * SH_PAGE;
}

/* Brings the page hashes up to date. */
static void update_page_hashes(const unsigned char* rdram)
{
    const int full = l_all_dirty || !l_layout.delta || !rollback_delta_active();
    int page;
    for (page = 0; page < SH_PAGES; ++page)
    {
        if (!full && l_dirty[page / 64] == 0)
        {
            page |= 63;
            continue;
        }
        if (full || (l_dirty[page / 64] & (UINT64_C(1) << (page % 64))) != 0)
            l_page_hash[page] = XXH3_64bits(page_now(rdram, page), SH_PAGE);
    }
    memset(l_dirty, 0, sizeof(l_dirty));
    l_all_dirty = 0;
}

/* The pending events in a fixed order: which of two events due at the same
 * time comes first can depend on whether this PC loaded a save. */
static int compare_events(const void* a, const void* b)
{
    return memcmp(a, b, 8);
}

static uint64_t hash_queue(const unsigned char* queue, uint32_t size, uint64_t seed)
{
    unsigned char events[1024];
    uint32_t used = 0;
    static const unsigned char end[4] = { 0xff, 0xff, 0xff, 0xff };
    while (used + 8 <= size && used + 8 <= sizeof(events) && memcmp(queue + used, end, 4) != 0)
    {
        memcpy(events + used, queue + used, 8);
        used += 8;
    }
    qsort(events, used / 8, 8, compare_events);
    return XXH3_64bits_withSeed(events, used, seed);
}

EXPORT int CALL RmgkStateHash(const unsigned char* state, int len, unsigned long long* out, int count)
{
    const uint32_t* m = l_layout.marks;
    const unsigned char* rdram = (const unsigned char*)g_dev.rdram.dram;
    uint64_t sections[SH_SECTIONS];
    uint32_t extra_size = 0;
    int used;
    int i;

    if (!l_wanted)
    {
        /* nothing was tracked before the first call */
        l_wanted = 1;
        l_all_dirty = 1;
    }
    if (state == NULL || out == NULL || rdram == NULL || !l_layout.valid || (const void*)state != l_layout.data ||
        len <= 0 || m[STATE_HASH_MARK_END] > (uint32_t)len)
        return 0;
    for (i = 1; i < STATE_HASH_MARKS; ++i)
        if (m[i] < m[i - 1])
            return 0;
    if (m[STATE_HASH_MARK_EXTRA] + SH_RTC_END > m[STATE_HASH_MARK_JAL] ||
        m[STATE_HASH_MARK_JAL] + 4 > m[STATE_HASH_MARK_EXTRA_END] ||
        m[STATE_HASH_MARK_QUEUE_END] + 4 != m[STATE_HASH_MARK_EXTRA])
        return 0;
    if (m[STATE_HASH_MARK_END] > m[STATE_HASH_MARK_FLASH_END])
    {
        if (m[STATE_HASH_MARK_END] - m[STATE_HASH_MARK_FLASH_END] < 4)
            return 0;
        extra_size = m[STATE_HASH_MARK_END] - m[STATE_HASH_MARK_FLASH_END] - 4;
    }
    used = SH_FIXED + SH_RDRAM_CHUNKS + (int)((extra_size + SH_CHUNK - 1) / SH_CHUNK);
    if (used > SH_SECTIONS || count < 1 + used)
        return 0;

    /* The parts besides RDRAM, from the save. Left out: the header (frame,
     * flags that say how this PC stored the state, a save count), using_tlb and
     * stop_after_jal (the recompiler's own bookkeeping, not N64 state). */
    {
        /* The SP and DP registers by themselves: an RSP plugin that runs the
         * microcode writes them, one that replaces it doesn't. */
        const uint32_t device[4] = {
            m[STATE_HASH_MARK_FIXED], m[STATE_HASH_MARK_SP_REGS],
            m[STATE_HASH_MARK_SP_REGS_END], m[STATE_HASH_MARK_DP_REGS]
        };
        const uint32_t rcp[4] = {
            m[STATE_HASH_MARK_SP_REGS], m[STATE_HASH_MARK_SP_REGS_END],
            m[STATE_HASH_MARK_DP_REGS], m[STATE_HASH_MARK_RDRAM]
        };
        sections[0] = hash_pieces(state, device, 2, 0);
        sections[SH_RCP] = hash_pieces(state, rcp, 2, (uint64_t)SH_RCP);
    }
    sections[1] = hash_range(state, m[STATE_HASH_MARK_RDRAM_END], m[STATE_HASH_MARK_SP_END], 1);
    sections[2] = hash_range(state, m[STATE_HASH_MARK_SP_END], m[STATE_HASH_MARK_PIF_END], 2);
    {
        /* The CPU in two sections. Dead GPR/LO/HI values depend on block layout,
         * so two in-sync PCs can save different bytes there; they get their own
         * section (SH_GPR) so the frontend can leave them out of the checksum. */
        const uint32_t other[6] = {
            m[STATE_HASH_MARK_PIF_END], m[STATE_HASH_MARK_GPR],
            m[STATE_HASH_MARK_GPR_END], m[STATE_HASH_MARK_LOHI],
            m[STATE_HASH_MARK_LOHI_END], m[STATE_HASH_MARK_CPU_END]
        };
        const uint32_t gpr[4] = {
            m[STATE_HASH_MARK_GPR], m[STATE_HASH_MARK_GPR_END],
            m[STATE_HASH_MARK_LOHI], m[STATE_HASH_MARK_LOHI_END]
        };
        sections[3] = hash_pieces(state, other, 3, 3);
        sections[SH_GPR] = hash_pieces(state, gpr, 2, (uint64_t)SH_GPR);
    }
    sections[4] = hash_queue(state + m[STATE_HASH_MARK_CPU_END],
                             m[STATE_HASH_MARK_QUEUE_END] - m[STATE_HASH_MARK_CPU_END], 4);
    {
        const uint32_t extra = m[STATE_HASH_MARK_EXTRA];
        const uint32_t device[6] = {
            extra, extra + SH_RTC_BEGIN,
            extra + SH_RTC_END, m[STATE_HASH_MARK_JAL],
            m[STATE_HASH_MARK_JAL] + 4, m[STATE_HASH_MARK_EXTRA_END]
        };
        sections[5] = hash_pieces(state, device, 3, 5);
        sections[6] = hash_range(state, extra + SH_RTC_BEGIN, extra + SH_RTC_END, 6);
    }
    sections[7] = hash_range(state, m[STATE_HASH_MARK_EXTRA_END], m[STATE_HASH_MARK_AI_END], 7);
    sections[8] = hash_range(state, m[STATE_HASH_MARK_AI_END], m[STATE_HASH_MARK_SRAM_END], 8);
    sections[9] = hash_range(state, m[STATE_HASH_MARK_SRAM_END], m[STATE_HASH_MARK_EEPROM_END], 9);
    sections[10] = hash_range(state, m[STATE_HASH_MARK_EEPROM_END], m[STATE_HASH_MARK_FLASH_END], 10);

    /* Controller paks, from where they live: rollback saves hold only a netplay
     * session's, so this is their state now, right after the save of this frame. */
    for (i = 0; i < SH_PAKS; ++i)
    {
        const struct gb_cart* cart = l_transferpak[i] ? g_dev.transferpaks[i].gb_cart : NULL;
        const uint8_t* ram = (cart != NULL && cart->iram_storage != NULL && cart->ram_storage != NULL)
            ? cart->iram_storage->data(cart->ram_storage) : NULL;
        const size_t ram_size = ram != NULL ? cart->iram_storage->size(cart->ram_storage) : 0;
        sections[SH_PAK_FIRST + i] = hash_range(l_mempak[i].data, 0, (uint32_t)l_mempak[i].size,
                                                (uint64_t)(SH_PAK_FIRST + i));
        sections[SH_PAK_FIRST + SH_PAKS + i] = hash_range(ram, 0, (uint32_t)ram_size,
                                                          (uint64_t)(SH_PAK_FIRST + SH_PAKS + i));
    }
    /* and which pak each port of a netplay session has, once any moved */
    if (session_pak_ports_moved())
    {
        uint8_t ports[SESSION_PAK_PORTS_SIZE];
        session_pak_ports_save(ports);
        for (i = 0; i < SH_PAKS; ++i)
        {
            const uint64_t parts[2] = {
                sections[SH_PAK_FIRST + i], (uint64_t)ports[i] | ((uint64_t)ports[SH_PAKS + i] << 8)
            };
            sections[SH_PAK_FIRST + i] = XXH3_64bits_withSeed(parts, sizeof(parts), (uint64_t)(SH_PAK_FIRST + i));
        }
    }

    /* RDRAM from memory: the live RAM is the saved frame's (the hash runs right
     * after the save), and a delta save has only a token in its place. */
    update_page_hashes(rdram);
    for (i = 0; i < SH_RDRAM_CHUNKS; ++i)
        sections[SH_FIXED + i] = XXH3_64bits_withSeed(&l_page_hash[i * SH_PAGES_PER_CHUNK],
                                                      SH_PAGES_PER_CHUNK * sizeof(uint64_t),
                                                      (uint64_t)(SH_FIXED + i));

    /* RAM past 8 MB, from the save (it is not write tracked) */
    for (i = SH_FIXED + SH_RDRAM_CHUNKS; i < used; ++i)
    {
        const uint32_t from = m[STATE_HASH_MARK_FLASH_END] + 4 + (uint32_t)(i - SH_FIXED - SH_RDRAM_CHUNKS) * SH_CHUNK;
        const uint32_t to = from + SH_CHUNK < m[STATE_HASH_MARK_END] ? from + SH_CHUNK : m[STATE_HASH_MARK_END];
        sections[i] = hash_range(state, from, to, (uint64_t)i);
    }

    out[0] = XXH3_64bits_withSeed(sections, (size_t)used * sizeof(sections[0]), 0x5eedULL);
    for (i = 0; i < used; ++i)
        out[1 + i] = sections[i];
    return 1 + used;
}

EXPORT const char* CALL RmgkStateHashSectionName(int i)
{
    static char names[SH_RDRAM_CHUNKS + SH_EXTRA_CHUNKS][64];
    static int made = 0;
    if (i < 0 || i >= SH_SECTIONS)
        return NULL;
    if (i < SH_FIXED)
        return l_fixed_names[i];
    if (!made)
    {
        int c;
        for (c = 0; c < SH_RDRAM_CHUNKS + SH_EXTRA_CHUNKS; ++c)
        {
            const unsigned int from = 0x80000000u + (unsigned int)c * SH_CHUNK;
            snprintf(names[c], sizeof(names[c]), "%s 0x%08x-0x%08x",
                     c < SH_RDRAM_CHUNKS ? "RDRAM" : "RAM past 8 MB", from, from + SH_CHUNK - 1);
        }
        made = 1;
    }
    return names[i - SH_FIXED];
}

EXPORT int CALL RmgkStateHashSectionKind(int i)
{
    if (i < 0 || i >= SH_SECTIONS)
        return -1;
    switch (i)
    {
        case 0: /* device registers */
        case 2: /* PIF RAM */
        case 3: /* CPU other */
        case 4: /* event queue */
        case 7: /* AI FIFO addresses */
            return STATE_HASH_MACHINE;
        case 6: /* cartridge RTC */
        case SH_GPR:
            return STATE_HASH_IGNORED;
        case 1: /* RSP DMEM/IMEM */
        case SH_RCP:
            return STATE_HASH_RCP;
        case 5: /* device state */
            return STATE_HASH_DEVICE;
        default:
            return i < SH_GPR ? STATE_HASH_SAVES : STATE_HASH_RDRAM;
    }
}
