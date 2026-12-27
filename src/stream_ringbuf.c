#include "stream_ringbuf.h"
#include "aac_latm.h"
#include <string.h>

#define GROUP_CACHE_SLOTS 4U
#define RINGBUF_MASK      (AAC_RINGBUF_CAPACITY_FRAMES - 1U)

typedef struct {
    bool     valid;
    uint32_t group_idx;
    uint8_t  frame_loaded_mask; /* Bit k set once frame k (0..3) is populated */
    uint8_t  data[AAC_GROUP_BYTES];
} group_cache_entry_t;

static uint8_t g_ring_frames[AAC_RINGBUF_CAPACITY_FRAMES][AAC_FIXED_FRAME_BYTES];
static volatile uint32_t g_write_idx = 0U;
static volatile uint32_t g_read_idx  = 0U;

static volatile uint32_t g_overflow_flag      = 0U;
static volatile uint32_t g_has_host_read      = 0U;
static volatile uint32_t g_last_host_read_ms  = 0U;

/* Consumer-only state (Core 1) */
static group_cache_entry_t g_group_cache[GROUP_CACHE_SLOTS];
static bool     g_has_last_sector  = false;
static uint32_t g_last_mdat_sector = 0U;

/* Diagnostic counters (atomic increments for cross-core visibility) */
static volatile uint32_t g_stat_pushed   = 0U;
static volatile uint32_t g_stat_popped   = 0U;
static volatile uint32_t g_stat_silence  = 0U;
static volatile uint32_t g_stat_overflow = 0U;
static volatile uint32_t g_stat_trims    = 0U;

static void invalidate_cache(void) {
    for (uint32_t i = 0; i < GROUP_CACHE_SLOTS; i++) {
        g_group_cache[i].valid = false;
        g_group_cache[i].frame_loaded_mask = 0U;
    }
}

static void trim_consumer_queue_to(uint32_t target_frames) {
    uint32_t w = __atomic_load_n(&g_write_idx, __ATOMIC_ACQUIRE);
    uint32_t r = __atomic_load_n(&g_read_idx, __ATOMIC_RELAXED);
    uint32_t avail = w - r;
    if (avail > target_frames) {
        __atomic_store_n(&g_read_idx, w - target_frames, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_stat_trims, 1U, __ATOMIC_RELAXED);
    }
}

static void sector_frame_span(uint32_t phase, uint32_t *f0, uint32_t *f1) {
    uint32_t byte_start = phase * DISK_SECTOR_BYTES;
    uint32_t byte_end   = byte_start + DISK_SECTOR_BYTES - 1U;
    *f0 = byte_start / AAC_FIXED_FRAME_BYTES;
    *f1 = byte_end / AAC_FIXED_FRAME_BYTES;
}

void stream_ringbuf_init(void) {
    __atomic_store_n(&g_write_idx, 0U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_read_idx, 0U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_overflow_flag, 0U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_has_host_read, 0U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_last_host_read_ms, 0U, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_stat_pushed, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_stat_popped, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_stat_silence, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_stat_overflow, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_stat_trims, 0U, __ATOMIC_RELAXED);
    memset(g_group_cache, 0, sizeof(g_group_cache));
    g_has_last_sector = false;
    g_last_mdat_sector = 0U;
}

uint32_t stream_ringbuf_available_frames(void) {
    uint32_t w = __atomic_load_n(&g_write_idx, __ATOMIC_ACQUIRE);
    uint32_t r = __atomic_load_n(&g_read_idx, __ATOMIC_ACQUIRE);
    return w - r;
}

bool stream_ringbuf_push_frame(const uint8_t frame[AAC_FIXED_FRAME_BYTES]) {
    uint32_t w = __atomic_load_n(&g_write_idx, __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(&g_read_idx, __ATOMIC_ACQUIRE);
    if ((w - r) >= AAC_RINGBUF_CAPACITY_FRAMES) {
        __atomic_store_n(&g_overflow_flag, 1U, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_stat_overflow, 1U, __ATOMIC_RELAXED);
        return false;
    }
    memcpy(g_ring_frames[w & RINGBUF_MASK], frame, AAC_FIXED_FRAME_BYTES);
    __atomic_store_n(&g_write_idx, w + 1U, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_stat_pushed, 1U, __ATOMIC_RELAXED);
    return true;
}

bool stream_ringbuf_pop_frame(uint8_t out_frame[AAC_FIXED_FRAME_BYTES]) {
    uint32_t r = __atomic_load_n(&g_read_idx, __ATOMIC_RELAXED);
    uint32_t w = __atomic_load_n(&g_write_idx, __ATOMIC_ACQUIRE);
    if (r == w) {
        return false;
    }
    memcpy(out_frame, g_ring_frames[r & RINGBUF_MASK], AAC_FIXED_FRAME_BYTES);
    __atomic_store_n(&g_read_idx, r + 1U, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_stat_popped, 1U, __ATOMIC_RELAXED);
    return true;
}

static void pop_or_silence(uint8_t out_frame[AAC_FIXED_FRAME_BYTES]) {
    if (!stream_ringbuf_pop_frame(out_frame)) {
        aac_fill_silent_frame(out_frame);
        __atomic_fetch_add(&g_stat_silence, 1U, __ATOMIC_RELAXED);
    }
}

void stream_ringbuf_prepare_mdat_access(uint32_t mdat_sector_idx, uint32_t now_ms) {
    uint32_t had_read  = __atomic_exchange_n(&g_has_host_read, 1U, __ATOMIC_ACQ_REL);
    uint32_t prev_ms   = __atomic_exchange_n(&g_last_host_read_ms, now_ms, __ATOMIC_ACQ_REL);
    bool first_read    = (had_read == 0U);
    bool idle_flush    = (!first_read) && ((uint32_t)(now_ms - prev_ms) > AAC_HOST_IDLE_FLUSH_MS);
    bool ovf_flush     = (__atomic_exchange_n(&g_overflow_flag, 0U, __ATOMIC_ACQ_REL) != 0U);
    uint32_t win       = GROUP_CACHE_SLOTS * AAC_GROUP_SECTORS;
    bool true_seek     = g_has_last_sector &&
                         ((mdat_sector_idx + win) < g_last_mdat_sector ||
                          mdat_sector_idx > (g_last_mdat_sector + win));

    if (ovf_flush || idle_flush) {
        /* Drop frozen/stale ring buffer completely after overflow or >1.5s host stop */
        trim_consumer_queue_to(0U);
        /* Preserve in-flight group cache on exact sequential resume so straddling frame isn't torn */
        if (!g_has_last_sector || mdat_sector_idx != (g_last_mdat_sector + 1U)) {
            invalidate_cache();
        }
    } else if (first_read || true_seek) {
        /* Discard moov-parse or seek backlog while keeping up to 1 group (~93 ms) ready */
        trim_consumer_queue_to(AAC_LATENCY_TRIM_TARGET_FRAMES);
        invalidate_cache();
    }

    g_has_last_sector  = true;
    g_last_mdat_sector = mdat_sector_idx;
}

uint32_t stream_ringbuf_frames_needed_for_sector(uint32_t mdat_sector_idx) {
    uint32_t group_idx  = mdat_sector_idx / AAC_GROUP_SECTORS;
    uint32_t phase      = mdat_sector_idx % AAC_GROUP_SECTORS;
    uint32_t cache_slot = group_idx % GROUP_CACHE_SLOTS;

    uint32_t f0 = 0U, f1 = 0U;
    sector_frame_span(phase, &f0, &f1);

    const group_cache_entry_t *entry = &g_group_cache[cache_slot];
    bool hit = entry->valid && (entry->group_idx == group_idx);
    uint32_t needed = 0U;
    for (uint32_t f = f0; f <= f1; f++) {
        if (!hit || ((entry->frame_loaded_mask & (1U << f)) == 0U)) {
            needed++;
        }
    }
    return needed;
}

void stream_ringbuf_read_mdat_sector(uint32_t mdat_sector_idx,
                                     uint8_t out_sector[DISK_SECTOR_BYTES]) {
    uint32_t group_idx  = mdat_sector_idx / AAC_GROUP_SECTORS;
    uint32_t phase      = mdat_sector_idx % AAC_GROUP_SECTORS;
    uint32_t cache_slot = group_idx % GROUP_CACHE_SLOTS;

    uint32_t f0 = 0U, f1 = 0U;
    sector_frame_span(phase, &f0, &f1);

    group_cache_entry_t *entry = &g_group_cache[cache_slot];
    if (!entry->valid || entry->group_idx != group_idx) {
        if (stream_ringbuf_available_frames() > AAC_LATENCY_TRIM_HIGH_FRAMES) {
            trim_consumer_queue_to(AAC_LATENCY_TRIM_TARGET_FRAMES);
        }
        entry->valid = true;
        entry->group_idx = group_idx;
        entry->frame_loaded_mask = 0U;
    }

    for (uint32_t f = f0; f <= f1; f++) {
        uint8_t bit = (uint8_t)(1U << f);
        if ((entry->frame_loaded_mask & bit) == 0U) {
            pop_or_silence(entry->data + (f * AAC_FIXED_FRAME_BYTES));
            entry->frame_loaded_mask |= bit;
        }
    }

    memcpy(out_sector, entry->data + (phase * DISK_SECTOR_BYTES), DISK_SECTOR_BYTES);
}

bool stream_ringbuf_is_host_actively_reading(uint32_t now_ms) {
    if (__atomic_load_n(&g_has_host_read, __ATOMIC_ACQUIRE) == 0U) {
        return false;
    }
    uint32_t last = __atomic_load_n(&g_last_host_read_ms, __ATOMIC_ACQUIRE);
    return (uint32_t)(now_ms - last) < 600U;
}

void stream_ringbuf_get_stats(stream_stats_t *out) {
    if (!out) {
        return;
    }
    out->frames_pushed  = __atomic_load_n(&g_stat_pushed, __ATOMIC_RELAXED);
    out->frames_popped  = __atomic_load_n(&g_stat_popped, __ATOMIC_RELAXED);
    out->silence_frames = __atomic_load_n(&g_stat_silence, __ATOMIC_RELAXED);
    out->overflow_drops = __atomic_load_n(&g_stat_overflow, __ATOMIC_RELAXED);
    out->latency_trims  = __atomic_load_n(&g_stat_trims, __ATOMIC_RELAXED);
}
