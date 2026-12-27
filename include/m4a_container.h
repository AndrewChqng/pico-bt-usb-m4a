#ifndef PICO_BT_USB_M4A_CONTAINER_H
#define PICO_BT_USB_M4A_CONTAINER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Compact (< 1 KB RAM) procedural layout descriptor for a faststart MP4 (.m4a)
 * prefix containing:
 *   [ftyp][moov (mvhd, trak, explicit sample_size=0 stsz table, stco, udta)][free][8B mdat hdr]
 *
 * The explicit 32-bit `stsz` table entries (all equal to AAC_FIXED_FRAME_BYTES)
 * are synthesized on demand during sector reads with zero RAM overhead, ensuring
 * compatibility with strict embedded MP4 parsers (e.g. FAAD2 / automotive head units).
 */
typedef struct {
    uint32_t total_frames;
    uint32_t header_bytes;
    uint32_t prefix_len;     /* Bytes [0 .. prefix_len): ftyp..stsz header */
    uint32_t stsz_table_end; /* prefix_len + total_frames * 4 */
    uint32_t suffix_len;     /* stco (20B) + udta/meta/ilst */
    uint32_t free_offset;    /* stsz_table_end + suffix_len */
    uint32_t free_size;      /* (header_bytes - 8) - free_offset */
    uint8_t  prefix[640];
    uint8_t  suffix[256];
} m4a_layout_t;

/**
 * Initialize a procedural M4A layout descriptor for `total_frames` AAC-LC frames
 * with the first `mdat` payload byte placed at `header_bytes`.
 * Returns false if parameters overflow or `header_bytes` cannot fit the metadata.
 */
bool m4a_init_layout(m4a_layout_t *layout, uint32_t total_frames, uint32_t header_bytes);

/**
 * Synthesize a single 512-byte sector from the M4A header prefix described by `layout`.
 */
void m4a_read_layout_header_sector(const m4a_layout_t *layout,
                                   uint32_t header_sector_idx,
                                   uint8_t out_sector[DISK_SECTOR_BYTES]);

/**
 * Synthesize a single 512-byte sector (0 .. M4A_HEADER_SECTORS - 1) from the
 * default virtual BT_Audio.m4a header (M4A_TOTAL_FRAMES, M4A_HEADER_BYTES).
 */
void m4a_read_header_sector(uint32_t header_sector_idx,
                            uint8_t out_sector[DISK_SECTOR_BYTES]);

#ifdef __cplusplus
}
#endif

#endif /* PICO_BT_USB_M4A_CONTAINER_H */
