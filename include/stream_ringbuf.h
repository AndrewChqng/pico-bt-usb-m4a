#ifndef PICO_BT_USB_M4A_STREAM_RINGBUF_H
#define PICO_BT_USB_M4A_STREAM_RINGBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t frames_pushed;
    uint32_t frames_popped;
    uint32_t silence_frames;
    uint32_t overflow_drops;
    uint32_t latency_trims;
} stream_stats_t;

/**
 * Initialize/reset the lock-free SPSC AAC frame ring buffer, lazy 7-sector
 * group cache, and diagnostic counters.
 */
void stream_ringbuf_init(void);

/**
 * Push one AAC_FIXED_FRAME_BYTES padded AAC frame into the ring buffer.
 * Safe to call from producer context (Core 0 BTstack A2DP callback).
 * Returns false if the ring buffer is full (and flags overflow for Core 1 recovery).
 */
bool stream_ringbuf_push_frame(const uint8_t frame[AAC_FIXED_FRAME_BYTES]);

/**
 * Pop one AAC_FIXED_FRAME_BYTES padded AAC frame from the ring buffer.
 * Safe to call from consumer context (Core 1 USB MSC callback).
 * Returns false if the ring buffer is empty.
 */
bool stream_ringbuf_pop_frame(uint8_t out_frame[AAC_FIXED_FRAME_BYTES]);

/**
 * Return the number of queued AAC frames currently available.
 */
uint32_t stream_ringbuf_available_frames(void);

/**
 * Prepare consumer state before pacing/reading a live mdat sector:
 * - records host read timestamp for active-read / auto-play detection
 * - flushes stale audio after > AAC_HOST_IDLE_FLUSH_MS pause or producer overflow
 * - invalidates group cache on backward seek / track loop
 */
void stream_ringbuf_prepare_mdat_access(uint32_t mdat_sector_idx, uint32_t now_ms);

/**
 * Return the number of new AAC frames (0, 1, or 2) that must be popped from
 * the ring buffer to materialize `mdat_sector_idx` inside the lazy group cache.
 */
uint32_t stream_ringbuf_frames_needed_for_sector(uint32_t mdat_sector_idx);

/**
 * Read a 512-byte sector from the M4A mdat payload region at `mdat_sector_idx`
 * (where sector 0 is the first byte of mdat payload).
 * Lazily loads only the AAC frame(s) overlapping the requested sector inside a
 * 4-slot 7-sector (4-frame) phase-coherent group cache.
 */
void stream_ringbuf_read_mdat_sector(uint32_t mdat_sector_idx,
                                     uint8_t out_sector[DISK_SECTOR_BYTES]);

/**
 * Returns true if the USB host read live mdat sectors within the last 250 ms.
 */
bool stream_ringbuf_is_host_actively_reading(uint32_t now_ms);

/**
 * Snapshot diagnostic counters.
 */
void stream_ringbuf_get_stats(stream_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* PICO_BT_USB_M4A_STREAM_RINGBUF_H */
