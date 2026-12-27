#include "aac_latm.h"
#include <string.h>

/*
 * Minimal valid 44.1 kHz Stereo AAC-LC silent raw_data_block (6 bytes):
 * ID_CPE (Channel Pair Element) + zeroed ICS + ID_END (0b111) byte-aligned.
 * Verified with FFmpeg (aac & aac_fixed), FAAD2, and GStreamer.
 */
static const uint8_t kSilentAacLcStereo44k1[6] = {
    0x21, 0x10, 0x04, 0x60, 0x8C, 0x1C
};

typedef struct {
    const uint8_t *data;
    size_t total_bits;
    size_t bit_pos;
} bitreader_t;

static inline bool br_has_bits(const bitreader_t *br, size_t nbits) {
    return nbits <= (br->total_bits - br->bit_pos);
}

static uint32_t br_read_bits(bitreader_t *br, size_t nbits) {
    uint32_t val = 0;
    for (size_t i = 0; i < nbits; i++) {
        size_t byte_idx = br->bit_pos >> 3;
        size_t bit_idx = 7U - (br->bit_pos & 7U);
        uint32_t bit = (br->data[byte_idx] >> bit_idx) & 1U;
        val = (val << 1) | bit;
        br->bit_pos++;
    }
    return val;
}

static bool br_skip_bits(bitreader_t *br, size_t nbits) {
    if (!br_has_bits(br, nbits)) {
        return false;
    }
    br->bit_pos += nbits;
    return true;
}

static void br_read_bytes(bitreader_t *br, uint8_t *dst, size_t count) {
    size_t byte_idx = br->bit_pos >> 3;
    unsigned shift = (unsigned)(br->bit_pos & 7U);

    if (shift == 0U) {
        memcpy(dst, br->data + byte_idx, count);
    } else {
        unsigned rshift = 8U - shift;
        for (size_t i = 0; i < count; i++) {
            dst[i] = (uint8_t)((br->data[byte_idx + i] << shift) |
                               (br->data[byte_idx + i + 1U] >> rshift));
        }
    }
    br->bit_pos += count * 8U;
}

/* ISO/IEC 14496-3 LatmGetValue() helper */
static uint32_t latm_get_value(bitreader_t *br, bool *ok) {
    if (!br_has_bits(br, 2U)) {
        *ok = false;
        return 0;
    }
    uint32_t bytes_for_value = br_read_bits(br, 2U);
    uint32_t value = 0;
    for (uint32_t i = 0; i <= bytes_for_value; i++) {
        if (!br_has_bits(br, 8U)) {
            *ok = false;
            return 0;
        }
        value = (value << 8) | br_read_bits(br, 8U);
    }
    return value;
}

/* Skip ISO/IEC 14496-3 program_config_element() when channelConfiguration == 0 */
static bool skip_program_config_element(bitreader_t *br) {
    size_t pce_start = br->bit_pos;

    /* element_instance_tag(4) + object_type(2) + sf_idx(4) */
    if (!br_skip_bits(br, 10U)) {
        return false;
    }
    if (!br_has_bits(br, 4U + 4U + 4U + 2U + 3U + 4U)) {
        return false;
    }
    uint32_t num_front = br_read_bits(br, 4U);
    uint32_t num_side  = br_read_bits(br, 4U);
    uint32_t num_back  = br_read_bits(br, 4U);
    uint32_t num_lfe   = br_read_bits(br, 2U);
    uint32_t num_assoc = br_read_bits(br, 3U);
    uint32_t num_cc    = br_read_bits(br, 4U);

    if (!br_has_bits(br, 1U)) {
        return false;
    }
    if (br_read_bits(br, 1U) && !br_skip_bits(br, 4U)) { /* mono_mixdown */
        return false;
    }
    if (!br_has_bits(br, 1U)) {
        return false;
    }
    if (br_read_bits(br, 1U) && !br_skip_bits(br, 4U)) { /* stereo_mixdown */
        return false;
    }
    if (!br_has_bits(br, 1U)) {
        return false;
    }
    if (br_read_bits(br, 1U) && !br_skip_bits(br, 3U)) { /* matrix_mixdown */
        return false;
    }

    size_t element_bits = (size_t)(num_front + num_side + num_back + num_cc) * 5U +
                          (size_t)(num_lfe + num_assoc) * 4U;
    if (!br_skip_bits(br, element_bits)) {
        return false;
    }

    /* Byte-align relative to PCE start */
    size_t rem = (br->bit_pos - pce_start) & 7U;
    if (rem != 0U && !br_skip_bits(br, 8U - rem)) {
        return false;
    }

    if (!br_has_bits(br, 8U)) {
        return false;
    }
    uint32_t comment_field_bytes = br_read_bits(br, 8U);
    return br_skip_bits(br, (size_t)comment_field_bytes * 8U);
}

/* Parse AudioSpecificConfig inside StreamMuxConfig (audioMuxVersion == 0) */
static bool parse_audio_specific_config(bitreader_t *br, aac_latm_ctx_t *ctx) {
    if (!br_has_bits(br, 5U)) {
        return false;
    }
    uint32_t audio_object_type = br_read_bits(br, 5U);
    if (audio_object_type == 31U) {
        if (!br_has_bits(br, 6U)) {
            return false;
        }
        audio_object_type = 32U + br_read_bits(br, 6U);
    }

    if (!br_has_bits(br, 4U)) {
        return false;
    }
    uint32_t freq_idx = br_read_bits(br, 4U);
    if (freq_idx == 0x0FU) {
        if (!br_skip_bits(br, 24U)) {
            return false;
        }
    }

    if (!br_has_bits(br, 4U)) {
        return false;
    }
    uint32_t channel_config = br_read_bits(br, 4U);

    ctx->audio_object_type = (uint8_t)audio_object_type;
    ctx->freq_index        = (uint8_t)freq_idx;
    ctx->channel_config    = (uint8_t)channel_config;

    /* GASpecificConfig (ISO/IEC 14496-3 Table 4.1) */
    switch (audio_object_type) {
        case 1U:  case 2U:  case 3U:  case 4U:
        case 6U:  case 7U:  case 17U: case 19U:
        case 20U: case 21U: case 22U: case 23U: {
            if (!br_has_bits(br, 3U)) {
                return false;
            }
            (void)br_read_bits(br, 1U); /* frameLengthFlag */
            uint32_t depends_on_core = br_read_bits(br, 1U);
            if (depends_on_core && !br_skip_bits(br, 14U)) {
                return false;
            }
            uint32_t ext_flag = br_read_bits(br, 1U);

            if (channel_config == 0U && !skip_program_config_element(br)) {
                return false;
            }

            if (ext_flag) {
                if (audio_object_type == 22U) {
                    if (!br_skip_bits(br, 16U)) {
                        return false;
                    }
                } else if (audio_object_type == 17U || audio_object_type == 19U ||
                           audio_object_type == 20U || audio_object_type == 23U) {
                    if (!br_skip_bits(br, 3U)) {
                        return false;
                    }
                }
                if (!br_skip_bits(br, 1U)) { /* extensionFlag3 */
                    return false;
                }
            }
            break;
        }
        default:
            return false;
    }

    return true;
}

void aac_latm_ctx_init(aac_latm_ctx_t *ctx) {
    if (!ctx) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
}

void aac_fill_silent_frame(uint8_t out_frame[AAC_FIXED_FRAME_BYTES]) {
    memcpy(out_frame, kSilentAacLcStereo44k1, sizeof(kSilentAacLcStereo44k1));
    memset(out_frame + sizeof(kSilentAacLcStereo44k1), 0,
           AAC_FIXED_FRAME_BYTES - sizeof(kSilentAacLcStereo44k1));
}

bool aac_pad_raw_frame(const uint8_t *raw_aac, size_t raw_len,
                       uint8_t out_frame[AAC_FIXED_FRAME_BYTES]) {
    if (!raw_aac || raw_len == 0U || raw_len > AAC_FIXED_FRAME_BYTES) {
        return false;
    }
    memcpy(out_frame, raw_aac, raw_len);
    if (raw_len < AAC_FIXED_FRAME_BYTES) {
        memset(out_frame + raw_len, 0, AAC_FIXED_FRAME_BYTES - raw_len);
    }
    return true;
}

size_t aac_latm_parse_mux(aac_latm_ctx_t *ctx,
                          const uint8_t *latm_buf,
                          size_t latm_len,
                          aac_frame_sink_fn sink_cb,
                          void *user_data) {
    if (!ctx || !latm_buf || latm_len < 2U || !sink_cb) {
        if (ctx) {
            ctx->parse_errors++;
        }
        return 0;
    }

    bitreader_t br = {
        .data = latm_buf,
        .total_bits = latm_len * 8U,
        .bit_pos = 0
    };

    /* AudioMuxElement(muxConfigPresent = 1) */
    uint32_t use_same_stream_mux = br_read_bits(&br, 1U);
    if (!use_same_stream_mux) {
        if (!br_has_bits(&br, 1U)) {
            ctx->parse_errors++;
            return 0;
        }
        uint32_t audio_mux_version = br_read_bits(&br, 1U);
        uint32_t audio_mux_version_a = 0;
        if (audio_mux_version == 1U) {
            if (!br_has_bits(&br, 1U)) {
                ctx->parse_errors++;
                return 0;
            }
            audio_mux_version_a = br_read_bits(&br, 1U);
        }
        if (audio_mux_version_a != 0U) {
            ctx->parse_errors++;
            return 0;
        }

        bool ok = true;
        if (audio_mux_version == 1U) {
            (void)latm_get_value(&br, &ok); /* taraBufferFullness */
            if (!ok) {
                ctx->parse_errors++;
                return 0;
            }
        }

        if (!br_has_bits(&br, 1U + 6U + 4U + 3U)) {
            ctx->parse_errors++;
            return 0;
        }
        uint32_t all_same_time_framing = br_read_bits(&br, 1U);
        uint32_t num_sub_frames = br_read_bits(&br, 6U);
        uint32_t num_program = br_read_bits(&br, 4U);
        uint32_t num_layer = br_read_bits(&br, 3U);

        if (!all_same_time_framing || num_sub_frames > 15U ||
            num_program != 0U || num_layer != 0U) {
            ctx->parse_errors++;
            return 0;
        }

        if (audio_mux_version == 0U) {
            if (!parse_audio_specific_config(&br, ctx)) {
                ctx->parse_errors++;
                return 0;
            }
        } else {
            uint32_t asc_len = latm_get_value(&br, &ok);
            if (!ok || !br_skip_bits(&br, asc_len)) {
                ctx->parse_errors++;
                return 0;
            }
        }

        if (!br_has_bits(&br, 3U)) {
            ctx->parse_errors++;
            return 0;
        }
        uint32_t frame_length_type = br_read_bits(&br, 3U);
        if (frame_length_type != 0U) {
            ctx->parse_errors++;
            return 0;
        }
        /* latmBufferFullness (8 bits) */
        if (!br_skip_bits(&br, 8U)) {
            ctx->parse_errors++;
            return 0;
        }

        /* otherDataPresent (1 bit) */
        if (!br_has_bits(&br, 1U)) {
            ctx->parse_errors++;
            return 0;
        }
        uint32_t other_data_present = br_read_bits(&br, 1U);
        uint32_t other_data_len_bits = 0;
        if (other_data_present) {
            if (audio_mux_version == 1U) {
                other_data_len_bits = latm_get_value(&br, &ok);
                if (!ok) {
                    ctx->parse_errors++;
                    return 0;
                }
            } else {
                uint32_t esc = 0;
                do {
                    if (!br_has_bits(&br, 9U)) {
                        ctx->parse_errors++;
                        return 0;
                    }
                    esc = br_read_bits(&br, 1U);
                    uint32_t byte_len = br_read_bits(&br, 8U);
                    other_data_len_bits = (other_data_len_bits << 8) | byte_len;
                } while (esc);
            }
        }

        /* crcCheckPresent (1 bit) */
        if (!br_has_bits(&br, 1U)) {
            ctx->parse_errors++;
            return 0;
        }
        uint32_t crc_present = br_read_bits(&br, 1U);
        if (crc_present && !br_skip_bits(&br, 8U)) {
            ctx->parse_errors++;
            return 0;
        }

        ctx->config_valid        = true;
        ctx->audio_mux_version   = (uint8_t)audio_mux_version;
        ctx->num_sub_frames      = (uint8_t)num_sub_frames;
        ctx->frame_length_type   = (uint8_t)frame_length_type;
        ctx->other_data_present  = (other_data_present != 0U);
        ctx->other_data_len_bits = other_data_len_bits;
        ctx->crc_present         = (crc_present != 0U);
    } else if (!ctx->config_valid) {
        ctx->parse_errors++;
        return 0;
    }

    /* Extract each subframe (0 .. ctx->num_sub_frames) */
    size_t emitted = 0;
    uint8_t frame_buf[AAC_FIXED_FRAME_BYTES];

    for (uint8_t sf = 0; sf <= ctx->num_sub_frames; sf++) {
        size_t payload_len = 0;
        uint32_t tmp = 0;
        do {
            if (!br_has_bits(&br, 8U)) {
                ctx->parse_errors++;
                return emitted;
            }
            tmp = br_read_bits(&br, 8U);
            payload_len += tmp;
            /* Prevent integer/buffer overflow against remaining packet bits */
            size_t rem_bytes = (br.total_bits - br.bit_pos) >> 3;
            if (payload_len > rem_bytes) {
                ctx->parse_errors++;
                return emitted;
            }
        } while (tmp == 0xFFU);

        if (payload_len == 0U || !br_has_bits(&br, payload_len * 8U)) {
            ctx->parse_errors++;
            return emitted;
        }

        if (payload_len <= AAC_FIXED_FRAME_BYTES) {
            br_read_bytes(&br, frame_buf, payload_len);
            if (payload_len < AAC_FIXED_FRAME_BYTES) {
                memset(frame_buf + payload_len, 0, AAC_FIXED_FRAME_BYTES - payload_len);
            }
            ctx->frames_extracted++;
            sink_cb(frame_buf, payload_len, user_data);
        } else {
            /* Oversized frame: skip cleanly and substitute silence to stay in sync */
            br.bit_pos += payload_len * 8U;
            aac_fill_silent_frame(frame_buf);
            ctx->oversize_substituted++;
            sink_cb(frame_buf, 0U, user_data);
        }
        emitted++;

        if (ctx->other_data_present && ctx->other_data_len_bits > 0U) {
            if (!br_skip_bits(&br, ctx->other_data_len_bits)) {
                ctx->parse_errors++;
                return emitted;
            }
        }
    }

    return emitted;
}

size_t aac_latm_parse_rtp(aac_latm_ctx_t *ctx,
                          const uint8_t *rtp_packet,
                          size_t packet_len,
                          aac_frame_sink_fn sink_cb,
                          void *user_data) {
    if (!ctx || !rtp_packet || packet_len <= 12U || !sink_cb) {
        if (ctx) {
            ctx->parse_errors++;
        }
        return 0;
    }

    uint8_t v_p_x_cc = rtp_packet[0];
    if ((v_p_x_cc >> 6) != 2U) {
        ctx->parse_errors++;
        return 0;
    }

    size_t rtp_hdr_len = 12U + (size_t)(v_p_x_cc & 0x0FU) * 4U;
    if (packet_len <= rtp_hdr_len) {
        ctx->parse_errors++;
        return 0;
    }

    if (v_p_x_cc & 0x10U) {
        if (packet_len < rtp_hdr_len + 4U) {
            ctx->parse_errors++;
            return 0;
        }
        uint16_t ext_words = (uint16_t)(((uint16_t)rtp_packet[rtp_hdr_len + 2] << 8) |
                                        rtp_packet[rtp_hdr_len + 3]);
        rtp_hdr_len += 4U + (size_t)ext_words * 4U;
    }

    size_t payload_end = packet_len;
    if (v_p_x_cc & 0x20U) {
        uint8_t pad_bytes = rtp_packet[packet_len - 1];
        if (pad_bytes == 0U || rtp_hdr_len + pad_bytes >= packet_len) {
            ctx->parse_errors++;
            return 0;
        }
        payload_end -= pad_bytes;
    }

    if (payload_end <= rtp_hdr_len) {
        ctx->parse_errors++;
        return 0;
    }

    return aac_latm_parse_mux(ctx,
                              rtp_packet + rtp_hdr_len,
                              payload_end - rtp_hdr_len,
                              sink_cb,
                              user_data);
}

typedef struct {
    uint8_t *dst;
    size_t   raw_len;
    bool     captured;
} single_capture_t;

static void capture_first_frame(const uint8_t frame[AAC_FIXED_FRAME_BYTES],
                                size_t raw_len,
                                void *user_data) {
    single_capture_t *cap = (single_capture_t *)user_data;
    if (!cap->captured) {
        memcpy(cap->dst, frame, AAC_FIXED_FRAME_BYTES);
        cap->raw_len = raw_len;
        cap->captured = true;
    }
}

size_t aac_latm_extract_mux_to_fixed_frame(const uint8_t *latm_buf,
                                           size_t latm_len,
                                           uint8_t out_frame[AAC_FIXED_FRAME_BYTES]) {
    if (!out_frame) {
        return 0;
    }
    aac_latm_ctx_t ctx;
    aac_latm_ctx_init(&ctx);
    single_capture_t cap = { .dst = out_frame, .raw_len = 0, .captured = false };
    size_t count = aac_latm_parse_mux(&ctx, latm_buf, latm_len, capture_first_frame, &cap);
    return (count > 0 && cap.captured) ? cap.raw_len : 0U;
}

size_t aac_latm_extract_rtp_to_fixed_frame(const uint8_t *rtp_packet,
                                           size_t packet_len,
                                           uint8_t out_frame[AAC_FIXED_FRAME_BYTES]) {
    if (!out_frame) {
        return 0;
    }
    aac_latm_ctx_t ctx;
    aac_latm_ctx_init(&ctx);
    single_capture_t cap = { .dst = out_frame, .raw_len = 0, .captured = false };
    size_t count = aac_latm_parse_rtp(&ctx, rtp_packet, packet_len, capture_first_frame, &cap);
    return (count > 0 && cap.captured) ? cap.raw_len : 0U;
}
