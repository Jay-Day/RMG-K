/* mupen64plus-input-raphnetraw
 *
 * Copyright (C) 2016-2017 Raphael Assenat
 *
 * An input plugin that lets the game under emulation communicate with
 * the controllers directly using the direct controller communication
 * feature of raphnet V3 adapters[1].
 *
 * [1] http://www.raphnet.net/electronique/gcn64_usb_adapter_gen3/index_en.php
 *
 *   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; either version 2 of the License, or
 *   (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the
 *   Free Software Foundation, Inc.,
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

/*
 * plugin_back.c : Plugin back code (in contrast to the "front" emulator interface
 *
 * Revision history:
 * 	28 Nov 2016 : Initial version
 * 	 1 Dec 2016 : Switch to block IO api
 *
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>
#include "polling_health.h"
#include "direct_hint_timing.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#include "plugin_back.h"
#include "gcn64.h"
#include "gcn64lib.h"
#include "version.h"
#include "hexdump.h"

#undef ENABLE_TIMING

#ifdef ENABLE_TIMING
#include <sys/time.h>

#if defined(__MINGW32__) || defined(__MINGW64__)
#error Timing not supported under Windows
#endif
#endif

#undef TIME_RAW_IO
#undef TIME_COMMAND_TO_READ

#undef TRACE_BLOCK_IO
// Filter
#define EXTENSION_RW_ONLY 0

#define MAX_ADAPTERS	4
#define MAX_CHANNELS	4

static void nodebug(int l, const char *m, ...) { }

static pb_debugFunc DebugMessage = nodebug;



#define MAX_OPS	64

struct adapter {
	gcn64_hdl_t handle;
	struct gcn64_info inf;
	struct blockio_op biops[MAX_OPS];
	int n_ops;
};

static int g_n_adapters = 0;
struct adapter g_adapters[MAX_ADAPTERS] = { };

struct rawChannel {
	struct adapter *adapter;
	int chn;
};

/* Multiple adapters are supported, some are single player, others
 * two-player. As they are discovered during scan, their
 * channels (corresponding to physical controller ports) are added
 * to this table. Then, when plugin_front() calls functions in this
 * files with a specified channel, the channel is the index in this
 * table.
 */
static struct rawChannel g_channels[MAX_CHANNELS] = { };
static int g_n_channels = 0;
static atomic_uint g_cached_keys[MAX_CHANNELS];
static atomic_int g_cached_mode[MAX_CHANNELS];
static atomic_llong g_sample_time[MAX_CHANNELS];
static raphnet_polling_health g_health[MAX_CHANNELS]; /* protected by g_io_mutex */
static atomic_int g_rom_active;
/* One direct hint source per 1v1 session. The USB lock protects the timing
 * history and statistics. The worker can inspect its deadlines before trying
 * the lock, then validates them again immediately before starting a probe. */
static atomic_int g_direct_hint_channel = -1;
static struct direct_read_history g_direct_history[MAX_CHANNELS];
static struct direct_probe_stats g_direct_stats;
static atomic_llong g_direct_deadline_us[MAX_CHANNELS];
static atomic_llong g_direct_retry_us;
/* The foreground must never wait for the sampling worker to arm an optional hint. */
static atomic_flag g_hint_lock = ATOMIC_FLAG_INIT;
static struct button_hint_request {
    int channel;
    uint64_t ticket;
    unsigned int buttons;
    int64_t armed_us;
    pb_hint_callback publish;
    pb_pad_sample_callback sample;
} g_hint_request;
static int g_monitor_paused;
static raphnet_polling_mode g_polling_mode = RAPHNET_POLLING_AUTOMATIC; /* changed with worker stopped */
static int64_t g_last_probe[MAX_CHANNELS];
static int64_t g_last_reopen[MAX_ADAPTERS];
static atomic_int g_transport_failed[MAX_ADAPTERS];
static atomic_int g_health_status;
static void (*g_health_callback)(int) = NULL; /* set only with worker stopped */
static atomic_int g_getKeys_polling = 0;
/* Keep the cached worker from repeatedly reacquiring the USB lock while an
 * emulation-thread read is waiting (Automatic may mix cached and raw ports). */
static atomic_int g_game_io_pending = 0;
static int g_getKeys_thread_running = 0;
static int g_threading_initialized = 0;

/* Cached polling timing. Rollback netplay's controller read can wait for an
 * exchange that is about to land (pb_getSchedule): the worker publishes when
 * each channel's exchange started, how long exchanges usually take and the
 * usual time between their results. Every exchange also goes into histograms
 * logged at ROM close, which show how steady a slow USB port is. */
#define PB_EXCHANGE_HISTORY 64
#define PB_HIST_BUCKETS 200 /* 100 us each; the last one also takes longer exchanges */
#define PB_HIST_POLLS 17
struct exchange_stats {
    int64_t lengths[PB_EXCHANGE_HISTORY];
    int64_t gaps[PB_EXCHANGE_HISTORY];
    unsigned char late[PB_EXCHANGE_HISTORY];
    int count, next, late_count;
    int64_t last_end, max_length;
    unsigned int exchanges;
    unsigned int hist_length[PB_HIST_BUCKETS], hist_send[PB_HIST_BUCKETS], hist_answer[PB_HIST_BUCKETS];
    unsigned int hist_polls[PB_HIST_POLLS];
};
static struct exchange_stats g_exchange[MAX_CHANNELS]; /* worker only, or with it stopped */
static atomic_llong g_exchange_start_us[MAX_CHANNELS]; /* 0 when none is in flight */
static atomic_llong g_exchange_end_us[MAX_CHANNELS];   /* the last result */
static atomic_int g_exchange_length_us[MAX_CHANNELS];  /* median exchange */
static atomic_int g_exchange_gap_us[MAX_CHANNELS];     /* median time between results */
static atomic_int g_exchange_margin_us[MAX_CHANNELS];
static atomic_int g_exchange_steady[MAX_CHANNELS];

/* RMG-K: the Rumble Pak motor of a controller whose pak the game doesn't
 * reach itself (pb_setRumble). What each channel's pak was found to be, when,
 * and the motor state last sent: under g_io_mutex. What the game last asked
 * of a cached channel's motor, for the worker to send (-1: nothing new). */
enum { PB_PAK_UNKNOWN = 0, PB_PAK_RUMBLE = 1, PB_PAK_OTHER = -1 };
static int g_rumble_pak[MAX_CHANNELS];
static int64_t g_rumble_checked_us[MAX_CHANNELS];
static int g_rumble_sent[MAX_CHANNELS];
static atomic_int g_rumble_want[MAX_CHANNELS];

/* A direct channel's motor request goes from the worker too, in steps of one
 * exchange (one pak check at most) between the game's own reads, so the
 * emulation thread never waits on it and its reads don't wait either
 * (pb_stepDirectRumble). Step state: worker only. */
enum {
    PB_MOTOR_STATUS_US = 1500,   /* a status read: ~1 ms */
    PB_MOTOR_WRITE_US = 3000,    /* a motor write: ~2.4 ms */
    PB_MOTOR_CHECK_US = 10000,   /* a pak check: up to three exchanges, ~9 ms */
    PB_MOTOR_GUARD_US = 1500,    /* kept free before the game's next read */
    PB_MOTOR_LATE_US = 250000,   /* a request this old goes at the next chance */
    PB_READ_BURST_US = 1000,     /* a read this soon after another is the same frame's */
    PB_READ_GAP_DEFAULT_US = 15000
};
static int g_motor_stage[MAX_CHANNELS];       /* 0: status read next, 1: check or write next */
static int64_t g_motor_status_us[MAX_CHANNELS];
static int64_t g_motor_pending_us[MAX_CHANNELS];
static int g_motor_retry[MAX_CHANNELS];
/* When the game's reads of direct channels come (pb_getKeys): the first read
 * of the latest frame's, the end of the latest, and the shortest recent time
 * between frames' reads (0 until known). Written under the I/O lock. */
#define PB_READ_GAPS 8
static int64_t g_read_gaps[PB_READ_GAPS];
static unsigned int g_read_gap_next, g_read_gap_count;
static atomic_llong g_read_burst_us;
static atomic_llong g_read_end_us;
static atomic_llong g_read_gap_us;
/* For the log: the worker's motor steps, and the game reads that waited on
 * one (and the longest wait). Steps' times are the worker's; the rest under
 * the I/O lock. */
static atomic_llong g_motor_step_start_us, g_motor_step_end_us;
static unsigned int g_motor_steps, g_motor_late, g_motor_waits;
static int64_t g_motor_max_wait_us;
/* A motor step's log lines go out once it has let go of the I/O lock (the
 * frontend's log can take many milliseconds): while g_io_log_deferred is set
 * (the worker, under the lock) pb_ioLog keeps them for pb_flushIoLog. */
#define PB_IO_LOG_LINES 3
static char g_io_log[PB_IO_LOG_LINES][192];
static int g_io_log_lines, g_io_log_deferred;

/* For the log, under g_io_mutex: why the last pak exchange failed, the last
 * pak check answer and motor outcome logged for each channel (logged again
 * only when they change), and this game's motor writes. */
enum { PB_RUMBLE_SENT = 1, PB_RUMBLE_NOT_TAKEN, PB_RUMBLE_NO_PAK, PB_RUMBLE_NOT_RUMBLE };
static char g_pak_error[64];
static char g_check_logged[MAX_CHANNELS][96];
static int g_rumble_logged[MAX_CHANNELS];
static unsigned int g_motor_sent[MAX_CHANNELS], g_motor_on[MAX_CHANNELS], g_motor_not_taken[MAX_CHANNELS],
    g_motor_not_sent[MAX_CHANNELS];

/* A channel's own pak traffic from the game this game (direct polling), for
 * the log at its end. Emulation thread only. */
struct pak_traffic {
    unsigned int status_reads, status_changes, reads, writes, checks, motor_on, motor_off, bad_crc;
    int last_status;
};
static struct pak_traffic g_traffic[MAX_CHANNELS];

/* RMG-K: what each channel's controller has plugged in, for the pak an online
 * match gives its player (pb_getSeenPak). The worker looks while no game runs
 * (pb_watchPaks): the controller's pak status every half second, and what the
 * pak is when that changes, after a game or a rescan. The answer: atomic; the
 * rest worker only (or with it stopped). */
enum { PB_SEEN_UNKNOWN = -1, PB_SEEN_NONE = 0, PB_SEEN_OTHER = 1, PB_SEEN_RUMBLE = 2 };
enum { PB_SEEN_STATUS_US = 500000, PB_SEEN_RETRY_US = 20000, PB_SEEN_TRIES = 4 };
static atomic_int g_seen_pak[MAX_CHANNELS];
static int g_seen_recheck[MAX_CHANNELS];
static int g_seen_tries[MAX_CHANNELS];
static int g_seen_status[MAX_CHANNELS];
static int64_t g_seen_status_us[MAX_CHANNELS];
static char g_seen_logged[MAX_CHANNELS][112];
/* A cached channel whose controller has another pak than a Rumble Pak (a
 * Controller Pak) when the game starts: its button reads still come from the
 * cache, and the game's pak commands go to the pak as a direct channel's do.
 * Set with the worker stopped, before the game. */
static int g_cached_raw[MAX_CHANNELS];

static int pb_commandIsValid(int Control, unsigned char *Command);
static int pb_pakStatus(struct rawChannel *raw);
static int pb_watchPaks(int64_t now);
static void pb_logGameTraffic(void);
static void pb_resetRumble(void);
static int pb_applyRumbleWants(int64_t now);
static void pb_stopRumble(void);

static void pb_threadingInit(void);
static void pb_threadingShutdown(void);
static void pb_startGetKeysPolling(void);
static void pb_stopGetKeysPolling(void);
static void pb_mutexLockIo(void);
static void pb_mutexUnlockIo(void);
static int pb_scanControllersInternal(void);
static void pb_checkBeforeGame(void);
static int64_t pb_nowUs(void);
static void pb_publishHealth(void);
static void pb_recordSample(int control, int valid, unsigned int keys, int64_t elapsed, int64_t now);

int pb_init(pb_debugFunc debugFn)
{
	DebugMessage = debugFn;
    g_n_channels = g_n_adapters = 0;
    g_monitor_paused = 0;
    g_polling_mode = RAPHNET_POLLING_AUTOMATIC;
    atomic_store(&g_rom_active, 0);
    atomic_store(&g_game_io_pending, 0);
    atomic_store(&g_health_status, 0);
    memset(g_channels, 0, sizeof(g_channels));
    memset(g_adapters, 0, sizeof(g_adapters));
    memset(g_health, 0, sizeof(g_health));
    pb_resetRumble();
    for (int i = 0; i < MAX_CHANNELS; ++i) {
        atomic_store(&g_seen_pak[i], PB_SEEN_UNKNOWN);
        g_seen_recheck[i] = 1;
        g_seen_tries[i] = 0;
        g_seen_status[i] = -1;
        g_seen_status_us[i] = 0;
        g_seen_logged[i][0] = 0;
        g_cached_raw[i] = 0;
    }
	pb_threadingInit();
	gcn64_init(1);
	pb_startGetKeysPolling();
	return 0;
}

static void pb_closeAdapters(void)
{
	int i;

	for (i=0; i<g_n_adapters; i++) {
		if (g_adapters[i].handle) {
			/* RomClosed() should have done this, but just
			   in case it is not always called, do this again here. */
			gcn64lib_suspendPolling(g_adapters[i].handle, 0);
			gcn64_closeDevice(g_adapters[i].handle);
			g_adapters[i].handle = NULL;
		}
	}

}

int pb_shutdown(void)
{
	pb_stopGetKeysPolling();
	pb_closeAdapters();
	pb_threadingShutdown();
	g_health_callback = NULL;
	gcn64_shutdown();

	return 0;
}

static void pb_resetDirectHintTiming(void)
{
    atomic_store(&g_direct_hint_channel, -1);
    memset(g_direct_history, 0, sizeof(g_direct_history));
    memset(&g_direct_stats, 0, sizeof(g_direct_stats));
    for (int i = 0; i < MAX_CHANNELS; ++i) atomic_store(&g_direct_deadline_us[i], 0);
    atomic_store(&g_direct_retry_us, 0);
}

/* With the worker stopped. */
static void pb_resetExchangeTiming(void)
{
    memset(g_exchange, 0, sizeof(g_exchange));
    for (int i = 0; i < MAX_CHANNELS; ++i) {
        atomic_store(&g_exchange_start_us[i], 0);
        atomic_store(&g_exchange_end_us[i], 0);
        atomic_store(&g_exchange_length_us[i], 0);
        atomic_store(&g_exchange_gap_us[i], 0);
        atomic_store(&g_exchange_margin_us[i], 0);
        atomic_store(&g_exchange_steady[i], 0);
    }
}

static int pb_compareInt64(const void *a, const void *b)
{
    const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

static void pb_histAdd(unsigned int *hist, int buckets, int64_t value)
{
    const int64_t bucket = value < 0 ? 0 : value;
    ++hist[bucket >= buckets ? buckets - 1 : (int)bucket];
}

/* The value at a quantile, as its bucket's middle. */
static int pb_histQuantile(const unsigned int *hist, int buckets, unsigned int total, double q, int scale)
{
    unsigned int sum = 0;
    for (int i = 0; i < buckets; ++i) {
        sum += hist[i];
        if (sum > 0 && sum >= q * total) return i * scale + scale / 2;
    }
    return (buckets - 1) * scale + scale / 2;
}

/* Worker: a cached exchange on this channel finished. Publishes the result's
 * end before clearing the start, so a reader that sees no exchange in flight
 * also sees its result. */
static void pb_recordExchange(int control, int valid, int64_t start, int64_t end, gcn64_hdl_t handle)
{
    struct exchange_stats *s = &g_exchange[control];
    int64_t send_us = 0, answer_us = 0, sorted[PB_EXCHANGE_HISTORY];
    int polls = 0, gaps = 0;
    const int64_t length = end - start;
    if (!valid) {
        atomic_store(&g_exchange_start_us[control], 0);
        return;
    }
    atomic_store(&g_exchange_end_us[control], end);
    atomic_store(&g_exchange_start_us[control], 0);

    gcn64_lastExchangeTiming(handle, &send_us, &answer_us, &polls);
    ++s->exchanges;
    if (length > s->max_length) s->max_length = length;
    pb_histAdd(s->hist_length, PB_HIST_BUCKETS, length / 100);
    pb_histAdd(s->hist_send, PB_HIST_BUCKETS, send_us / 100);
    pb_histAdd(s->hist_answer, PB_HIST_BUCKETS, answer_us / 100);
    pb_histAdd(s->hist_polls, PB_HIST_POLLS, polls);

    /* Late: past the due time and margin published before it finished. */
    const int published_length = atomic_load(&g_exchange_length_us[control]);
    const int late = published_length > 0 &&
        length > (int64_t)published_length + atomic_load(&g_exchange_margin_us[control]);
    if (s->count == PB_EXCHANGE_HISTORY) s->late_count -= s->late[s->next];
    s->late[s->next] = (unsigned char)late;
    s->late_count += late;
    s->lengths[s->next] = length;
    s->gaps[s->next] = s->last_end ? end - s->last_end : 0;
    s->last_end = end;
    s->next = (s->next + 1) % PB_EXCHANGE_HISTORY;
    if (s->count < PB_EXCHANGE_HISTORY) ++s->count;

    memcpy(sorted, s->lengths, sizeof(int64_t) * (size_t)s->count);
    qsort(sorted, (size_t)s->count, sizeof(int64_t), pb_compareInt64);
    const int64_t median = sorted[s->count / 2];
    const int64_t p90 = sorted[s->count * 9 / 10];
    for (int i = 0; i < s->count; ++i)
        if (s->gaps[i] > 0) sorted[gaps++] = s->gaps[i];
    qsort(sorted, (size_t)gaps, sizeof(int64_t), pb_compareInt64);
    atomic_store(&g_exchange_length_us[control], (int)median);
    atomic_store(&g_exchange_gap_us[control], gaps ? (int)sorted[gaps / 2] : 0);
    atomic_store(&g_exchange_margin_us[control], (int)(p90 - median) + 100);
    /* Steady: enough exchanges, and at most one in five past its due time and margin. */
    atomic_store(&g_exchange_steady[control], s->count >= 32 && gaps >= 16 && s->late_count * 5 <= s->count);
}

/* ROM close, with the worker stopped: how steady the cached exchanges were and
 * how the wait before the first poll did. A tester on a slow USB port can send
 * these lines. */
static void pb_logExchangeTiming(void)
{
    for (int i = 0; i < MAX_CHANNELS; ++i) {
        const struct exchange_stats *s = &g_exchange[i];
        unsigned int polls_max = 0;
        if (!s->exchanges) continue;
        for (int p = 0; p < PB_HIST_POLLS; ++p)
            if (s->hist_polls[p]) polls_max = (unsigned int)p;
        DebugMessage(PB_MSG_INFO, "Raphnet cached exchanges channel %d: count=%u exchange_us p5/p50/p95/max=%d/%d/%d/%lld "
            "send_us p50/p95=%d/%d answer_us p50/p95=%d/%d answer_polls p50/max=%d/%u (100 us buckets)",
            i + 1, s->exchanges,
            pb_histQuantile(s->hist_length, PB_HIST_BUCKETS, s->exchanges, 0.05, 100),
            pb_histQuantile(s->hist_length, PB_HIST_BUCKETS, s->exchanges, 0.50, 100),
            pb_histQuantile(s->hist_length, PB_HIST_BUCKETS, s->exchanges, 0.95, 100),
            (long long)s->max_length,
            pb_histQuantile(s->hist_send, PB_HIST_BUCKETS, s->exchanges, 0.50, 100),
            pb_histQuantile(s->hist_send, PB_HIST_BUCKETS, s->exchanges, 0.95, 100),
            pb_histQuantile(s->hist_answer, PB_HIST_BUCKETS, s->exchanges, 0.50, 100),
            pb_histQuantile(s->hist_answer, PB_HIST_BUCKETS, s->exchanges, 0.95, 100),
            pb_histQuantile(s->hist_polls, PB_HIST_POLLS, s->exchanges, 0.50, 2) / 2, polls_max);
    }
    /* Every status/read exchange, direct or cached: how often the wait before
     * the first poll was used, and how often that poll still found no answer. */
    for (int i = 0; i < g_n_adapters; ++i) {
        unsigned int requests, waited, empty;
        int wait_us;
        if (!g_adapters[i].handle) continue;
        gcn64_answerWaitStats(g_adapters[i].handle, &requests, &waited, &empty, &wait_us, 1);
        if (!requests) continue;
        DebugMessage(PB_MSG_INFO, "Raphnet adapter %d answer wait: exchanges=%u waited=%u first_get_empty=%u (%.1f%%) wait_us=%d",
            i + 1, requests, waited, empty, 100.0 * empty / requests, wait_us);
    }
}

int pb_getSchedule(int channel, int *interval_us, int *due_in_us, int *margin_us)
{
    *interval_us = *due_in_us = *margin_us = 0;
    /* Direct reads talk to the controller at the read itself: nothing to wait for. */
    if (channel < 0 || channel >= g_n_channels || !atomic_load(&g_rom_active) ||
        !atomic_load(&g_cached_mode[channel]))
        return 0;
    const int length = atomic_load(&g_exchange_length_us[channel]);
    const int gap = atomic_load(&g_exchange_gap_us[channel]);
    if (!length || !gap) return 0;
    const int64_t now = pb_nowUs();
    /* In flight: its result is due one usual exchange after it started.
     * Between exchanges: one usual gap after the last result. */
    const int64_t start = atomic_load(&g_exchange_start_us[channel]);
    const int64_t due = start ? start + length : atomic_load(&g_exchange_end_us[channel]) + gap;
    const int64_t due_in = due - now;
    *interval_us = gap;
    *due_in_us = (int)(due_in < -1000000 ? -1000000 : due_in > 1000000 ? 1000000 : due_in);
    *margin_us = atomic_load(&g_exchange_margin_us[channel]);
    return atomic_load(&g_exchange_steady[channel]);
}

/* How long ago, in microseconds, the cached worker's newest result landed: the
 * controller's newest state. -1 for direct reads, which talk to the controller
 * at the read itself, and before any result. */
int pb_getStateAge(int channel)
{
    if (channel < 0 || channel >= g_n_channels || !atomic_load(&g_rom_active) ||
        !atomic_load(&g_cached_mode[channel]))
        return -1;
    const int64_t end = atomic_load(&g_exchange_end_us[channel]);
    if (!end) return -1;
    const int64_t age = pb_nowUs() - end;
    return age < 0 ? 0 : age > 1000000 ? -1 : (int)age;
}

/** Return the number of channels available. */
int pb_scanControllers(int pollingMode)
{
    pb_stopGetKeysPolling();
    pb_resetDirectHintTiming();
    pb_resetExchangeTiming();
    g_polling_mode = raphnet_polling_mode_from_int(pollingMode);
    // Run before controller initialization and rollback setup, with no worker
    // competing for USB. Reuse recent idle results where possible.
    atomic_store(&g_rom_active, 0);
    const int count = pb_scanControllersInternal();
    pb_checkBeforeGame();
    /* Automatic selects one of the explicit modes for the entire game. Mixing
     * a cached worker with direct reads on another (even empty) port makes
     * Automatic slower than forced Cached because both contend for USB. */
    int cached = g_polling_mode == RAPHNET_POLLING_CACHED;
    if (g_polling_mode == RAPHNET_POLLING_AUTOMATIC) {
        for (int i = 0; i < count; ++i)
            if (atomic_load(&g_cached_mode[i])) cached = 1;
    }
    for (int i = 0; i < count; ++i) atomic_store(&g_cached_mode[i], cached);
    memset(g_traffic, 0, sizeof(g_traffic));
    DebugMessage(PB_MSG_INFO, "Raphnet game polling: %s for all %d adapter channel(s)",
        cached ? "Cached" : "Default", count);
    for (int i = 0; i < count; ++i) {
        /* What the controller says about its pak (libultra's 0x01 pak in,
         * 0x02 none or pulled, 0x04 address CRC error) */
        char pak[48] = "";
        if (atomic_load(&g_sample_time[i])) {
            pb_mutexLockIo();
            const int status = pb_pakStatus(&g_channels[i]);
            pb_mutexUnlockIo();
            if (status < 0) snprintf(pak, sizeof(pak), ", no answer about its pak");
            else snprintf(pak, sizeof(pak), ", %s (status %02x)", (status & 0x01) ? "pak in" : "no pak", status);
        }
        DebugMessage(PB_MSG_INFO, "Raphnet channel %d: %s, %s%s (polling setting: %s)",
            i + 1, atomic_load(&g_cached_mode[i]) ? "cached" : "direct/raw",
            atomic_load(&g_sample_time[i]) ? "controller responding" : "no controller response", pak,
            g_polling_mode == RAPHNET_POLLING_AUTOMATIC ? "Automatic" :
                (g_polling_mode == RAPHNET_POLLING_CACHED ? "Cached" : "Default"));
    }
    // Both channel assignments and input mode stay fixed until RomClosed.
    atomic_store(&g_rom_active, 1);
    return count;
}

static int pb_scanControllersInternal(void)
{
	struct gcn64_list_ctx * lctx;
	int i, j;
	struct adapter *adap;
    struct {
        char path[PATH_MAXCHARS];
        int channel;
        raphnet_polling_health health;
        int seen_pak;
    } previous[MAX_CHANNELS];
    int previous_count = g_n_channels;
    /* each channel's pak as last seen, until the rescan is done */
    int seen[MAX_CHANNELS];
    for (i = 0; i < MAX_CHANNELS; ++i) seen[i] = PB_SEEN_UNKNOWN;
    for (i = 0; i < previous_count; ++i) {
        memcpy(previous[i].path, g_channels[i].adapter->inf.str_path, PATH_MAXCHARS);
        previous[i].channel = g_channels[i].chn;
        previous[i].health = g_health[i];
        previous[i].seen_pak = atomic_load(&g_seen_pak[i]);
    }

	lctx = gcn64_allocListCtx();
	if (!lctx) {
		DebugMessage(PB_MSG_ERROR, "Could not allocate gcn64 list context");
		return 0;
	}

	/* This may be called many times in the plugin's lifetime. For instance, each
	 * time a new game is selected from the PJ64 menu. Freeing previously found
	 * adapters here and creating a new list makes it possible to disconnect/replace
	 * USB adapters without having to restart PJ64. */
	pb_closeAdapters();
    g_n_channels = 0;
    g_n_adapters = 0;
    memset(g_adapters, 0, sizeof(g_adapters));
    memset(g_channels, 0, sizeof(g_channels));
    memset(g_health, 0, sizeof(g_health));
    memset(g_last_probe, 0, sizeof(g_last_probe));
    memset(g_last_reopen, 0, sizeof(g_last_reopen));
    pb_resetRumble();
    for (i = 0; i < MAX_ADAPTERS; ++i) atomic_store(&g_transport_failed[i], 0);
    for (i = 0; i < MAX_CHANNELS; ++i) {
        atomic_store(&g_cached_keys[i], 0);
        atomic_store(&g_cached_mode[i], 0);
        atomic_store(&g_sample_time[i], 0);
        /* what a channel had stays known across the rescan (seen), and is
         * looked at again */
        g_seen_recheck[i] = 1;
        g_seen_tries[i] = 0;
        g_seen_status[i] = -1;
        g_seen_status_us[i] = 0;
        g_cached_raw[i] = 0;
    }

	/* Pass 1: Fill g_adapters[] with the adapters present on the system. */
	g_n_adapters = 0;
	adap = &g_adapters[g_n_adapters];
	while (gcn64_listDevices(&adap->inf, lctx)) {

		adap->handle = gcn64_openDevice(&adap->inf);
		if (!adap->handle) {
			DebugMessage(PB_MSG_ERROR, "Could not open gcn64 device serial '%ls'. Skipping it.", adap->inf.str_serial);
			continue;
		}

		DebugMessage(PB_MSG_INFO, "Found USB device 0x%04x:0x%04x serial '%ls' name '%ls'",
						adap->inf.usb_vid, adap->inf.usb_pid, adap->inf.str_serial, adap->inf.str_prodname);
		DebugMessage(PB_MSG_INFO, "Adapter supports %d raw channel(s)", adap->inf.caps.n_raw_channels);

        if (gcn64lib_suspendPolling(adap->handle, 1) != 0) {
            gcn64_closeDevice(adap->handle);
            adap->handle = NULL;
            continue;
        }
		g_n_adapters++;
		if (g_n_adapters >= MAX_ADAPTERS)
			break;

		adap = &g_adapters[g_n_adapters];
	}
	gcn64_freeListCtx(lctx);

	/* Pass 2: Fill the g_channel[] array with the available raw channels.
	 * For instance, if there are adapters A, B and C (where A and C are single-player
	 * and B is dual-player), we get this:
	 *
	 * [0] = Adapter A, raw channel 0
	 * [1] = Adapter B, raw channel 0
	 * [2] = Adapter B, raw channel 1
	 * [3] = Adapter C, raw channel 0
	 *
	 * */
	for (i=0; i<g_n_adapters; i++) {
		struct adapter *adap = &g_adapters[i];

		if (adap->inf.caps.n_raw_channels <= 0)
			continue;

		for (j=0; j<adap->inf.caps.n_raw_channels; j++) {
			if (g_n_channels >= MAX_CHANNELS) {
				goto done;
			}
			g_channels[g_n_channels].adapter = adap;
			g_channels[g_n_channels].chn = j;
			DebugMessage(PB_MSG_INFO, "Channel %d: Adapter '%ls' raw channel %d", g_n_channels, adap->inf.str_serial, j);
            for (int k = 0; k < previous_count; ++k) {
                if (previous[k].channel == j && strcmp(previous[k].path, adap->inf.str_path) == 0) {
                    g_health[g_n_channels] = previous[k].health;
                    seen[g_n_channels] = previous[k].seen_pak;
                    break;
                }
            }
            atomic_store(&g_cached_mode[g_n_channels],
                raphnet_polling_uses_cache(g_polling_mode, g_health[g_n_channels].cached));
			g_n_channels++;
		}
	}

done:
    for (i = 0; i < MAX_CHANNELS; ++i) atomic_store(&g_seen_pak[i], seen[i]);
	return g_n_channels;
}

int pb_usesRawData(int control)
{
    /* Capabilities are declared after the pre-game decision and remain fixed
     * throughout the ROM: cached GetKeys has no Pak; direct raw I/O supports it. */
    return control >= 0 && control < g_n_channels && !atomic_load(&g_cached_mode[control]);
}

void pb_armButtonHint(int channel, uint64_t ticket, unsigned int buttons, pb_hint_callback publish,
                      pb_pad_sample_callback sample)
{
    if (atomic_flag_test_and_set(&g_hint_lock)) return;
    atomic_store(&g_direct_hint_channel, (publish || sample) && pb_usesRawData(channel) ? channel : -1);
    g_hint_request = (struct button_hint_request){channel, ticket, buttons, pb_nowUs(), publish, sample};
    atomic_flag_clear(&g_hint_lock);
}

int pb_romOpen(void)
{
    atomic_store(&g_rom_active, 1);
    pb_startGetKeysPolling();
    return g_getKeys_thread_running ? 0 : -1;
}

int pb_romClosed(void)
{
    pb_stopGetKeysPolling();
    pb_stopRumble();
    pb_logGameTraffic();
    pb_logExchangeTiming();
    pb_resetExchangeTiming();
    pb_armButtonHint(-1, 0, 0, NULL, NULL);
    pb_resetDirectHintTiming();
    /* a pak may have been swapped during the game: looked at again */
    for (int i = 0; i < MAX_CHANNELS; ++i) {
        g_seen_recheck[i] = 1;
        g_seen_tries[i] = 0;
        g_cached_raw[i] = 0;
    }
    atomic_store(&g_rom_active, 0);
    pb_startGetKeysPolling();
    return 0;
}

void pb_pauseMonitoring(int pause)
{
    if (atomic_load(&g_rom_active)) return;
    pb_stopGetKeysPolling();
    g_monitor_paused = pause;
    if (pause) pb_closeAdapters();
    else pb_startGetKeysPolling();
}

void pb_setHealthCallback(void (*callback)(int))
{
    pb_stopGetKeysPolling();
    g_health_callback = callback;
    if (callback) callback(atomic_load(&g_health_status));
    if (!g_monitor_paused) pb_startGetKeysPolling();
}

#if defined(_WIN32)
static CRITICAL_SECTION g_io_mutex;
static HANDLE g_getKeys_thread = NULL;
#define PB_THREAD_RETURN DWORD WINAPI
#else
static pthread_mutex_t g_io_mutex;
static pthread_t g_getKeys_thread;
#define PB_THREAD_RETURN void *
#endif

static void pb_threadingInit(void)
{
	if (g_threading_initialized) {
		return;
	}

#if defined(_WIN32)
	InitializeCriticalSection(&g_io_mutex);
#else
	pthread_mutex_init(&g_io_mutex, NULL);
#endif
	g_threading_initialized = 1;
}

static void pb_threadingShutdown(void)
{
	if (!g_threading_initialized) {
		return;
	}

	pb_stopGetKeysPolling();

#if defined(_WIN32)
	DeleteCriticalSection(&g_io_mutex);
#else
	pthread_mutex_destroy(&g_io_mutex);
#endif
	g_threading_initialized = 0;
}

static void pb_mutexLockIo(void)
{
	pb_threadingInit(); // safety
	
#if defined(_WIN32)
	EnterCriticalSection(&g_io_mutex);
#else
	pthread_mutex_lock(&g_io_mutex);
#endif
}

static int pb_tryLockIo(void)
{
#if defined(_WIN32)
    return TryEnterCriticalSection(&g_io_mutex) != 0;
#else
    return pthread_mutex_trylock(&g_io_mutex) == 0;
#endif
}

static void pb_mutexUnlockIo(void)
{
#if defined(_WIN32)
	LeaveCriticalSection(&g_io_mutex);
#else
	pthread_mutex_unlock(&g_io_mutex);
#endif
}

static int64_t pb_nowUs(void)
{
#if defined(_WIN32)
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (now.QuadPart / frequency.QuadPart) * 1000000 +
        (now.QuadPart % frequency.QuadPart) * 1000000 / frequency.QuadPart;
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
#endif
}

static void pb_sleepMs(int ms)
{
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    usleep((unsigned int)ms * 1000);
#endif
}

static void pb_publishHealth(void)
{
    int status = 0;
    const int64_t now = pb_nowUs();
    for (int i = 0; i < g_n_channels; ++i) {
        const int64_t sample_time = atomic_load(&g_sample_time[i]);
        if ((sample_time && now - sample_time < 1000000) ||
            (!atomic_load(&g_rom_active) && g_health[i].last_valid_us && now - g_health[i].last_valid_us < 1000000))
            status |= 1 << (RAPHNET_HEALTH_PORT_SHIFT + i);
        if (sample_time && now - sample_time < 1000000) {
            // Report measured trouble, not a precautionary choice when a
            // bounded pre-game check did not produce enough evidence.
            if (g_health[i].cached) status |= RAPHNET_HEALTH_AUTO_CACHED;
            if (g_health[i].latency_warning) status |= RAPHNET_HEALTH_LATENCY_WARNING;
        }
    }
    if (atomic_exchange(&g_health_status, status) != status && g_health_callback)
        g_health_callback(status);
}

static void pb_recordSample(int control, int valid, unsigned int keys, int64_t elapsed, int64_t now)
{
    if (!atomic_load(&g_rom_active)) {
        raphnet_health_observe(&g_health[control], valid, elapsed, now);
        atomic_store(&g_cached_mode[control],
            raphnet_polling_uses_cache(g_polling_mode, g_health[control].cached));
    }
    atomic_store(&g_cached_keys[control], valid ? keys : 0);
    atomic_store(&g_sample_time[control], valid ? now : 0);
}

static void pb_recordOfficialRead(int control, int valid, int64_t requested, int64_t end)
{
    if (control != atomic_load(&g_direct_hint_channel)) return;
    const int64_t elapsed = end - requested;
    if (!g_direct_stats.official_reads) g_direct_stats.first_official_us = requested;
    g_direct_stats.last_official_us = end;
    ++g_direct_stats.official_reads;
    if (elapsed > RAPHNET_FAST_POLL_US) ++g_direct_stats.official_over_2ms;
    if (elapsed > g_direct_stats.max_official_us) g_direct_stats.max_official_us = elapsed;
    const int64_t deadline = direct_hint_deadline(&g_direct_history[control], valid, requested, end);
    if (deadline >= end + DIRECT_HINT_EARLIEST_US) ++g_direct_stats.qualified_reads;
    atomic_store(&g_direct_deadline_us[control], deadline);
}

/* A game request descheduled before touching the lock is not evidence of
 * contention. Only attribute overlap after an actual failed try-lock. */
static int64_t pb_lockGameIo(void)
{
    const int64_t requested = pb_nowUs();
    if (pb_tryLockIo()) return pb_nowUs();
    pb_mutexLockIo();
    const int64_t acquired = pb_nowUs();
    /* the part of the wait a worker motor step took */
    const int64_t step_start = atomic_load(&g_motor_step_start_us), step_end = atomic_load(&g_motor_step_end_us);
    const int64_t from = requested > step_start ? requested : step_start;
    const int64_t to = acquired < step_end ? acquired : step_end;
    if (step_start && to > from) {
        ++g_motor_waits;
        if (to - from > g_motor_max_wait_us) g_motor_max_wait_us = to - from;
    }
    if (atomic_load(&g_direct_hint_channel) >= 0) {
        direct_hint_game_wait(&g_direct_stats, requested, acquired);
        atomic_store(&g_direct_retry_us, g_direct_stats.next_probe_us);
    }
    return acquired;
}

/* A game read of a direct channel (pb_getKeys), for pb_motorStepFits. Under
 * the I/O lock. */
static void pb_noteGameRead(int64_t requested, int64_t end)
{
    const int64_t last_end = atomic_load(&g_read_end_us);
    if (!last_end || requested - last_end > PB_READ_BURST_US) {
        const int64_t burst = atomic_load(&g_read_burst_us);
        const int64_t gap = burst ? requested - burst : 0;
        if (gap > 0 && gap <= 100000) {
            g_read_gaps[g_read_gap_next] = gap;
            g_read_gap_next = (g_read_gap_next + 1) % PB_READ_GAPS;
            if (g_read_gap_count < PB_READ_GAPS) ++g_read_gap_count;
            int64_t shortest = g_read_gaps[0];
            for (unsigned int i = 1; i < g_read_gap_count; ++i)
                if (g_read_gaps[i] < shortest) shortest = g_read_gaps[i];
            atomic_store(&g_read_gap_us, g_read_gap_count >= 4 ? shortest : 0);
        } else {
            g_read_gap_count = g_read_gap_next = 0;
            atomic_store(&g_read_gap_us, 0);
        }
        atomic_store(&g_read_burst_us, requested);
    }
    atomic_store(&g_read_end_us, end);
}

/* Whether a worker motor step taking cost_us can start now without holding
 * up the game's next read of a direct channel: after the latest read, ending
 * well before the next is due. Any time when the game hasn't read lately. */
static int pb_motorStepFits(int64_t cost_us, int64_t now)
{
    if (atomic_load(&g_game_io_pending)) return 0;
    const int64_t end = atomic_load(&g_read_end_us);
    if (!end || now - end > 100000) return 1;
    const int64_t gap = atomic_load(&g_read_gap_us);
    return now >= end && now + cost_us + PB_MOTOR_GUARD_US <=
        atomic_load(&g_read_burst_us) + (gap ? gap : PB_READ_GAP_DEFAULT_US);
}

static int pb_probeFits(int control, int64_t armed, int64_t now)
{
    const int64_t sample = atomic_load(&g_sample_time[control]);
    return control == atomic_load(&g_direct_hint_channel) && sample > 0 && armed >= sample &&
        now - armed >= DIRECT_HINT_EARLIEST_US && now - armed <= DIRECT_HINT_LATEST_US &&
        now <= atomic_load(&g_direct_deadline_us[control]) &&
        now >= atomic_load(&g_direct_retry_us);
}

/* The scanner keeps both ports of a dual adapter adjacent. A pair of reads
 * fits in one block IO report. Older firmware uses blockIO's SI fallback. */
static int pb_isPair(int first)
{
    return first + 1 < g_n_channels && g_channels[first].adapter == g_channels[first + 1].adapter;
}

static int pb_pollGetKeys(int control, int count, unsigned int *keys, int64_t probe_armed_us, int64_t requested_us)
{
    unsigned char command = 1;
    struct blockio_op bio[2] = {0};
    unsigned char data[2][4] = {0};
    if (!keys || control < 0 || control >= g_n_channels ||
        (count != 1 && (count != 2 || !pb_isPair(control)))) return 0;
    struct rawChannel *channel = &g_channels[control];
    for (int j = 0; j < count; ++j) {
        keys[j] = 0;
        bio[j].chn = channel[j].chn;
        bio[j].tx_len = 1;
        bio[j].rx_len = 4;
        bio[j].tx_data = &command;
        bio[j].rx_data = data[j];
    }

    int64_t start;
    if (requested_us) {
        start = pb_lockGameIo();
    } else if (probe_armed_us) {
        if (!pb_tryLockIo()) return 0;
        start = pb_nowUs();
        if (atomic_load(&g_game_io_pending) || !pb_probeFits(control, probe_armed_us, start)) {
            pb_mutexUnlockIo();
            return 0;
        }
    } else {
        pb_mutexLockIo();
        start = pb_nowUs();
    }
    /* The cached worker's exchanges during a game are timed for pb_getSchedule. */
    const int timed = !requested_us && !probe_armed_us && atomic_load(&g_rom_active) &&
        atomic_load(&g_cached_mode[control]);
    if (timed)
        for (int j = 0; j < count; ++j) atomic_store(&g_exchange_start_us[control + j], start);
    const int res = gcn64lib_blockIO(channel->adapter->handle, bio, count);
    atomic_store(&g_transport_failed[channel->adapter - g_adapters], res != 0);
    const int64_t end = pb_nowUs();
    for (int j = 0; j < count; ++j) {
        const int valid = res == 0 && bio[j].rx_len == 4;
        if (valid) {
            const unsigned char *rx = data[j];
            keys[j] = (unsigned int)rx[0] | ((unsigned int)rx[1] << 8) |
                ((unsigned int)rx[2] << 16) | ((unsigned int)rx[3] << 24);
        }
        if (requested_us) pb_recordOfficialRead(control + j, valid, requested_us, end);
        pb_recordSample(control + j, valid, keys[j], end - start, end);
        if (timed) pb_recordExchange(control + j, valid, start, end, channel->adapter->handle);
    }
    /* one exchange, however many channels it read */
    if (requested_us) pb_noteGameRead(requested_us, end);
    const int valid = res == 0 && bio[0].rx_len == 4;
    if (probe_armed_us) {
        direct_hint_finished(&g_direct_stats, valid, start, end);
        atomic_store(&g_direct_retry_us, g_direct_stats.next_probe_us);
    }
    pb_mutexUnlockIo();
    return valid;
}

static int pb_pollGetKeysOnce(int control, unsigned int *keys)
{
    return pb_pollGetKeys(control, 1, keys, 0, 0);
}

static void pb_checkBeforeGame(void)
{
    const int64_t started = pb_nowUs();
    int pending[MAX_CHANNELS] = {0};
    int any_pending;
    // A successful response is required before treating a port as a controller
    // to test. Empty adapter ports must not delay startup or imply slow USB.
    for (int i = 0; i < g_n_channels; ++i) {
        unsigned int keys;
        pending[i] = pb_pollGetKeysOnce(i, &keys);
    }
    // An explicit choice needs no automatic classification delay. Measurements
    // still feed the warning independently of whether caching was overridden.
    if (g_polling_mode != RAPHNET_POLLING_AUTOMATIC) {
        pb_publishHealth();
        return;
    }
    do {
        any_pending = 0;
        const int64_t now = pb_nowUs();
        for (int i = 0; i < g_n_channels; ++i) {
            if (!pending[i]) continue;
            const raphnet_polling_health *health = &g_health[i];
            if (health->cached || (health->assessed_us > 0 && now - health->assessed_us <= 2000000)) {
                pending[i] = 0;
                continue;
            }
            any_pending = 1;
            unsigned int keys;
            pb_pollGetKeysOnce(i, &keys);
        }
        if (any_pending) pb_sleepMs(2);
        // Bound a faulty/intermittent adapter's startup delay. If a responding
        // controller remains unclassified, use caching for this game only; do
        // not label its port slow or persist an unsupported latency conclusion.
    } while (any_pending && pb_nowUs() - started < 5000000);
    for (int i = 0; i < g_n_channels; ++i) {
        if (pending[i] && atomic_load(&g_sample_time[i]) != 0)
            atomic_store(&g_cached_mode[i], 1);
    }
    pb_publishHealth();
}

/* Reopen failed adapters while idle. USB topology and mode stay fixed in-game. */
static void pb_reopenDisconnectedAdapters(int64_t now)
{
    for (int j = 0; j < g_n_adapters; ++j) {
        if (!atomic_load(&g_transport_failed[j]) || now - g_last_reopen[j] < 2000000) continue;
        g_last_reopen[j] = now;
        pb_mutexLockIo();
        struct adapter *adap = &g_adapters[j];
        if (adap->handle) gcn64_closeDevice(adap->handle);
        adap->handle = gcn64_openBy(&adap->inf,
            adap->inf.str_serial[0] ? GCN64_FLG_OPEN_BY_SERIAL : GCN64_FLG_OPEN_BY_PATH);
        if (adap->handle && gcn64lib_suspendPolling(adap->handle, 1) != 0) {
            gcn64_closeDevice(adap->handle);
            adap->handle = NULL;
        }
        pb_mutexUnlockIo();
        for (int c = 0; c < g_n_channels; ++c)
            if (g_channels[c].adapter == adap) g_seen_recheck[c] = 1;
    }
}

static int pb_idleNeedsRescan(void)
{
    struct gcn64_list_ctx *ctx = gcn64_allocListCtx();
    struct gcn64_info info;
    int count = 0, changed = 0;
    if (!ctx) return 0;
    while (gcn64_listDevices(&info, ctx) && count < MAX_ADAPTERS) {
        if (count >= g_n_adapters || !g_adapters[count].handle ||
            strcmp(info.str_path, g_adapters[count].inf.str_path) != 0) changed = 1;
        ++count;
    }
    gcn64_freeListCtx(ctx);
    return changed || count != g_n_adapters;
}

static PB_THREAD_RETURN pb_getKeysPollingThread(void *unused)
{
    int64_t last_scan = 0;
    uint64_t ticket = 0;
    unsigned int last_buttons = 0, revision = 0;
    int direct_probed = 0;
    /* Direct qualification is automatic. The override supplies an otherwise
     * identical control run for hardware timing comparisons. */
    const char *direct_option = getenv("RMGK_RAPHNET_DIRECT_HINTS");
    const int allow_direct_hints = !direct_option || strcmp(direct_option, "0") != 0;
#if defined(_WIN32)
    HANDLE hint_timer = NULL;
#endif
    (void)unused;
    while (atomic_load(&g_getKeys_polling)) {
        int polled = 0;
        const int active = atomic_load(&g_rom_active);
        const int64_t now = pb_nowUs();
        struct button_hint_request hint = {0};
        if (active && !atomic_flag_test_and_set(&g_hint_lock)) {
            hint = g_hint_request;
            atomic_flag_clear(&g_hint_lock);
        }
        const int armed = hint.publish || hint.sample;
        if (armed && hint.ticket != ticket) {
            ticket = hint.ticket;
            last_buttons = hint.buttons;
            revision = 0;
            direct_probed = 0;
        }
        if (!active && now - last_scan >= 2000000) {
            if (pb_idleNeedsRescan()) pb_scanControllersInternal();
            last_scan = now;
        }
        if (active && pb_applyRumbleWants(now)) polled = 1;
        for (int i = 0; i < g_n_channels && atomic_load(&g_getKeys_polling); ++i) {
            /* Sleep(0)/sched_yield does not hand the USB mutex to a waiting
             * thread. Stop submitting background reads until game I/O finishes.
             * At most the already-started USB read can delay the foreground. */
            if (atomic_load(&g_game_io_pending)) break;
            /* During a game, only the selected cached channels need a worker.
             * Detection and recovery decisions are reserved for idle time. */
            const int valid = atomic_load(&g_sample_time[i]) != 0;
            const int64_t age = now - hint.armed_us;
            const int eligible = active && armed && hint.channel == i &&
                valid && age >= 0 && age < 15000;
            const int direct = active && !atomic_load(&g_cached_mode[i]);
            if (direct) {
                /* One extra transaction on healthy direct adapters, early enough to
                 * leave most of the VI for the next official poll. Cached channels
                 * share their existing reads, even when USB takes 4-6 ms or longer. */
                if (!allow_direct_hints || !eligible || direct_probed || !pb_probeFits(i, hint.armed_us, now))
                    continue;
                direct_probed = 1;
            }
            const int64_t interval = !valid ? 250000 : (active ? 0 : 8000);
            if (now - g_last_probe[i] < interval) continue;
            g_last_probe[i] = now;
            const int pair = active && !direct && valid && pb_isPair(i) &&
                atomic_load(&g_sample_time[i + 1]) && atomic_load(&g_cached_mode[i + 1]);
            unsigned int samples[2];
            const int ok = pb_pollGetKeys(i, pair ? 2 : 1, samples, direct ? hint.armed_us : 0, 0);
            const int second = pair && hint.channel == i + 1;
            const int hinted = second ? armed && age >= 0 && age < 15000 && atomic_load(&g_sample_time[i + 1])
                                      : eligible && ok;
            if (pair) g_last_probe[++i] = now;
            if (hinted && revision < 8 && pb_nowUs() - hint.armed_us < 16000) {
                const unsigned int keys = samples[second];
                /* Same two button bytes, in the core's N64 wire order. */
                const unsigned int buttons = ((keys & 255) << 8) | ((keys >> 8) & 255);
                if (hint.sample) {
                    /* Same four bytes as rollback_sample_input_value: buttons, X, Y. */
                    const uint32_t pad = (buttons << 16) | (((keys >> 16) & 255u) << 8) | (keys >> 24);
                    hint.sample(ticket, pad);
                } else if (buttons != last_buttons) {
                    last_buttons = buttons;
                    hint.publish(ticket, buttons, ++revision);
                }
            }
            polled = 1;
        }
        if (!active && atomic_load(&g_getKeys_polling)) pb_watchPaks(pb_nowUs());
        if (!active) pb_reopenDisconnectedAdapters(now);
        pb_publishHealth();
#if defined(_WIN32)
        /* Sleep(2) can take a full Windows timer tick, missing the entire
         * direct-probe window. Use a worker-local timer only during a match
         * with an active request; never change the system timer resolution. */
        if (allow_direct_hints && !polled && active && armed && now - hint.armed_us < 30000 &&
            hint.channel >= 0 && hint.channel < g_n_channels &&
            !atomic_load(&g_cached_mode[hint.channel]) && now >= atomic_load(&g_direct_retry_us) &&
            atomic_load(&g_direct_deadline_us[hint.channel]) != 0) {
            if (!hint_timer)
                hint_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                    TIMER_MODIFY_STATE | SYNCHRONIZE);
            LARGE_INTEGER due;
            due.QuadPart = -20000; /* relative 2 ms, in 100 ns units */
            if (hint_timer && SetWaitableTimer(hint_timer, &due, 0, NULL, NULL, FALSE)) {
                WaitForSingleObject(hint_timer, INFINITE);
                continue;
            }
        }
#endif
        pb_sleepMs(polled && active ? 0 : 2);
    }
    if (atomic_load(&g_direct_hint_channel) >= 0) {
        pb_mutexLockIo();
        const struct direct_probe_stats stats = g_direct_stats;
        pb_mutexUnlockIo();
        DebugMessage(PB_MSG_INFO, "Raphnet direct hints: mode=%s official_reads=%u official_over_2ms=%u official_max_us=%lld "
            "qualified_reads=%u probes=%u incidents=%u slow=%u failed=%u overlaps=%u max_overlap_us=%lld elapsed_s=%.1f",
            allow_direct_hints ? "auto" : "off", stats.official_reads, stats.official_over_2ms,
            (long long)stats.max_official_us, stats.qualified_reads, stats.probes, stats.incidents, stats.slow,
            stats.failed, stats.overlaps, (long long)stats.max_overlap_us,
            (double)(stats.last_official_us - stats.first_official_us) / 1000000.0);
    }
#if defined(_WIN32)
    if (hint_timer) CloseHandle(hint_timer);
    return 0;
#else
    return NULL;
#endif
}

static void pb_startGetKeysPolling(void)
{
	pb_threadingInit(); // safety
	
	if (g_getKeys_thread_running) {
		return;
	}


	g_getKeys_polling = 1;

#if defined(_WIN32)
	g_getKeys_thread = CreateThread(NULL, 0, pb_getKeysPollingThread, NULL, 0, NULL);
	if (!g_getKeys_thread) {
		g_getKeys_polling = 0;
		DebugMessage(PB_MSG_ERROR, "Could not start GetKeys polling thread");
		return;
	}
#else
	if (pthread_create(&g_getKeys_thread, NULL, pb_getKeysPollingThread, NULL) != 0) {
		g_getKeys_polling = 0;
		DebugMessage(PB_MSG_ERROR, "Could not start GetKeys polling thread");
		return;
	}
#endif

	g_getKeys_thread_running = 1;
}

static void pb_stopGetKeysPolling(void)
{
	if (!g_getKeys_thread_running) {
		g_getKeys_polling = 0;
		return;
	}

	g_getKeys_polling = 0;

#if defined(_WIN32)
	WaitForSingleObject(g_getKeys_thread, INFINITE);
	CloseHandle(g_getKeys_thread);
	g_getKeys_thread = NULL;
#else
	pthread_join(g_getKeys_thread, NULL);
#endif

	g_getKeys_thread_running = 0;
}

#if defined(TIME_RAW_IO) || defined(TIME_COMMAND_TO_READ)
static void timing(int start, const char *label)
{
#ifdef ENABLE_TIMING
	static struct timeval tv_start;
	static int started = 0;
	struct timeval tv_now;

	if (start) {
		gettimeofday(&tv_start, NULL);
		started = 1;
		return;
	}

	if (started) {
		gettimeofday(&tv_now, NULL);
		printf("%s: %ld us\n", label, (tv_now.tv_sec - tv_start.tv_sec) * 1000000 + (tv_now.tv_usec - tv_start.tv_usec) );
		started = 0;
	}
#endif
}
#endif

#ifdef _DEBUG
static void debug_raw_commands_in(unsigned char *command, int channel_id)
{
	int tx_len = command[0];
	int rx_len = command[1] & 0x3F;
	int i;

	printf("chn %d: tx[%d] = {", channel_id, tx_len);
	for (i=0; i<tx_len; i++) {
		printf("0x%02x ", command[2+i]);
	}
	printf("}, expecting %d byte%c\n", rx_len, rx_len > 1 ? 's':' ');

}

static void debug_raw_commands_out(unsigned char *command, int channel_id)
{
	int result = command[1];
	int i;

	printf("chn %d: result: 0x%02x : ", channel_id, result);
	if (0 == (command[1] & 0xC0)) {
		for (i=0; i<result; i++) {
			printf("0x%02x ", command[2+i]);
		}
	} else {
		printf("error\n");
	}
	printf("\n");
}

#endif


int pb_controllerCommand(int Control, unsigned char *Command)
{
	/* RMG-K: the core's Rumble Pak in place of a cached channel's real one
	 * (pb_cachedPak) writes its motor here. A direct channel's commands, and
	 * those of a cached channel whose pak gets them (g_cached_raw), come here
	 * too, before ReadController sends them to the adapter. */
	if (Command != NULL && Control >= 0 && Control < g_n_channels && atomic_load(&g_cached_mode[Control]) &&
	    !g_cached_raw[Control] &&
	    (Command[0] & BIO_RXTX_MASK) == 35 && Command[2] == 0x03 && Command[3] == 0xC0) {
		pb_setRumble(Control, Command[5] != 0);
		return 0;
	}

	// I thought of sending requests to the adapter from here, reading
	// the results later in readController.
	//
	// But unlike what I expected, controllerCommand is NOT always called
	// before readController... Will investigate later.
#ifdef TIME_COMMAND_TO_READ
	timing(1, NULL);
#endif
	return 0;
}

/* The 5-bit CRC of a pak block address (address >> 5), as libultra's
 * __osContAddressCrc computes it. */
static unsigned char pb_pakAddressCrc(unsigned int block)
{
    unsigned int crc = 0, bit;
    int i;
    for (bit = 0x400; bit; bit >>= 1) {
        crc <<= 1;
        if (block & bit) {
            if (crc & 0x20) crc ^= 0x14;
            else crc++;
        } else if (crc & 0x20) {
            crc ^= 0x15;
        }
    }
    for (i = 0; i < 5; i++) {
        crc <<= 1;
        if (crc & 0x20) crc ^= 0x15;
    }
    return (unsigned char)(crc & 0x1f);
}

/* The data CRC a pak answers a read or write with (the core's pak_data_crc);
 * a controller without a pak answers with its complement. */
static unsigned char pb_pakDataCrc(const unsigned char *data)
{
    unsigned char crc = 0;
    int i, mask;
    for (i = 0; i <= 32; i++) {
        for (mask = 0x80; mask >= 1; mask >>= 1) {
            const unsigned char tap = (crc & 0x80) ? 0x85 : 0x00;
            crc <<= 1;
            if (i != 32 && (data[i] & mask)) crc |= 1;
            crc ^= tap;
        }
    }
    return crc;
}

static void pb_pakAddress(unsigned char *out, unsigned int address)
{
    out[0] = (unsigned char)(address >> 8);
    out[1] = (unsigned char)((address & 0xe0) | pb_pakAddressCrc(address >> 5));
}

/* For the log: a CRC a pak exchange came back with, against the right one. */
static void pb_pakCrcError(const char *what, unsigned char got, unsigned char want)
{
    snprintf(g_pak_error, sizeof(g_pak_error), "%s CRC %02x, want %02x%s", what, got, want,
             got == (unsigned char)~want ? ": no pak" : "");
}

/* One exchange: 32 bytes written to the pak at address when write isn't
 * NULL, then, when read isn't NULL, the same address read into it. 1 when a
 * pak took the write and sent the read (their data CRCs), else 0, with why
 * in g_pak_error. Caller holds the I/O lock. A request holds 63 bytes: a
 * write takes 38, a read 6. */
static int pb_pakExchange(struct rawChannel *raw, unsigned int address, const unsigned char *write, unsigned char *read)
{
    unsigned char wtx[35], wrx[1] = {0}, rtx[3], rrx[33] = {0};
    struct blockio_op bio[2];
    int n = 0, i;

    snprintf(g_pak_error, sizeof(g_pak_error), "no adapter");
    if (!raw->adapter || !raw->adapter->handle || (write == NULL && read == NULL)) return 0;
    if (write != NULL) {
        wtx[0] = 0x03; /* JCMD_PAK_WRITE */
        pb_pakAddress(wtx + 1, address);
        memcpy(wtx + 3, write, 32);
        bio[n++] = (struct blockio_op){ (unsigned char)raw->chn, 35, wtx, 1, wrx };
    }
    if (read != NULL) {
        rtx[0] = 0x02; /* JCMD_PAK_READ */
        pb_pakAddress(rtx + 1, address);
        bio[n++] = (struct blockio_op){ (unsigned char)raw->chn, 3, rtx, 33, rrx };
    }
    if (gcn64lib_blockIO(raw->adapter->handle, bio, n) != 0) {
        snprintf(g_pak_error, sizeof(g_pak_error), "USB request failed");
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (bio[i].rx_len & (BIO_RX_LEN_TIMEDOUT | BIO_RX_LEN_PARTIAL)) {
            snprintf(g_pak_error, sizeof(g_pak_error), "the controller did not answer");
            return 0;
        }
    }
    if (write != NULL && wrx[0] != pb_pakDataCrc(wtx + 3)) {
        pb_pakCrcError("write", wrx[0], pb_pakDataCrc(wtx + 3));
        return 0;
    }
    if (read != NULL) {
        if (rrx[32] != pb_pakDataCrc(rrx)) {
            pb_pakCrcError("read", rrx[32], pb_pakDataCrc(rrx));
            return 0;
        }
        memcpy(read, rrx, 32);
    }
    g_pak_error[0] = 0;
    return 1;
}

static int pb_pakFill(struct rawChannel *raw, unsigned int address, unsigned char fill, unsigned char *read)
{
    unsigned char data[32];
    memset(data, fill, sizeof(data));
    return pb_pakExchange(raw, address, data, read);
}

/* The controller's status byte for its pak (libultra's CONT_CARD_ON 0x01,
 * CONT_CARD_PULL 0x02), or -1 without an answer. Caller holds the I/O lock. */
static int pb_pakStatus(struct rawChannel *raw)
{
    unsigned char tx[1] = { 0x00 }, rx[3] = { 0 };
    struct blockio_op bio = { (unsigned char)raw->chn, 1, tx, 3, rx };

    if (!raw->adapter || !raw->adapter->handle || gcn64lib_blockIO(raw->adapter->handle, &bio, 1) != 0 ||
        (bio.rx_len & (BIO_RX_LEN_TIMEDOUT | BIO_RX_LEN_PARTIAL)) || (bio.rx_len & BIO_RXTX_MASK) != 3)
        return -1;
    return rx[2];
}

/* Whether the pak answers as a Rumble Pak, asked as libultra's osMotorInit
 * asks: 0xFE written at 0x8000 doesn't read back (RAM would), and 0x80 does.
 * Leaves a Rumble Pak ready for motor writes. A Controller Pak clone that
 * ignores address bit 15 takes the 0xFE at 0x0000: what 0x8000 read before
 * is put back there, also when an exchange after that write fails. 1 for a
 * Rumble Pak, 0 for another pak, -1 without clean answers; what it found in
 * what, for the log. Caller holds the I/O lock. */
static int pb_probeRumblePak(struct rawChannel *raw, char *what, size_t size)
{
    unsigned char before[32], data[32], after_fe;
    if (!pb_pakExchange(raw, 0x8000, NULL, before)) {
        snprintf(what, size, "no clean answer reading 0x8000 (%s)", g_pak_error);
        return -1;
    }
    if (!pb_pakFill(raw, 0x8000, 0xFE, data)) {
        snprintf(what, size, "no clean answer writing 0xFE at 0x8000 (%s)", g_pak_error);
        pb_pakExchange(raw, 0x8000, before, NULL);
        return -1;
    }
    after_fe = data[31];
    if (after_fe == 0xFE) {
        pb_pakExchange(raw, 0x8000, before, NULL);
        snprintf(what, size, "not a Rumble Pak (0xFE written at 0x8000 read back: a Controller Pak; put back)");
        return 0;
    }
    if (!pb_pakFill(raw, 0x8000, 0x80, data)) {
        snprintf(what, size, "no clean answer writing 0x80 at 0x8000 (%s)", g_pak_error);
        return -1;
    }
    snprintf(what, size, "%s (0x8000 read %02x, then %02x after 0xFE, %02x after 0x80)",
             data[31] == 0x80 ? "Rumble Pak" : "not a Rumble Pak", before[31], after_fe, data[31]);
    return data[31] == 0x80;
}

/* Asks the pak in a channel's controller whether it is a Rumble Pak, and logs
 * the answer when it differs from the last one logged. A pak just put in can
 * fail its first exchanges (libultra's osMotorInit tries a new pak again too):
 * without clean answers it's asked once more while the controller still says
 * a pak is in. Caller holds the I/O lock. */
static void pb_ioLog(const char *format, ...)
{
    char line[sizeof(g_io_log[0])];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    if (g_io_log_deferred && g_io_log_lines < PB_IO_LOG_LINES)
        memcpy(g_io_log[g_io_log_lines++], line, sizeof(line));
    else
        DebugMessage(PB_MSG_INFO, "%s", line);
}

/* The lines a motor step kept, after it let go of the lock. Worker only. */
static void pb_flushIoLog(void)
{
    for (int i = 0; i < g_io_log_lines; ++i)
        DebugMessage(PB_MSG_INFO, "%s", g_io_log[i]);
    g_io_log_lines = 0;
}

static void pb_notePakCheck(int channel, int verdict, const char *what, const char *when)
{
    g_rumble_pak[channel] = verdict > 0 ? PB_PAK_RUMBLE : PB_PAK_OTHER;
    g_rumble_checked_us[channel] = pb_nowUs();
    if (strcmp(g_check_logged[channel], what) != 0) {
        snprintf(g_check_logged[channel], sizeof(g_check_logged[channel]), "%s", what);
        pb_ioLog("Raphnet channel %d pak check (%s): %s", channel + 1, when, what);
    }
}

static int pb_checkPak(int channel, const char *when)
{
    struct rawChannel *raw = &g_channels[channel];
    char what[96];
    int verdict = pb_probeRumblePak(raw, what, sizeof(what));
    if (verdict < 0) {
        const int status = pb_pakStatus(raw);
        if (status > 0 && (status & 0x01)) verdict = pb_probeRumblePak(raw, what, sizeof(what));
    }
    pb_notePakCheck(channel, verdict, what, when);
    return verdict > 0;
}

/* Whether 32 bytes are a Controller Pak's ID block (libultra's __OSPackId at
 * 0x0020, checked as osPfsInitPak checks it): the sum, and the sum of the
 * inverses, of its first 14 big-endian words. */
static int pb_pakIdValid(const unsigned char *id)
{
    unsigned int sum = 0, inverted = 0;
    for (int i = 0; i < 28; i += 2) {
        const unsigned int word = (unsigned int)id[i] << 8 | id[i + 1];
        sum += word;
        inverted += ~word & 0xffff;
    }
    return (sum & 0xffff) == ((unsigned int)id[28] << 8 | id[29]) &&
           (inverted & 0xffff) == ((unsigned int)id[30] << 8 | id[31]);
}

/* What the pak in a channel's controller is: a formatted Controller Pak by its
 * ID block or one of its copies (as osPfsInitPak looks for them), read only,
 * nothing written; else what the Rumble Pak probe answers (it puts back what
 * it wrote). Caller holds the I/O lock. */
static int pb_classifyPak(struct rawChannel *raw, char *what, size_t size)
{
    static const unsigned int id_areas[] = { 0x0020, 0x0060, 0x0080, 0x00C0 };
    unsigned char id[32];
    for (size_t i = 0; i < sizeof(id_areas) / sizeof(id_areas[0]); ++i) {
        if (!pb_pakExchange(raw, id_areas[i], NULL, id)) break;
        if (pb_pakIdValid(id)) {
            snprintf(what, size, "a Controller Pak (its ID block at 0x%04x checks out; nothing written)", id_areas[i]);
            return PB_SEEN_OTHER;
        }
    }
    const int verdict = pb_probeRumblePak(raw, what, size);
    return verdict > 0 ? PB_SEEN_RUMBLE : verdict == 0 ? PB_SEEN_OTHER : PB_SEEN_UNKNOWN;
}

/* The worker, while no game runs: each answering controller's pak status every
 * half second, and what its pak is when one goes in (after none, or with the
 * status saying a pak was pulled since: 0x02), after a game, a rescan or a
 * reopen, and again a few times without clean answers. A pak that stays in
 * isn't written to again. 1 when it used the USB. */
static int pb_watchPaks(int64_t now)
{
    int used = 0;
    for (int i = 0; i < g_n_channels; ++i) {
        if (!atomic_load(&g_sample_time[i])) {
            /* no controller answering: its pak is looked at once one does */
            g_seen_recheck[i] = 1;
            continue;
        }
        if (now - g_seen_status_us[i] < (g_seen_recheck[i] ? PB_SEEN_RETRY_US : PB_SEEN_STATUS_US)) continue;
        g_seen_status_us[i] = now;
        char what[112] = "";
        int seen = atomic_load(&g_seen_pak[i]);
        pb_mutexLockIo();
        const int status = pb_pakStatus(&g_channels[i]);
        if (status < 0) {
            if (++g_seen_tries[i] >= PB_SEEN_TRIES) {
                /* looked at again once the controller answers about it */
                seen = PB_SEEN_UNKNOWN;
                g_seen_recheck[i] = 0;
                g_seen_status[i] = -1;
                snprintf(what, sizeof(what), "not known (no answer about it)");
            }
        } else if (!(status & 0x01)) {
            seen = PB_SEEN_NONE;
            g_seen_recheck[i] = g_seen_tries[i] = 0;
            snprintf(what, sizeof(what), "none (status %02x)", status);
        } else if (g_seen_recheck[i] || (status & 0x02) || g_seen_status[i] < 0 || !(g_seen_status[i] & 0x01) ||
                   (seen == PB_SEEN_UNKNOWN && g_seen_tries[i] < PB_SEEN_TRIES)) {
            seen = pb_classifyPak(&g_channels[i], what, sizeof(what));
            g_seen_recheck[i] = 0;
            g_seen_tries[i] = seen == PB_SEEN_UNKNOWN ? g_seen_tries[i] + 1 : 0;
        } else if (seen != PB_SEEN_UNKNOWN) {
            g_seen_tries[i] = 0;
        }
        if (status >= 0) g_seen_status[i] = status;
        pb_mutexUnlockIo();
        atomic_store(&g_seen_pak[i], seen);
        used = 1;
        if (what[0] && strcmp(what, g_seen_logged[i]) != 0) {
            snprintf(g_seen_logged[i], sizeof(g_seen_logged[i]), "%s", what);
            DebugMessage(PB_MSG_INFO, "Raphnet channel %d pak (for online matches): %s", i + 1, what);
        }
    }
    return used;
}

/* Counts a motor request's outcome, and logs it when it differs from the
 * last one logged for the channel. Caller holds the I/O lock. */
static void pb_noteRumble(int channel, int outcome, int on, int status)
{
    if (outcome == PB_RUMBLE_SENT) {
        ++g_motor_sent[channel];
        if (on) ++g_motor_on[channel];
    } else if (outcome == PB_RUMBLE_NOT_TAKEN) {
        ++g_motor_not_taken[channel];
    } else if (on) {
        ++g_motor_not_sent[channel];
    }
    if (outcome == g_rumble_logged[channel]) return;
    g_rumble_logged[channel] = outcome;
    if (outcome == PB_RUMBLE_SENT)
        pb_ioLog("Raphnet channel %d rumble: motor %s sent to the Rumble Pak", channel + 1, on ? "on" : "off");
    else if (outcome == PB_RUMBLE_NOT_TAKEN)
        pb_ioLog("Raphnet channel %d rumble: motor write not taken (%s)", channel + 1, g_pak_error);
    else if (outcome == PB_RUMBLE_NO_PAK && status < 0)
        pb_ioLog("Raphnet channel %d rumble: no answer from the controller, motor not driven", channel + 1);
    else if (outcome == PB_RUMBLE_NO_PAK)
        pb_ioLog("Raphnet channel %d rumble: the controller reports no pak (status %02x), motor not driven",
                 channel + 1, status);
    else
        pb_ioLog("Raphnet channel %d rumble: the pak is not a Rumble Pak, motor not driven", channel + 1);
}

/* Motor writes go only to a pak that answered as a Rumble Pak: a Controller
 * Pak can take a write at 0xC000 as data (a clone that ignores address bit 15
 * puts it in its RAM). It's asked again once the controller says its pak was
 * pulled, or, after another pak, every few seconds. Caller holds the I/O lock. */
static int pb_applyRumble(int channel, int on)
{
    struct rawChannel *raw = &g_channels[channel];
    const int64_t now = pb_nowUs();
    const int status = pb_pakStatus(raw);

    if (status < 0 || !(status & 0x01)) {
        /* nothing to drive (a pulled pak's motor stops with it) */
        g_rumble_pak[channel] = PB_PAK_UNKNOWN;
        g_rumble_sent[channel] = 0;
        pb_noteRumble(channel, PB_RUMBLE_NO_PAK, on, status);
        return 0;
    }
    if (status & 0x02) g_rumble_pak[channel] = PB_PAK_UNKNOWN;
    if (g_rumble_pak[channel] != PB_PAK_RUMBLE) {
        if (!on && !g_rumble_sent[channel]) return 0;
        if (g_rumble_pak[channel] != PB_PAK_OTHER || now - g_rumble_checked_us[channel] >= 3000000)
            pb_checkPak(channel, "motor");
        if (g_rumble_pak[channel] != PB_PAK_RUMBLE) {
            g_rumble_sent[channel] = 0;
            pb_noteRumble(channel, PB_RUMBLE_NOT_RUMBLE, on, status);
            return 0;
        }
    }
    if (!pb_pakFill(raw, 0xC000, on ? 0x01 : 0x00, NULL)) {
        g_rumble_pak[channel] = PB_PAK_UNKNOWN;
        pb_noteRumble(channel, PB_RUMBLE_NOT_TAKEN, on, status);
        return 0;
    }
    g_rumble_sent[channel] = on;
    pb_noteRumble(channel, PB_RUMBLE_SENT, on, status);
    return 1;
}

static void pb_resetRumble(void)
{
    for (int i = 0; i < MAX_CHANNELS; ++i) {
        g_rumble_pak[i] = PB_PAK_UNKNOWN;
        g_rumble_checked_us[i] = 0;
        g_rumble_sent[i] = 0;
        atomic_store(&g_rumble_want[i], -1);
        g_check_logged[i][0] = 0;
        g_rumble_logged[i] = 0;
        g_motor_sent[i] = g_motor_on[i] = g_motor_not_taken[i] = g_motor_not_sent[i] = 0;
        g_motor_stage[i] = g_motor_retry[i] = 0;
        g_motor_status_us[i] = g_motor_pending_us[i] = 0;
    }
    memset(g_read_gaps, 0, sizeof(g_read_gaps));
    g_read_gap_next = g_read_gap_count = 0;
    atomic_store(&g_read_burst_us, 0);
    atomic_store(&g_read_end_us, 0);
    atomic_store(&g_read_gap_us, 0);
    atomic_store(&g_motor_step_start_us, 0);
    atomic_store(&g_motor_step_end_us, 0);
    g_motor_steps = g_motor_late = g_motor_waits = 0;
    g_motor_max_wait_us = 0;
}

/* One step of a direct channel's motor request in the worker: the
 * controller's status, then a pak check when its pak isn't known to be a
 * Rumble Pak, then the motor write of what the game asks last, as
 * pb_applyRumble does them, each only where pb_motorStepFits (or once the
 * request has waited long). 1 when it used the USB. */
static int pb_stepDirectRumble(int i, int64_t now)
{
    int want = atomic_load(&g_rumble_want[i]);
    if (want < 0) {
        g_motor_stage[i] = 0;
        g_motor_pending_us[i] = 0;
        return 0;
    }
    if (!g_motor_pending_us[i]) g_motor_pending_us[i] = now;
    /* a status read long ago is read again */
    if (g_motor_stage[i] && now - g_motor_status_us[i] > 50000) g_motor_stage[i] = 0;
    /* (the worker alone changes it during a game) */
    if (want == g_rumble_sent[i]) {
        if (atomic_compare_exchange_strong(&g_rumble_want[i], &want, -1)) g_motor_pending_us[i] = 0;
        return 0;
    }
    const int64_t cost = !g_motor_stage[i] ? PB_MOTOR_STATUS_US :
        g_rumble_pak[i] == PB_PAK_RUMBLE ? PB_MOTOR_WRITE_US : PB_MOTOR_CHECK_US;
    const int late = now - g_motor_pending_us[i] >= PB_MOTOR_LATE_US;
    if ((!late && !pb_motorStepFits(cost, now)) || atomic_load(&g_game_io_pending) || !pb_tryLockIo()) return 0;
    if (atomic_load(&g_game_io_pending)) {
        pb_mutexUnlockIo();
        return 0;
    }
    struct rawChannel *raw = &g_channels[i];
    int done = 0;
    want = atomic_load(&g_rumble_want[i]); /* the latest */
    g_io_log_deferred = 1;
    /* (a read that waited reads both once it has the lock) */
    atomic_store(&g_motor_step_start_us, pb_nowUs());
    if (!g_motor_stage[i]) {
        const int status = pb_pakStatus(raw);
        if (status < 0 || !(status & 0x01)) {
            g_rumble_pak[i] = PB_PAK_UNKNOWN;
            g_rumble_sent[i] = 0;
            pb_noteRumble(i, PB_RUMBLE_NO_PAK, want, status);
            done = 1;
        } else {
            if (status & 0x02) g_rumble_pak[i] = PB_PAK_UNKNOWN;
            g_motor_stage[i] = 1;
            g_motor_status_us[i] = pb_nowUs();
        }
    } else if (g_rumble_pak[i] != PB_PAK_RUMBLE) {
        if (g_rumble_pak[i] == PB_PAK_OTHER && now - g_rumble_checked_us[i] < 3000000) {
            g_rumble_sent[i] = 0;
            pb_noteRumble(i, PB_RUMBLE_NOT_RUMBLE, want, 0);
            done = 1;
        } else {
            char what[96];
            const int verdict = pb_probeRumblePak(raw, what, sizeof(what));
            if (verdict < 0 && !g_motor_retry[i]) {
                /* a pak just put in: asked once more, after another status */
                g_motor_retry[i] = 1;
                g_motor_stage[i] = 0;
            } else {
                g_motor_retry[i] = 0;
                pb_notePakCheck(i, verdict, what, "motor");
                if (verdict <= 0) {
                    g_rumble_sent[i] = 0;
                    pb_noteRumble(i, PB_RUMBLE_NOT_RUMBLE, want, 0);
                    done = 1;
                }
            }
        }
    } else if (!pb_pakFill(raw, 0xC000, want ? 0x01 : 0x00, NULL)) {
        g_rumble_pak[i] = PB_PAK_UNKNOWN;
        g_motor_stage[i] = 0;
        pb_noteRumble(i, PB_RUMBLE_NOT_TAKEN, want, 0);
        done = 1;
    } else {
        g_rumble_sent[i] = want;
        pb_noteRumble(i, PB_RUMBLE_SENT, want, 0);
        done = 1;
    }
    atomic_store(&g_motor_step_end_us, pb_nowUs());
    ++g_motor_steps;
    if (late) ++g_motor_late;
    if (done) {
        g_motor_retry[i] = 0;
        if (atomic_compare_exchange_strong(&g_rumble_want[i], &want, -1)) g_motor_pending_us[i] = 0;
    }
    g_io_log_deferred = 0;
    pb_mutexUnlockIo();
    pb_flushIoLog();
    return 1;
}

/* The worker's part of pb_setRumble: what the game last asked of each
 * channel's motor, a cached channel's between its reads, a direct channel's
 * between the game's (pb_stepDirectRumble). 1 when it used the USB. */
static int pb_applyRumbleWants(int64_t now)
{
    int used = 0;
    for (int i = 0; i < g_n_channels; ++i) {
        if (!atomic_load(&g_cached_mode[i])) {
            used |= pb_stepDirectRumble(i, now);
            continue;
        }
        const int want = atomic_exchange(&g_rumble_want[i], -1);
        if (want < 0) continue;
        pb_mutexLockIo();
        if (want != g_rumble_sent[i]) pb_applyRumble(i, want);
        pb_mutexUnlockIo();
    }
    return used;
}

/* With the worker stopped, at the end of a game: every motor off, and what
 * the motor requests came to. */
static void pb_stopRumble(void)
{
    pb_mutexLockIo();
    for (int i = 0; i < g_n_channels; ++i) {
        if (g_rumble_sent[i]) pb_applyRumble(i, 0);
        if (g_motor_sent[i] || g_motor_not_taken[i] || g_motor_not_sent[i])
            DebugMessage(PB_MSG_INFO, "Raphnet channel %d rumble this game: %u motor write(s) sent (%u on), "
                "%u not taken, %u motor-on request(s) not sent (no Rumble Pak)",
                i + 1, g_motor_sent[i], g_motor_on[i], g_motor_not_taken[i], g_motor_not_sent[i]);
    }
    if (g_motor_steps)
        DebugMessage(PB_MSG_INFO, "Raphnet direct rumble this game: %u step(s) between the game's reads (%u late), "
            "%u game read(s) waited on one, longest wait %lld us",
            g_motor_steps, g_motor_late, g_motor_waits, (long long)g_motor_max_wait_us);
    pb_resetRumble();
    pb_mutexUnlockIo();
}

/* A direct channel passes the game's own pak commands: what they were and
 * how the controller answered, for the log at the end of the game. */
static void pb_countGameIo(int channel, const struct blockio_op *op)
{
    struct pak_traffic *t = &g_traffic[channel];
    const int length = op->rx_len & BIO_RXTX_MASK;
    if (op->rx_len & (BIO_RX_LEN_TIMEDOUT | BIO_RX_LEN_PARTIAL)) return;
    if (op->tx_len == 1 && (op->tx_data[0] == 0x00 || op->tx_data[0] == 0xFF) && length == 3) {
        const int status = op->rx_data[2];
        if (t->status_reads++ && status != t->last_status) ++t->status_changes;
        t->last_status = status;
    } else if (op->tx_len == 3 && op->tx_data[0] == 0x02 && length == 33) {
        ++t->reads;
        if (op->rx_data[32] != pb_pakDataCrc(op->rx_data)) ++t->bad_crc;
    } else if (op->tx_len == 35 && op->tx_data[0] == 0x03 && length == 1) {
        ++t->writes;
        if (op->tx_data[1] >= 0xC0) {
            if (op->tx_data[34] & 0x01) ++t->motor_on;
            else ++t->motor_off;
        } else if (op->tx_data[1] >= 0x80) {
            ++t->checks;
        }
        if (op->rx_data[0] != pb_pakDataCrc(op->tx_data + 3)) ++t->bad_crc;
    }
}

static void pb_logGameTraffic(void)
{
    for (int i = 0; i < MAX_CHANNELS; ++i) {
        const struct pak_traffic *t = &g_traffic[i];
        if (!t->status_reads && !t->reads && !t->writes) continue;
        DebugMessage(PB_MSG_INFO, "Raphnet channel %d game pak traffic: %u status read(s) (last status %02x, "
            "%u change(s)), %u pak read(s), %u pak write(s) (%u at 0x8000, motor on %u, off %u), "
            "%u answered with a bad CRC (no pak, or a loose one)",
            i + 1, t->status_reads, t->last_status, t->status_changes, t->reads, t->writes, t->checks,
            t->motor_on, t->motor_off, t->bad_crc);
    }
    memset(g_traffic, 0, sizeof(g_traffic));
}

/* RMG-K: the Rumble Pak motor of a controller whose pak the game doesn't
 * reach itself: the rumble pak an online match emulates in its place (the
 * frontend mirrors it), or the core's in place of a cached channel's real
 * one offline. During a game the worker sends it, a cached channel's
 * between its reads and a direct channel's between the game's, so the game
 * never waits on the USB for it; the latest request wins, and every motor
 * goes off when the game ends (pb_stopRumble). Without a game it's sent at
 * once. Returns 1 when it was sent or handed to the worker. */
int pb_setRumble(int channel, int on)
{
    int done;

    if (channel < 0 || channel >= g_n_channels) return 0;
    on = on != 0;
    if (g_getKeys_thread_running && atomic_load(&g_rom_active)) {
        atomic_store(&g_rumble_want[channel], on);
        return 1;
    }
    atomic_fetch_add(&g_game_io_pending, 1);
    pb_lockGameIo();
    done = on == g_rumble_sent[channel] ? 1 : pb_applyRumble(channel, on);
    pb_mutexUnlockIo();
    atomic_fetch_sub(&g_game_io_pending, 1);
    return done;
}

/* Before a game, for a cached channel (whose button reads come from the
 * worker): what its controller has plugged in, looked at as pb_watchPaks
 * does (a formatted Controller Pak by its ID block alone), asked once more
 * without clean answers while the controller still says a pak is in. A
 * Rumble Pak the core emulates in its place; another pak (a Controller Pak,
 * or a Transfer Pak) gets the game's pak commands passed to it, as a direct
 * channel does (g_cached_raw); no clean answer leaves the game without one,
 * as before. */
int pb_cachedPak(int channel)
{
    int found = 0, seen = PB_SEEN_NONE;
    char what[112] = "";

    if (channel < 0 || channel >= g_n_channels || !atomic_load(&g_cached_mode[channel])) return 0;
    pb_mutexLockIo();
    struct rawChannel *raw = &g_channels[channel];
    int status = pb_pakStatus(raw);
    if (status > 0 && (status & 0x01)) {
        seen = pb_classifyPak(raw, what, sizeof(what));
        if (seen == PB_SEEN_UNKNOWN && (status = pb_pakStatus(raw)) > 0 && (status & 0x01))
            seen = pb_classifyPak(raw, what, sizeof(what));
        pb_notePakCheck(channel, seen == PB_SEEN_RUMBLE ? 1 : seen == PB_SEEN_OTHER ? 0 : -1, what, "game start");
        found = seen == PB_SEEN_RUMBLE ? 2 : seen == PB_SEEN_OTHER ? 1 : 0;
    }
    g_cached_raw[channel] = found == 1;
    pb_mutexUnlockIo();
    DebugMessage(PB_MSG_INFO, "Raphnet channel %d: the game gets %s (Cached polling looks at the pak only when a game starts)",
                 channel + 1, found == 2 ? "an emulated Rumble Pak that drives this one" :
                 found == 1 ? "this pak, its commands passed to it (button reads from the cache)" :
                 seen == PB_SEEN_UNKNOWN ? "no pak (no clean answer from the pak)" : "no pak");
    return found;
}

/* RMG-K: the pak a channel's controller has, as pb_watchPaks last found it
 * (PB_SEEN_*); not known while no controller answers on it. */
int pb_getSeenPak(int channel)
{
    if (channel < 0 || channel >= MAX_CHANNELS || channel >= g_n_channels || !atomic_load(&g_sample_time[channel]))
        return PB_SEEN_UNKNOWN;
    return atomic_load(&g_seen_pak[channel]);
}

int pb_getKeys(int control, unsigned int *keys)
{
    if (!keys || control < 0 || control >= g_n_channels) return 0;
    if (!atomic_load(&g_cached_mode[control])) {
        atomic_fetch_add(&g_game_io_pending, 1);
        const int valid = pb_pollGetKeys(control, 1, keys, 0, pb_nowUs());
        atomic_fetch_sub(&g_game_io_pending, 1);
        return valid;
    }
    const int64_t sample_time = atomic_load(&g_sample_time[control]);
    *keys = sample_time && pb_nowUs() - sample_time < 250000 ? atomic_load(&g_cached_keys[control]) : 0;
    return 1;
}

void pb_getKeysBatch(unsigned int channels, unsigned int *keys)
{
    for (int i = 0; i < g_n_channels; ++i) {
        if (!(channels & (1u << i))) continue;
        if (pb_isPair(i) && (channels & (2u << i)) && !atomic_load(&g_cached_mode[i])) {
            atomic_fetch_add(&g_game_io_pending, 1);
            pb_pollGetKeys(i, 2, keys + i, 0, pb_nowUs());
            atomic_fetch_sub(&g_game_io_pending, 1);
            ++i;
        } else {
            pb_getKeys(i, keys + i);
        }
    }
}

static int pb_performIo(void)
{
	struct adapter *adap;
	struct blockio_op *biops;
	int j, i, res;
#ifdef TRACE_BLOCK_IO
	int op_was_extio[MAX_OPS] = { };
#endif

	for (j=0; j<g_n_channels; j++)
	{
		adap = g_channels[j].adapter;
		biops = adap->biops;

		/* Skip adapters that do not have IO operations queued. */
		if (adap->n_ops <= 0)
			continue;

#ifdef TRACE_BLOCK_IO
		for (i=0; i<adap->n_ops; i++) {
			if (EXTENSION_RW_ONLY && (biops[i].tx_data[0] < 0x02))
				continue;
			op_was_extio[i] = 1;
			printf("Before blockIO: op %d, chn: %d, : tx: 0x%02x, rx: 0x%02x, data: ", i, biops[i].chn,
						biops[i].tx_len, biops[i].rx_len);
			printHexBuf(biops[i].tx_data, biops[i].tx_len);
		}
#endif

#ifdef TIME_RAW_IO
		timing(1, NULL);
#endif
        atomic_fetch_add(&g_game_io_pending, 1);
        /* Raw game traffic can contend with a probe too. The official
         * rollback sample is counted separately on the GetKeys path. */
        const int64_t start = pb_lockGameIo();
        res = adap->handle ? gcn64lib_blockIO(adap->handle, biops, adap->n_ops) : -1;
        const int64_t end = pb_nowUs();
        atomic_store(&g_transport_failed[adap - g_adapters], res != 0);
        for (i = 0; i < adap->n_ops; ++i) {
            if (biops[i].tx_len != 1 || biops[i].tx_data[0] != 1) continue;
            for (int c = 0; c < g_n_channels; ++c) {
                if (g_channels[c].adapter != adap || g_channels[c].chn != biops[i].chn) continue;
                const int valid = res == 0 && biops[i].rx_len == 4;
                unsigned int keys = 0;
                if (valid) {
                    const unsigned char *rx = biops[i].rx_data;
                    keys = (unsigned int)rx[0] | ((unsigned int)rx[1] << 8) |
                        ((unsigned int)rx[2] << 16) | ((unsigned int)rx[3] << 24);
                }
                pb_recordSample(c, valid, keys, end - start, end);
            }
        }
        pb_mutexUnlockIo();
        atomic_fetch_sub(&g_game_io_pending, 1);
#ifdef TIME_RAW_IO
		timing(0, "blockIO");
#endif

		if (res == 0) {
			// biops rx_data pointed into PIFram so data is there. But we need
			// to patch the RX length parameters (the two most significant bits
			// are error bits such as timeout..)
			for (i=0; i<adap->n_ops; i++) {
				// in PIFram, the read length is one byte before the tx data. A rare
				// occasion to use a negative array index ;)
				biops[i].tx_data[-1] = biops[i].rx_len;
				for (int c = 0; c < g_n_channels; ++c) {
					if (g_channels[c].adapter == adap && g_channels[c].chn == biops[i].chn)
						pb_countGameIo(c, &biops[i]);
				}

#ifdef TRACE_BLOCK_IO
				if (EXTENSION_RW_ONLY && (!op_was_extio[i])) // Read
					continue;

				printf("After blockIO: op %d, chn: %d, : tx: 0x%02x, rx: 0x%02x, data: ", i, biops[i].chn,
						biops[i].tx_len, biops[i].rx_len);
				if (biops[i].rx_len & BIO_RX_LEN_TIMEDOUT) {
					printf("Timeout\n");
				} else if (biops[i].rx_len & BIO_RX_LEN_PARTIAL) {
					printf("Incomplete\n");
				} else {
					printHexBuf(biops[i].rx_data, biops[i].rx_len);
				}
#endif
			}
        } else {
            for (i = 0; i < adap->n_ops; ++i) biops[i].tx_data[-1] |= BIO_RX_LEN_TIMEDOUT;
        }

		adap->n_ops = 0;
	}
	return 0;


}

static int pb_commandIsValid(int Control, unsigned char *Command)
{
	// A negative Control is genuinely malformed and worth flagging.
	if (Control < 0) {
		DebugMessage(PB_MSG_WARNING, "pb_readController called with Control=%d", Control);
		return 0;
	}

	// Control >= g_n_channels means the PIF is polling a slot beyond what
	// this adapter has channels for. InitiateControllers already declared
	// those slots Present=0, so the poll happening is expected hardware
	// behavior (N64 PIF polls all 4 slots every frame) — not an error.
	if (Control >= g_n_channels) {
		return 0;
	}

	if (!Command) {
		DebugMessage(PB_MSG_WARNING, "pb_readController called with NULL Command pointer");
		return 0;
	}

	// When a CIC challenge took place in update_pif_write(), the pif ram
	// contains a bunch 0xFF followed by 0x00 at offsets 46 and 47. Offset
	// 48 onwards contains the challenge answer.
	//
	// Then when update_pif_read() is called, the 0xFF bytes are be skipped
	// up to the two 0x00 bytes that increase the channel to 2. Then the
	// challenge answer is (incorrectly) processed as if it were commands
	// for the third controller.
	//
	// This cause issues with the raphnetraw plugin since it modifies pif ram
	// to store the result or command error flags. This corrupts the reponse
	// and leads to challenge failure.
	//
	// As I know of no controller commands above 0x03, the filter below guards
	// against this condition...
	//
	if (Control == 2 && Command[2] > 0x03) {
		DebugMessage(PB_MSG_WARNING, "Invalid controller command");
		return 0;
	}

	// When Mario Kart 64 uses a controller pak, such PIF ram content
	// occurs:
	//
	// ff 03 21 02 01 f7 ff ff
	// ff ff ff ff ff ff ff ff
	// ff ff ff ff ff ff ff ff
	// ff ff ff ff ff ff ff ff
	// ff ff ff ff ff ff ff 21
	// fe 00 00 00 00 00 00 00
	// 00 00 00 00 00 00 00 00
	// 00 00 00 00 00 00 00 00
	//
	// It results in this:
	//  - Transmission of 3 bytes with a 33 bytes return on channel 0,
	//  - Transmission of 33 bytes with 254 bytes in return on channel 1!?
	//
	// Obviously the second transaction is an error. The 0xFE (254) that follows
	// is where processing should actually stop. This happens to be an invalid length detectable
	// by looking at the two most significant bits..
	//
	if (Command[0] == 0xFE && Command[1] == 0x00) {
		DebugMessage(PB_MSG_WARNING, "Ignoring invalid io operation (T: 0x%02x, R: 0x%02x)",
			Command[0], Command[1]);
		return 0;
	}

	return 1;
}

int pb_readController(int Control, unsigned char *Command)
{
	struct rawChannel *channel;
	struct adapter *adap;
	struct blockio_op *biops;

	// Called with -1 at the end of PIF ram.
	if (Control == -1) {
		return pb_performIo();
	}

	/* Check for out of bounds Control parameter, for
	 * NULL Command and filter various invalid conditions. */
	if (!pb_commandIsValid(Control, Command)) {
		return 0;
	}

    if (raphnet_is_input_read(Command) && atomic_load(&g_cached_mode[Control])) {
        const int64_t sample_time = atomic_load(&g_sample_time[Control]);
        const unsigned int keys = sample_time && pb_nowUs() - sample_time < 250000 ?
            atomic_load(&g_cached_keys[Control]) : 0;
        Command[1] = 4;
        for (int i = 0; i < 4; ++i) Command[3 + i] = (unsigned char)(keys >> (8 * i));
        if (!sample_time || pb_nowUs() - sample_time >= 250000) Command[1] |= BIO_RX_LEN_TIMEDOUT;
        return 0;
    }

	/* Add the IO operation to the block io list of
	 * the adapter serving this channel. */

	channel = &g_channels[Control];
	adap = channel->adapter;

	if (adap->n_ops >= MAX_OPS) {
		DebugMessage(PB_MSG_ERROR, "Too many io ops");
	} else {
		biops = adap->biops;

		biops[adap->n_ops].chn = channel->chn; // Control;
		biops[adap->n_ops].tx_len = Command[0] & BIO_RXTX_MASK;
		biops[adap->n_ops].rx_len = Command[1] & BIO_RXTX_MASK;
		biops[adap->n_ops].tx_data = Command + 2;
		biops[adap->n_ops].rx_data = Command + 2 + biops[adap->n_ops].tx_len;

		if (biops[adap->n_ops].tx_len == 0 || biops[adap->n_ops].rx_len == 0) {
			DebugMessage(PB_MSG_WARNING, "TX or RX was zero");
			return 0;
		}

		adap->n_ops++;
	}

	return 0;
}
