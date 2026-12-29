#include "rollback_delta.h"

#include <stdlib.h>
#include <string.h>

#include "api/callbacks.h"
#include "api/m64p_types.h"
#include "device/memory/memory.h"
#include "main/main.h"
#include "main/state_hash.h"

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

enum
{
    RD_PAGE_SIZE = 4096,
    RD_PAGES = RDRAM_MAX_SIZE / RD_PAGE_SIZE,
    /* records are one per saved frame, so this bounds max_frames */
    RD_MAX_RECORDS = 64,
    RD_LINE_SIZE = RD_PAGE_SIZE / 64,
    RD_MIN_CAPACITY = 64 * 1024,
    RD_KEPT_CAPACITY = 1024 * 1024 /* larger buffers are only kept while saves need them */
};

/* A page that page-protecting code keeps inaccessible is read through
 * g_rdram_page_view (memory.h), so saves take no faults */
static const unsigned char* rd_page_now(const unsigned char* rdram, uint32_t page)
{
    const unsigned char* view = g_rdram_page_view != NULL ? g_rdram_page_view(page) : NULL;
    return view != NULL ? view : rdram + (size_t)page * RD_PAGE_SIZE;
}

static const uint32_t rd_token_magic = 0x54444252; /* "RBDT" */

/* What a record keeps of one page: which of its 64 lines changed, followed by
 * those lines' earlier contents. */
struct rd_entry
{
    uint64_t lines;
    uint64_t page;
};

/* A record in which every line of RDRAM changed. */
enum { RD_MAX_CAPACITY = RD_PAGES * (sizeof(struct rd_entry) + RD_PAGE_SIZE) };

/* One delta save: what changed since the save (or load) before it. Undoing the
 * records newer than a save, oldest first for each line, gives that save's RDRAM. */
struct rd_record
{
    int frame;
    uint32_t id;
    size_t size;
    size_t capacity;
    unsigned char* data; /* rd_entry and lines, one after the other */
};

static struct
{
    int active;
    /* the shadow holds RDRAM as of the newest record, and every page that
     * differs from it was written since the write tracking was last reset */
    int synced;
    int max_frames;
    uint32_t next_id; /* never reset: a token from an earlier history never matches */
    unsigned char* shadow;
    /* a ring, no longer than needed: a dropped record's buffer is soon used again */
    struct rd_record records[RD_MAX_RECORDS];
    int slots;
    int first;
    int count;
    size_t recent_size; /* the largest record lately, falling by 1/16 a save */
    uint16_t written[RD_PAGES];
    uint64_t done[RD_PAGES]; /* the lines a load has put back */
} l_rd;

static unsigned char* rd_shadow(uint32_t page)
{
    return l_rd.shadow + (size_t)page * RD_PAGE_SIZE;
}

/* A bit for each line in which the two pages differ. */
static uint64_t rd_differing_lines(const unsigned char* a, const unsigned char* b)
{
    uint64_t lines = 0;
    int i;
    for (i = 0; i < 64; ++i, a += RD_LINE_SIZE, b += RD_LINE_SIZE)
    {
#if defined(__SSE2__) || defined(_M_X64)
        const __m128i* x = (const __m128i*)a;
        const __m128i* y = (const __m128i*)b;
        const __m128i same = _mm_and_si128(
            _mm_and_si128(_mm_cmpeq_epi8(_mm_loadu_si128(x), _mm_loadu_si128(y)),
                          _mm_cmpeq_epi8(_mm_loadu_si128(x + 1), _mm_loadu_si128(y + 1))),
            _mm_and_si128(_mm_cmpeq_epi8(_mm_loadu_si128(x + 2), _mm_loadu_si128(y + 2)),
                          _mm_cmpeq_epi8(_mm_loadu_si128(x + 3), _mm_loadu_si128(y + 3))));
        const int differ = _mm_movemask_epi8(same) != 0xffff;
#else
        const int differ = memcmp(a, b, RD_LINE_SIZE) != 0;
#endif
        lines |= (uint64_t)differ << i;
    }
    return lines;
}

static struct rd_record* rd_record(int index)
{
    return &l_rd.records[(l_rd.first + index) % l_rd.slots];
}

static void rd_drop_oldest(void)
{
    l_rd.first = (l_rd.first + 1) % l_rd.slots;
    l_rd.count--;
}

static void rd_free_buffer(struct rd_record* record)
{
    free(record->data);
    record->data = NULL;
    record->capacity = 0;
}

static void rd_clear(void)
{
    int i;
    for (i = 0; i < l_rd.slots; ++i)
        if (l_rd.records[i].capacity > RD_KEPT_CAPACITY)
            rd_free_buffer(&l_rd.records[i]);
    l_rd.first = 0;
    l_rd.count = 0;
}

static struct rd_record* rd_append(int frame)
{
    struct rd_record* record;
    if (l_rd.count > 0 && rd_record(l_rd.count - 1)->size > l_rd.recent_size)
        l_rd.recent_size = rd_record(l_rd.count - 1)->size;
    else
        l_rd.recent_size -= l_rd.recent_size / 16;
    if (l_rd.count == l_rd.slots)
        rd_drop_oldest();
    record = rd_record(l_rd.count++);
    record->frame = frame;
    record->id = ++l_rd.next_id;
    record->size = 0;
    if (record->capacity > RD_KEPT_CAPACITY && record->capacity / 4 > l_rd.recent_size)
        rd_free_buffer(record);
    return record;
}

/* Room for one more page, all of its lines changed. */
static int rd_reserve_page(struct rd_record* record)
{
    size_t capacity = record->capacity;
    unsigned char* data;
    if (record->size + sizeof(struct rd_entry) + RD_PAGE_SIZE <= capacity)
        return 1;
    capacity = capacity == 0 ? RD_MIN_CAPACITY : capacity * 2;
    if (capacity > RD_MAX_CAPACITY)
        capacity = RD_MAX_CAPACITY;
    data = (unsigned char*)realloc(record->data, capacity);
    if (data == NULL)
        return 0;
    record->data = data;
    record->capacity = capacity;
    return 1;
}

/* Brings the shadow's page up to date and keeps the lines that changed in the record. */
static void rd_record_page(struct rd_record* record, uint32_t page, const unsigned char* now)
{
    unsigned char* shadow = rd_shadow(page);
    unsigned char* data = record->data + record->size;
    struct rd_entry entry;
    uint64_t lines;
    entry.lines = rd_differing_lines(shadow, now);
    entry.page = page;
    if (entry.lines == 0)
        return;
    memcpy(data, &entry, sizeof(entry));
    data += sizeof(entry);
    for (lines = entry.lines; lines != 0; lines >>= 1, shadow += RD_LINE_SIZE, now += RD_LINE_SIZE)
    {
        if (lines & 1)
        {
            memcpy(data, shadow, RD_LINE_SIZE);
            memcpy(shadow, now, RD_LINE_SIZE);
            data += RD_LINE_SIZE;
        }
    }
    record->size = (size_t)(data - record->data);
    mem_base_rdram_page_changed(page);
}

/* Puts the lines a record keeps back into the shadow and RDRAM, except those in
 * `done`: an older record has put back what they held before that. */
static void rd_undo(const struct rd_record* record, unsigned char* rdram, uint64_t* changed, uint64_t* done)
{
    const unsigned char* data = record->data;
    const unsigned char* end = data + record->size;
    while (data < end)
    {
        struct rd_entry entry;
        unsigned char* shadow;
        unsigned char* now;
        uint64_t missing;
        memcpy(&entry, data, sizeof(entry));
        data += sizeof(entry);
        shadow = rd_shadow((uint32_t)entry.page);
        now = rdram + (size_t)entry.page * RD_PAGE_SIZE;
        changed[entry.page / 64] |= UINT64_C(1) << (entry.page % 64);
        missing = entry.lines & ~done[entry.page];
        done[entry.page] |= entry.lines;
        for (; entry.lines != 0; entry.lines >>= 1, missing >>= 1, shadow += RD_LINE_SIZE, now += RD_LINE_SIZE)
        {
            if (missing & 1)
            {
                memcpy(shadow, data, RD_LINE_SIZE);
                memcpy(now, data, RD_LINE_SIZE);
            }
            if (entry.lines & 1)
                data += RD_LINE_SIZE;
        }
    }
}

static void rd_write_token(unsigned char* token, const struct rd_record* record)
{
    const uint32_t words[4] = { rd_token_magic, (uint32_t)record->frame, record->id, ~record->id ^ rd_token_magic };
    memcpy(token, words, sizeof(words));
}

/* Index of the record the token names, or -1. */
static int rd_find(const unsigned char* token, int frame)
{
    uint32_t words[4];
    int i;
    memcpy(words, token, sizeof(words));
    if (!l_rd.active || !l_rd.synced || words[0] != rd_token_magic ||
        words[3] != (~words[2] ^ rd_token_magic) || (int)words[1] != frame)
        return -1;
    for (i = l_rd.count - 1; i >= 0; --i)
    {
        const struct rd_record* record = rd_record(i);
        if (record->id == words[2])
            return record->frame == frame ? i : -1;
        if (record->id < words[2])
            break;
    }
    return -1;
}

int rollback_delta_start(int max_frames)
{
    rollback_delta_stop();
#if defined(M64P_BIG_ENDIAN)
    (void)max_frames;
    return 0;
#else
    if (!mem_base_rdram_tracked(g_mem_base))
        return 0;
    l_rd.shadow = (unsigned char*)malloc(RDRAM_MAX_SIZE);
    if (l_rd.shadow == NULL)
    {
        DebugMessage(M64MSG_WARNING, "Rollback delta saves: no memory for the RDRAM copy, using full saves");
        return 0;
    }
    if (max_frames < 1)
        max_frames = 1;
    if (max_frames > RD_MAX_RECORDS - 2)
        max_frames = RD_MAX_RECORDS - 2;
    l_rd.max_frames = max_frames;
    l_rd.slots = max_frames + 2; /* the saves that can be loaded, and the one being made */
    l_rd.recent_size = 0;
    l_rd.active = 1;
    l_rd.synced = 0;
    return 1;
#endif
}

void rollback_delta_stop(void)
{
    int i;
    rd_clear();
    for (i = 0; i < RD_MAX_RECORDS; ++i)
        rd_free_buffer(&l_rd.records[i]);
    free(l_rd.shadow);
    l_rd.shadow = NULL;
    l_rd.active = 0;
    l_rd.synced = 0;
    state_hash_stop();
}

int rollback_delta_active(void)
{
    return l_rd.active;
}

void rollback_delta_forget(void)
{
    if (!l_rd.active)
        return;
    rd_clear();
    l_rd.synced = 0;
    state_hash_mark_all();
}

int rollback_delta_save(const unsigned char* rdram, int frame, unsigned char* token)
{
    struct rd_record* record;
    if (!l_rd.active)
        return 0;
    if (!l_rd.synced || l_rd.count == 0 || frame <= rd_record(l_rd.count - 1)->frame)
    {
        /* The first save, or the frames started over: the history begins here. */
        int i;
        rd_clear();
        mem_base_rdram_reset_written(g_mem_base);
        state_hash_mark_all();
        for (i = 0; i < RD_PAGES; ++i)
            memcpy(rd_shadow((uint32_t)i), rd_page_now(rdram, (uint32_t)i), RD_PAGE_SIZE);
        record = rd_append(frame);
        l_rd.synced = 1;
    }
    else if (frame - rd_record(l_rd.count - 1)->frame > l_rd.max_frames)
    {
        /* The frames since the newest save kept no state (they could not be
         * loaded), so no save so far can be loaded any more: bring the copy up
         * to date without undo records, and the history begins here. */
        int count = mem_base_rdram_written_pages(g_mem_base, l_rd.written, 1);
        int i;
        if (count < 0)
        {
            for (i = 0; i < RD_PAGES; ++i)
                l_rd.written[i] = (uint16_t)i;
            count = RD_PAGES;
        }
        for (i = 0; i < count; ++i)
            memcpy(rd_shadow(l_rd.written[i]), rd_page_now(rdram, l_rd.written[i]), RD_PAGE_SIZE);
        if (state_hash_wanted())
            for (i = 0; i < count; ++i)
                state_hash_mark_page(l_rd.written[i]);
        rd_clear();
        record = rd_append(frame);
    }
    else
    {
        int count = mem_base_rdram_written_pages(g_mem_base, l_rd.written, 1);
        int i;
        if (count < 0)
        {
            /* Tracking failed this once: compare every page instead. */
            DebugMessage(M64MSG_WARNING, "Rollback delta save: RDRAM write tracking failed, comparing all pages");
            for (i = 0; i < RD_PAGES; ++i)
                l_rd.written[i] = (uint16_t)i;
            count = RD_PAGES;
        }
        if (state_hash_wanted())
            for (i = 0; i < count; ++i)
                state_hash_mark_page(l_rd.written[i]);
        record = rd_append(frame);
        for (i = 0; i < count; ++i)
        {
            if (!rd_reserve_page(record))
            {
                l_rd.synced = 0;
                DebugMessage(M64MSG_ERROR, "Rollback delta save: out of memory");
                return 0;
            }
            rd_record_page(record, l_rd.written[i], rd_page_now(rdram, l_rd.written[i]));
        }
        /* no load reaches back further than max_frames */
        while (l_rd.count > 1 && rd_record(0)->frame < frame - l_rd.max_frames)
            rd_drop_oldest();
    }
    rd_write_token(token, record);
    return 1;
}

int rollback_delta_can_load(const unsigned char* token, int frame)
{
    return rd_find(token, frame) >= 0;
}

/* Puts the shadow's page back into RDRAM. */
static void rd_restore_page(unsigned char* rdram, uint32_t page, uint64_t* changed)
{
    if (memcmp(rd_page_now(rdram, page), rd_shadow(page), RD_PAGE_SIZE) != 0)
    {
        memcpy(rdram + (size_t)page * RD_PAGE_SIZE, rd_shadow(page), RD_PAGE_SIZE);
        changed[page / 64] |= UINT64_C(1) << (page % 64);
    }
}

int rollback_delta_load(unsigned char* rdram, const unsigned char* token, uint64_t* changed)
{
    uint32_t frame;
    int index;
    int written;
    int i;
    memcpy(&frame, token + sizeof(uint32_t), sizeof(frame));
    index = rd_find(token, (int)frame);
    if (index < 0)
        return 0;

    memset(changed, 0, RD_PAGES / 64 * sizeof(*changed));
    /* First back to the newest save: only pages written since then differ from the shadow. */
    written = mem_base_rdram_written_pages(g_mem_base, l_rd.written, 1);
    if (written < 0)
    {
        DebugMessage(M64MSG_WARNING, "Rollback delta load: RDRAM write tracking failed, comparing all pages");
        for (i = 0; i < RD_PAGES; ++i)
            l_rd.written[i] = (uint16_t)i;
        written = RD_PAGES;
    }
    for (i = 0; i < written; ++i)
        rd_restore_page(rdram, l_rd.written[i], changed);
    memset(l_rd.done, 0, sizeof(l_rd.done));
    for (i = index + 1; i < l_rd.count; ++i)
        rd_undo(rd_record(i), rdram, changed, l_rd.done);
    l_rd.count = index + 1;
    /* Every page undone or written since the newest save, changed or not: the
     * page hashes are as of a later save than the one loaded. */
    if (state_hash_wanted())
    {
        for (i = 0; i < written; ++i)
            state_hash_mark_page(l_rd.written[i]);
        for (i = 0; i < RD_PAGES; ++i)
            if (changed[i / 64] & (UINT64_C(1) << (i % 64)))
                state_hash_mark_page((unsigned int)i);
    }
    /* RDRAM now equals the shadow. The pages copied above stay marked written,
     * so the next save compares them once more. */
    return 1;
}
