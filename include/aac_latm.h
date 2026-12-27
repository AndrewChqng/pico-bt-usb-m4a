#ifndef PICO_BT_USB_M4A_AAC_LATM_H
#define PICO_BT_USB_M4A_AAC_LATM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Stateful RFC 3016 LATM AudioMuxElement parser context.
 * Preserves StreamMuxConfig across packets using useSameStreamMux = 1
 * and tracks extraction/error counters for diagnostics.
 */
typedef struct {
    bool     config_valid;
    uint8_t  audio_mux_version;
    uint8_t  num_sub_frames;
    uint8_t  frame_length_type;
    bool     other_data_present;
    uint32_t other_data_len_bits;
    bool     crc_present;
    uint8_t  audio_object_type;
    uint8_t  freq_index;
    uint8_t  channel_config;

    /* Telemetry counters */
    uint32_t frames_extracted;
    uint32_t oversize_substituted;
    uint32_t parse_errors;
} aac_latm_ctx_t;

typedef void (*aac_frame_sink_fn)(const uint8_t frame[AAC_FIXED_FRAME_BYTES],
                                  size_t raw_len,
                                  void *user_data);

/**
 * Initialize or reset an LATM parser context.
 */
void aac_latm_ctx_init(aac_latm_ctx_t *ctx);

/**
 * Fill an AAC_FIXED_FRAME_BYTES buffer with a valid 44.1 kHz Stereo AAC-LC
 * silent raw_data_block zero-padded to fixed frame size.
 */
void aac_fill_silent_frame(uint8_t out_frame[AAC_FIXED_FRAME_BYTES]);

/**
 * Copy and zero-pad a raw AAC-LC frame (raw_data_block) of length `raw_len` up to
 * AAC_FIXED_FRAME_BYTES. Returns false if raw_aac is NULL, raw_len == 0, or
 * raw_len > AAC_FIXED_FRAME_BYTES.
 */
bool aac_pad_raw_frame(const uint8_t *raw_aac, size_t raw_len,
                       uint8_t out_frame[AAC_FIXED_FRAME_BYTES]);

/**
 * Parse an RFC 3016 LATM AudioMuxElement payload (after RTP header removal),
 * emitting one AAC_FIXED_FRAME_BYTES frame per subframe via `sink_cb`.
 * Oversized subframes (> AAC_FIXED_FRAME_BYTES) are skipped cleanly and replaced
 * with a silent frame to preserve timeline synchronization.
 *
 * Returns number of subframes emitted, or 0 on parse error.
 */
size_t aac_latm_parse_mux(aac_latm_ctx_t *ctx,
                          const uint8_t *latm_buf,
                          size_t latm_len,
                          aac_frame_sink_fn sink_cb,
                          void *user_data);

/**
 * Strip the RTP v2 header (including CSRCs, extension, and padding) from an
 * A2DP media packet and parse the enclosed RFC 3016 LATM AudioMuxElement.
 *
 * Returns number of subframes emitted, or 0 on parse error.
 */
size_t aac_latm_parse_rtp(aac_latm_ctx_t *ctx,
                          const uint8_t *rtp_packet,
                          size_t packet_len,
                          aac_frame_sink_fn sink_cb,
                          void *user_data);

/**
 * Single-frame convenience wrapper: extract the first raw AAC-LC subframe from
 * an RTP + RFC 3016 LATM packet and pad it to AAC_FIXED_FRAME_BYTES.
 * Returns raw byte length before padding (0 on error or oversize substitution).
 */
size_t aac_latm_extract_rtp_to_fixed_frame(const uint8_t *rtp_packet,
                                           size_t packet_len,
                                           uint8_t out_frame[AAC_FIXED_FRAME_BYTES]);

/**
 * Single-frame convenience wrapper: extract the first raw AAC-LC subframe from
 * an RFC 3016 LATM AudioMuxElement buffer and pad it to AAC_FIXED_FRAME_BYTES.
 * Returns raw byte length before padding (0 on error or oversize substitution).
 */
size_t aac_latm_extract_mux_to_fixed_frame(const uint8_t *latm_buf,
                                           size_t latm_len,
                                           uint8_t out_frame[AAC_FIXED_FRAME_BYTES]);

#ifdef __cplusplus
}
#endif

#endif /* PICO_BT_USB_M4A_AAC_LATM_H */
