#include "rollback_delta.h"

#include <stdlib.h>
#include <string.h>

#include "api/callbacks.h"
#include "api/m64p_types.h"
#include "device/memory/memory.h"
#include "main/main.h"

enum
{
    RD_PAGE_SIZE = 4096,
    RD_PAGES = RDRAM_MAX_SIZE / RD_PAGE_SIZE,
    /* records are one per saved frame, so this bounds max_frames */
    RD_MAX_RECORDS = 64,
    RD_CHUNK_PAGES = 256
};

static const uint32_t rd_token_magic = 0x54444252; /* "RBDT" */

struct rd_entry
{
    uint32_t slot;  /* pool slot with the page's earlier contents */
    uint16_t page;
};

/* One delta save: the pages that changed since the save (or load) before it,
 * with their contents from then. Undoing the records newer than a save, oldest
 * first for each page, gives that save's RDRAM. */
struct rd_record
{
    int frame;
    uint32_t id;
    int count;
    int capacity;
    struct rd_entry* entries;
};

static struct
{
    int active;
    /* the shadow holds RDRAM as of the newest record, and the write tracking
     * period began right there */
    int synced;
    int max_frames;
    int verify;
    uint32_t next_id; /* never reset: a token from an earlier history never matches */
    unsigned char* shadow;
    struct rd_record records[RD_MAX_RECORDS];
    int first;
    int count;
    unsigned char** chunks;
    int chunk_count;
    uint32_t* free_slots;
    int free_count;
    uint16_t written[RD_PAGES];
    unsigned char mark[RD_PAGES];
} l_rd;

static unsigned char* rd_slot_data(uint32_t slot)
{
    return l_rd.chunks[slot / RD_CHUNK_PAGES] + (size_t)(slot % RD_CHUNK_PAGES) * RD_PAGE_SIZE;
}

static int rd_take_slot(uint32_t* slot)
{
    if (l_rd.free_count == 0)
    {
        const int total = (l_rd.chunk_count + 1) * RD_CHUNK_PAGES;
        unsigned char** chunks = (unsigned char**)realloc(l_rd.chunks, (size_t)(l_rd.chunk_count + 1) * sizeof(*chunks));
        unsigned char* data;
        uint32_t* free_slots;
        int i;
        if (chunks == NULL)
            return 0;
        l_rd.chunks = chunks;
        free_slots = (uint32_t*)realloc(l_rd.free_slots, (size_t)total * sizeof(*free_slots));
        if (free_slots == NULL)
            return 0;
        l_rd.free_slots = free_slots;
        data = (unsigned char*)malloc((size_t)RD_CHUNK_PAGES * RD_PAGE_SIZE);
        if (data == NULL)
            return 0;
        l_rd.chunks[l_rd.chunk_count] = data;
        for (i = RD_CHUNK_PAGES - 1; i >= 0; --i)
            l_rd.free_slots[l_rd.free_count++] = (uint32_t)(l_rd.chunk_count * RD_CHUNK_PAGES + i);
        l_rd.chunk_count++;
    }
    *slot = l_rd.free_slots[--l_rd.free_count];
    return 1;
}

static struct rd_record* rd_record(int index)
{
    return &l_rd.records[(l_rd.first + index) % RD_MAX_RECORDS];
}

static void rd_release(struct rd_record* record)
{
    int i;
    for (i = 0; i < record->count; ++i)
        l_rd.free_slots[l_rd.free_count++] = record->entries[i].slot;
    record->count = 0;
}

static void rd_drop_oldest(void)
{
    rd_release(rd_record(0));
    l_rd.first = (l_rd.first + 1) % RD_MAX_RECORDS;
    l_rd.count--;
}

static void rd_clear(void)
{
    while (l_rd.count > 0)
        rd_drop_oldest();
    l_rd.first = 0;
}

static struct rd_record* rd_append(int frame)
{
    struct rd_record* record;
    if (l_rd.count == RD_MAX_RECORDS)
        rd_drop_oldest();
    record = rd_record(l_rd.count++);
    record->frame = frame;
    record->id = ++l_rd.next_id;
    record->count = 0;
    return record;
}

static int rd_reserve(struct rd_record* record, int count)
{
    struct rd_entry* entries;
    if (count <= record->capacity)
        return 1;
    entries = (struct rd_entry*)realloc(record->entries, (size_t)count * sizeof(*entries));
    if (entries == NULL)
        return 0;
    record->entries = entries;
    record->capacity = count;
    return 1;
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

/* RMGK_ROLLBACK_DELTA_VERIFY: every page that changed since the previous save
 * must be among the written ones. */
static int rd_verify_written(const unsigned char* rdram, int count)
{
    int missed = 0;
    int page;
    int i;
    memset(l_rd.mark, 0, sizeof(l_rd.mark));
    for (i = 0; i < count; ++i)
        l_rd.mark[l_rd.written[i]] = 1;
    for (page = 0; page < RD_PAGES; ++page)
    {
        const size_t offset = (size_t)page * RD_PAGE_SIZE;
        const int same = memcmp(rdram + offset, l_rd.shadow + offset, RD_PAGE_SIZE) == 0;
        if (!l_rd.mark[page] && !same)
        {
            if (missed++ == 0)
                DebugMessage(M64MSG_ERROR, "Rollback delta check: RDRAM page 0x%06x changed without a tracked write", page * RD_PAGE_SIZE);
        }
    }
    return missed == 0;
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
    if (max_frames > RD_MAX_RECORDS - 1)
        max_frames = RD_MAX_RECORDS - 1;
    l_rd.max_frames = max_frames;
    {
        const char* verify = getenv("RMGK_ROLLBACK_DELTA_VERIFY");
        l_rd.verify = verify != NULL && strcmp(verify, "1") == 0;
    }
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
    {
        free(l_rd.records[i].entries);
        l_rd.records[i].entries = NULL;
        l_rd.records[i].capacity = 0;
    }
    for (i = 0; i < l_rd.chunk_count; ++i)
        free(l_rd.chunks[i]);
    free(l_rd.chunks);
    l_rd.chunks = NULL;
    l_rd.chunk_count = 0;
    free(l_rd.free_slots);
    l_rd.free_slots = NULL;
    l_rd.free_count = 0;
    free(l_rd.shadow);
    l_rd.shadow = NULL;
    l_rd.active = 0;
    l_rd.synced = 0;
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
}

int rollback_delta_save(const unsigned char* rdram, int frame, unsigned char* token)
{
    struct rd_record* record;
    if (!l_rd.active)
        return 0;
    if (!l_rd.synced || l_rd.count == 0 || frame <= rd_record(l_rd.count - 1)->frame)
    {
        /* The first save, or the frames started over: the history begins here. */
        rd_clear();
        mem_base_rdram_reset_written(g_mem_base);
        memcpy(l_rd.shadow, rdram, RDRAM_MAX_SIZE);
        record = rd_append(frame);
        l_rd.synced = 1;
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
        if (l_rd.verify && !rd_verify_written(rdram, count))
        {
            l_rd.synced = 0;
            return 0;
        }
        record = rd_append(frame);
        if (!rd_reserve(record, count))
        {
            l_rd.synced = 0;
            DebugMessage(M64MSG_ERROR, "Rollback delta save: out of memory");
            return 0;
        }
        for (i = 0; i < count; ++i)
        {
            const uint16_t page = l_rd.written[i];
            const size_t offset = (size_t)page * RD_PAGE_SIZE;
            uint32_t slot;
            if (memcmp(l_rd.shadow + offset, rdram + offset, RD_PAGE_SIZE) == 0)
                continue;
            if (!rd_take_slot(&slot))
            {
                l_rd.synced = 0;
                DebugMessage(M64MSG_ERROR, "Rollback delta save: out of memory");
                return 0;
            }
            memcpy(rd_slot_data(slot), l_rd.shadow + offset, RD_PAGE_SIZE);
            memcpy(l_rd.shadow + offset, rdram + offset, RD_PAGE_SIZE);
            record->entries[record->count].slot = slot;
            record->entries[record->count].page = page;
            record->count++;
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

static void rd_restore_page(unsigned char* rdram, uint16_t page, const unsigned char* from, uint16_t* changed, int* count)
{
    const size_t offset = (size_t)page * RD_PAGE_SIZE;
    if (memcmp(rdram + offset, from, RD_PAGE_SIZE) != 0)
    {
        memcpy(rdram + offset, from, RD_PAGE_SIZE);
        changed[(*count)++] = page;
    }
}

int rollback_delta_load(unsigned char* rdram, const unsigned char* token, uint16_t* changed)
{
    uint32_t frame;
    int index;
    int written;
    int count = 0;
    int i;
    int j;
    memcpy(&frame, token + sizeof(uint32_t), sizeof(frame));
    index = rd_find(token, (int)frame);
    if (index < 0)
        return -1;

    written = mem_base_rdram_written_pages(g_mem_base, l_rd.written, 1);
    memset(l_rd.mark, 0, sizeof(l_rd.mark));
    for (i = index + 1; i < l_rd.count; ++i)
    {
        const struct rd_record* record = rd_record(i);
        for (j = 0; j < record->count; ++j)
        {
            const uint16_t page = record->entries[j].page;
            const unsigned char* from = rd_slot_data(record->entries[j].slot);
            if (l_rd.mark[page])
                continue;
            l_rd.mark[page] = 1;
            rd_restore_page(rdram, page, from, changed, &count);
            memcpy(l_rd.shadow + (size_t)page * RD_PAGE_SIZE, from, RD_PAGE_SIZE);
        }
    }
    /* Pages written since the newest save still have that save's contents in
     * the shadow, and nothing wrote them between the two saves. */
    if (written >= 0)
    {
        for (i = 0; i < written; ++i)
        {
            const uint16_t page = l_rd.written[i];
            if (!l_rd.mark[page])
            {
                l_rd.mark[page] = 1;
                rd_restore_page(rdram, page, l_rd.shadow + (size_t)page * RD_PAGE_SIZE, changed, &count);
            }
        }
    }
    else
    {
        DebugMessage(M64MSG_WARNING, "Rollback delta load: RDRAM write tracking failed, comparing all pages");
        for (i = 0; i < RD_PAGES; ++i)
            if (!l_rd.mark[i])
                rd_restore_page(rdram, (uint16_t)i, l_rd.shadow + (size_t)i * RD_PAGE_SIZE, changed, &count);
    }
    while (l_rd.count > index + 1)
    {
        rd_release(rd_record(l_rd.count - 1));
        l_rd.count--;
    }
    /* the copies above belong to the loaded state */
    mem_base_rdram_reset_written(g_mem_base);

    if (l_rd.verify && memcmp(rdram, l_rd.shadow, RDRAM_MAX_SIZE) != 0)
    {
        DebugMessage(M64MSG_ERROR, "Rollback delta check: RDRAM after a load differs from its saved copy");
        l_rd.synced = 0;
        return -1;
    }
    return count;
}
