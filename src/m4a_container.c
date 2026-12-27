#include "m4a_container.h"
#include <string.h>

typedef struct {
    uint8_t *buf;
    size_t   pos;
    size_t   cap;
    bool     overflow;
} box_writer_t;

static void bw_u8(box_writer_t *w, uint8_t v) {
    if (w->pos < w->cap) {
        w->buf[w->pos++] = v;
    } else {
        w->overflow = true;
    }
}

static void bw_u16be(box_writer_t *w, uint16_t v) {
    bw_u8(w, (uint8_t)(v >> 8));
    bw_u8(w, (uint8_t)(v & 0xFFU));
}

static void bw_u24be(box_writer_t *w, uint32_t v) {
    bw_u8(w, (uint8_t)((v >> 16) & 0xFFU));
    bw_u8(w, (uint8_t)((v >> 8) & 0xFFU));
    bw_u8(w, (uint8_t)(v & 0xFFU));
}

static void bw_u32be(box_writer_t *w, uint32_t v) {
    bw_u8(w, (uint8_t)((v >> 24) & 0xFFU));
    bw_u8(w, (uint8_t)((v >> 16) & 0xFFU));
    bw_u8(w, (uint8_t)((v >> 8) & 0xFFU));
    bw_u8(w, (uint8_t)(v & 0xFFU));
}

static void bw_fourcc(box_writer_t *w, const char fourcc[4]) {
    for (size_t i = 0; i < 4U; i++) {
        bw_u8(w, (uint8_t)fourcc[i]);
    }
}

static void bw_bytes(box_writer_t *w, const void *src, size_t len) {
    const uint8_t *p = (const uint8_t *)src;
    for (size_t i = 0; i < len; i++) {
        bw_u8(w, p[i]);
    }
}

static void bw_zeros(box_writer_t *w, size_t count) {
    for (size_t i = 0; i < count; i++) {
        bw_u8(w, 0U);
    }
}

static inline void put_u32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static size_t bw_begin_box(box_writer_t *w, const char fourcc[4]) {
    size_t offset = w->pos;
    bw_u32be(w, 0U);
    bw_fourcc(w, fourcc);
    return offset;
}

static void bw_end_box(box_writer_t *w, size_t box_start) {
    if (!w->overflow && box_start + 4U <= w->pos) {
        put_u32be(w->buf + box_start, (uint32_t)(w->pos - box_start));
    }
}

static void bw_unity_matrix(box_writer_t *w) {
    bw_u32be(w, 0x00010000U); bw_u32be(w, 0U);          bw_u32be(w, 0U);
    bw_u32be(w, 0U);          bw_u32be(w, 0x00010000U); bw_u32be(w, 0U);
    bw_u32be(w, 0U);          bw_u32be(w, 0U);          bw_u32be(w, 0x40000000U);
}

static void bw_itunes_tag(box_writer_t *w, const char atom[4], const char *text) {
    size_t tag = bw_begin_box(w, atom);
    {
        size_t data_box = bw_begin_box(w, "data");
        bw_u32be(w, 1U); /* UTF-8 text type */
        bw_u32be(w, 0U); /* locale = 0 */
        bw_bytes(w, text, strlen(text));
        bw_end_box(w, data_box);
    }
    bw_end_box(w, tag);
}

static void copy_region_slice(uint8_t out_sector[DISK_SECTOR_BYTES],
                              uint32_t sector_start,
                              uint32_t reg_start,
                              uint32_t reg_len,
                              const uint8_t *reg_data) {
    uint32_t sector_end = sector_start + DISK_SECTOR_BYTES;
    uint32_t reg_end = reg_start + reg_len;
    if (sector_end <= reg_start || sector_start >= reg_end) {
        return;
    }
    uint32_t copy_start = (sector_start > reg_start) ? sector_start : reg_start;
    uint32_t copy_end   = (sector_end < reg_end) ? sector_end : reg_end;
    memcpy(out_sector + (copy_start - sector_start),
           reg_data + (copy_start - reg_start),
           copy_end - copy_start);
}

bool m4a_init_layout(m4a_layout_t *layout, uint32_t total_frames, uint32_t header_bytes) {
    if (!layout || total_frames == 0U || (header_bytes % DISK_SECTOR_BYTES) != 0U) {
        return false;
    }
    if (total_frames > (0x7FFFFFFFU / AAC_FIXED_FRAME_BYTES)) {
        return false;
    }
    if (total_frames > (0x7FFFFFFFU / 4U)) {
        return false;
    }

    memset(layout, 0, sizeof(*layout));
    layout->total_frames = total_frames;
    layout->header_bytes = header_bytes;

    /* 1. Build suffix: stco (20 bytes) + udta/meta/ilst metadata */
    box_writer_t sw = {
        .buf = layout->suffix,
        .pos = 0,
        .cap = sizeof(layout->suffix),
        .overflow = false
    };

    /* stco (Chunk Offset Box, single contiguous chunk at header_bytes) */
    size_t stco = bw_begin_box(&sw, "stco");
    bw_u8(&sw, 0U);
    bw_u24be(&sw, 0U);
    bw_u32be(&sw, 1U);           /* entry_count = 1 */
    bw_u32be(&sw, header_bytes); /* chunk 1 starts immediately after header */
    bw_end_box(&sw, stco);
    const uint32_t stco_len = (uint32_t)sw.pos;

    /* udta -> meta -> hdlr('mdir','appl') -> ilst */
    size_t udta = bw_begin_box(&sw, "udta");
    {
        size_t meta = bw_begin_box(&sw, "meta");
        bw_u32be(&sw, 0U); /* version + flags */
        {
            size_t mh = bw_begin_box(&sw, "hdlr");
            bw_u32be(&sw, 0U);
            bw_u32be(&sw, 0U);
            bw_fourcc(&sw, "mdir");
            bw_fourcc(&sw, "appl");
            bw_zeros(&sw, 8U);
            bw_u8(&sw, 0U);
            bw_end_box(&sw, mh);
        }
        {
            size_t ilst = bw_begin_box(&sw, "ilst");
            bw_itunes_tag(&sw, "\xA9" "nam", "Bluetooth Audio");
            bw_itunes_tag(&sw, "\xA9" "ART", "Pico USB Bridge");
            bw_end_box(&sw, ilst);
        }
        bw_end_box(&sw, meta);
    }
    bw_end_box(&sw, udta);

    if (sw.overflow) {
        return false;
    }
    layout->suffix_len = (uint32_t)sw.pos;
    const uint32_t udta_len = layout->suffix_len - stco_len;

    /* 2. Build prefix: ftyp + moov..stsz header (sample_size=0 explicit table) */
    box_writer_t pw = {
        .buf = layout->prefix,
        .pos = 0,
        .cap = sizeof(layout->prefix),
        .overflow = false
    };

    const uint32_t duration_samples = total_frames * AAC_SAMPLES_PER_FRAME;
    const uint32_t container_bitrate =
        (AAC_FIXED_FRAME_BYTES * 8U * AAC_SAMPLE_RATE) / AAC_SAMPLES_PER_FRAME; /* 308,700 bps */
    const uint32_t stsz_table_bytes = total_frames * 4U;

    /* ftyp box (32 bytes) */
    size_t ftyp = bw_begin_box(&pw, "ftyp");
    bw_fourcc(&pw, "M4A ");
    bw_u32be(&pw, 512U);
    bw_fourcc(&pw, "M4A ");
    bw_fourcc(&pw, "mp42");
    bw_fourcc(&pw, "isom");
    bw_fourcc(&pw, "iso2");
    bw_end_box(&pw, ftyp);

    /* moov container (size patched after computing stsz table + suffix) */
    size_t moov_off = bw_begin_box(&pw, "moov");
    {
        /* mvhd (Movie Header Box, v0) */
        size_t mvhd = bw_begin_box(&pw, "mvhd");
        bw_u8(&pw, 0U);
        bw_u24be(&pw, 0U);
        bw_u32be(&pw, 0U);
        bw_u32be(&pw, 0U);
        bw_u32be(&pw, AAC_SAMPLE_RATE);
        bw_u32be(&pw, duration_samples);
        bw_u32be(&pw, 0x00010000U); /* rate = 1.0 */
        bw_u16be(&pw, 0x0100U);     /* volume = 1.0 */
        bw_zeros(&pw, 10U);
        bw_unity_matrix(&pw);
        bw_zeros(&pw, 24U);
        bw_u32be(&pw, 2U);          /* next_track_ID */
        bw_end_box(&pw, mvhd);

        size_t trak_off = bw_begin_box(&pw, "trak");
        {
            /* tkhd (Track Header Box, v0) */
            size_t tkhd = bw_begin_box(&pw, "tkhd");
            bw_u8(&pw, 0U);
            bw_u24be(&pw, 0x000007U); /* enabled | in_movie | in_preview */
            bw_u32be(&pw, 0U);
            bw_u32be(&pw, 0U);
            bw_u32be(&pw, 1U);        /* track_ID */
            bw_u32be(&pw, 0U);
            bw_u32be(&pw, duration_samples);
            bw_zeros(&pw, 8U);
            bw_u16be(&pw, 0U);        /* layer */
            bw_u16be(&pw, 0U);        /* alternate_group */
            bw_u16be(&pw, 0x0100U);   /* volume = 1.0 */
            bw_u16be(&pw, 0U);
            bw_unity_matrix(&pw);
            bw_u32be(&pw, 0U);        /* width = 0 */
            bw_u32be(&pw, 0U);        /* height = 0 */
            bw_end_box(&pw, tkhd);

            size_t mdia_off = bw_begin_box(&pw, "mdia");
            {
                /* mdhd (Media Header Box, v0) */
                size_t mdhd = bw_begin_box(&pw, "mdhd");
                bw_u8(&pw, 0U);
                bw_u24be(&pw, 0U);
                bw_u32be(&pw, 0U);
                bw_u32be(&pw, 0U);
                bw_u32be(&pw, AAC_SAMPLE_RATE);
                bw_u32be(&pw, duration_samples);
                bw_u16be(&pw, 0x55C4U); /* language = 'und' */
                bw_u16be(&pw, 0U);
                bw_end_box(&pw, mdhd);

                /* hdlr (Handler Reference Box) */
                size_t hdlr = bw_begin_box(&pw, "hdlr");
                bw_u8(&pw, 0U);
                bw_u24be(&pw, 0U);
                bw_u32be(&pw, 0U);
                bw_fourcc(&pw, "soun");
                bw_zeros(&pw, 12U);
                static const char kHdlrName[] = "SoundHandler";
                bw_bytes(&pw, kHdlrName, sizeof(kHdlrName));
                bw_end_box(&pw, hdlr);

                size_t minf_off = bw_begin_box(&pw, "minf");
                {
                    /* smhd (Sound Media Header Box) */
                    size_t smhd = bw_begin_box(&pw, "smhd");
                    bw_u8(&pw, 0U);
                    bw_u24be(&pw, 0U);
                    bw_u16be(&pw, 0U);
                    bw_u16be(&pw, 0U);
                    bw_end_box(&pw, smhd);

                    /* dinf -> dref -> url */
                    size_t dinf = bw_begin_box(&pw, "dinf");
                    {
                        size_t dref = bw_begin_box(&pw, "dref");
                        bw_u8(&pw, 0U);
                        bw_u24be(&pw, 0U);
                        bw_u32be(&pw, 1U);
                        {
                            size_t url = bw_begin_box(&pw, "url ");
                            bw_u8(&pw, 0U);
                            bw_u24be(&pw, 0x000001U); /* self-contained */
                            bw_end_box(&pw, url);
                        }
                        bw_end_box(&pw, dref);
                    }
                    bw_end_box(&pw, dinf);

                    size_t stbl_off = bw_begin_box(&pw, "stbl");
                    {
                        /* stsd -> mp4a -> esds (standard 0x80 0x80 0x80 len encoding) */
                        size_t stsd = bw_begin_box(&pw, "stsd");
                        bw_u8(&pw, 0U);
                        bw_u24be(&pw, 0U);
                        bw_u32be(&pw, 1U);
                        {
                            size_t mp4a = bw_begin_box(&pw, "mp4a");
                            bw_zeros(&pw, 6U);
                            bw_u16be(&pw, 1U);              /* data_reference_index = 1 */
                            bw_zeros(&pw, 8U);
                            bw_u16be(&pw, AAC_CHANNELS);    /* 2 channels */
                            bw_u16be(&pw, 16U);             /* 16-bit */
                            bw_u16be(&pw, 0U);
                            bw_u16be(&pw, 0U);
                            bw_u32be(&pw, AAC_SAMPLE_RATE << 16);

                            size_t esds = bw_begin_box(&pw, "esds");
                            bw_u8(&pw, 0U);
                            bw_u24be(&pw, 0U);

                            /* ES_Descriptor (tag 0x03, len 0x22 = 34) */
                            bw_u8(&pw, 0x03U);
                            bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U);
                            bw_u8(&pw, 0x22U);
                            bw_u16be(&pw, 1U); /* ES_ID = 1 */
                            bw_u8(&pw, 0x00U); /* flags */

                            /* DecoderConfigDescriptor (tag 0x04, len 0x14 = 20) */
                            bw_u8(&pw, 0x04U);
                            bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U);
                            bw_u8(&pw, 0x14U);
                            bw_u8(&pw, 0x40U); /* MPEG-4 Audio */
                            bw_u8(&pw, 0x15U); /* AudioStream (5 << 2 | 1) */
                            bw_u24be(&pw, AAC_FIXED_FRAME_BYTES * 2U); /* bufferSizeDB */
                            bw_u32be(&pw, container_bitrate);          /* maxBitrate */
                            bw_u32be(&pw, container_bitrate);          /* avgBitrate */

                            /* DecoderSpecificInfo (tag 0x05, len 0x02) */
                            bw_u8(&pw, 0x05U);
                            bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U);
                            bw_u8(&pw, 0x02U);
                            /* AudioSpecificConfig: AAC-LC (2), 44.1 kHz (4), Stereo (2) */
                            bw_u8(&pw, 0x12U);
                            bw_u8(&pw, 0x10U);

                            /* SLConfigDescriptor (tag 0x06, len 0x01) */
                            bw_u8(&pw, 0x06U);
                            bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U); bw_u8(&pw, 0x80U);
                            bw_u8(&pw, 0x01U);
                            bw_u8(&pw, 0x02U); /* predefined = MP4 */

                            bw_end_box(&pw, esds);
                            bw_end_box(&pw, mp4a);
                        }
                        bw_end_box(&pw, stsd);

                        /* stts (Decoding Time to Sample Box) */
                        size_t stts = bw_begin_box(&pw, "stts");
                        bw_u8(&pw, 0U);
                        bw_u24be(&pw, 0U);
                        bw_u32be(&pw, 1U);
                        bw_u32be(&pw, total_frames);
                        bw_u32be(&pw, AAC_SAMPLES_PER_FRAME);
                        bw_end_box(&pw, stts);

                        /* stsc (Sample To Chunk Box) */
                        size_t stsc = bw_begin_box(&pw, "stsc");
                        bw_u8(&pw, 0U);
                        bw_u24be(&pw, 0U);
                        bw_u32be(&pw, 1U);
                        bw_u32be(&pw, 1U);
                        bw_u32be(&pw, total_frames);
                        bw_u32be(&pw, 1U);
                        bw_end_box(&pw, stsc);

                        /* stsz header (20 bytes; sample_size = 0 with explicit table synthesized on read) */
                        size_t stsz_off = bw_begin_box(&pw, "stsz");
                        bw_u8(&pw, 0U);
                        bw_u24be(&pw, 0U);
                        bw_u32be(&pw, 0U);           /* sample_size = 0 (explicit entries follow) */
                        bw_u32be(&pw, total_frames); /* sample_count */
                        if (!pw.overflow) {
                            put_u32be(pw.buf + stsz_off, 20U + stsz_table_bytes);
                        }
                    }
                    if (!pw.overflow) {
                        uint32_t end = (uint32_t)pw.pos;
                        put_u32be(pw.buf + stbl_off, (end - (uint32_t)stbl_off) + stsz_table_bytes + stco_len);
                        put_u32be(pw.buf + minf_off, (end - (uint32_t)minf_off) + stsz_table_bytes + stco_len);
                        put_u32be(pw.buf + mdia_off, (end - (uint32_t)mdia_off) + stsz_table_bytes + stco_len);
                        put_u32be(pw.buf + trak_off, (end - (uint32_t)trak_off) + stsz_table_bytes + stco_len);
                        put_u32be(pw.buf + moov_off, (end - (uint32_t)moov_off) + stsz_table_bytes + stco_len + udta_len);
                    }
                }
            }
        }
    }

    if (pw.overflow) {
        return false;
    }

    layout->prefix_len     = (uint32_t)pw.pos;
    layout->stsz_table_end = layout->prefix_len + stsz_table_bytes;
    layout->free_offset    = layout->stsz_table_end + layout->suffix_len;

    if (header_bytes < 16U || layout->free_offset + 8U > header_bytes - 8U) {
        return false;
    }
    layout->free_size = (header_bytes - 8U) - layout->free_offset;
    return true;
}

void m4a_read_layout_header_sector(const m4a_layout_t *layout,
                                   uint32_t header_sector_idx,
                                   uint8_t out_sector[DISK_SECTOR_BYTES]) {
    memset(out_sector, 0, DISK_SECTOR_BYTES);
    if (!layout) {
        return;
    }

    uint32_t total_sectors = layout->header_bytes / DISK_SECTOR_BYTES;
    if (header_sector_idx >= total_sectors) {
        return;
    }

    uint32_t sector_start = header_sector_idx * DISK_SECTOR_BYTES;
    uint32_t sector_end   = sector_start + DISK_SECTOR_BYTES;

    /* Region 1: prefix [0, prefix_len) */
    copy_region_slice(out_sector, sector_start, 0U, layout->prefix_len, layout->prefix);

    /* Region 2: explicit stsz uint32_be(AAC_FIXED_FRAME_BYTES) table [prefix_len, stsz_table_end) */
    if (sector_end > layout->prefix_len && sector_start < layout->stsz_table_end) {
        static const uint8_t kEntryBe[4] = {
            (uint8_t)((AAC_FIXED_FRAME_BYTES >> 24) & 0xFFU),
            (uint8_t)((AAC_FIXED_FRAME_BYTES >> 16) & 0xFFU),
            (uint8_t)((AAC_FIXED_FRAME_BYTES >> 8) & 0xFFU),
            (uint8_t)(AAC_FIXED_FRAME_BYTES & 0xFFU)
        };
        uint32_t copy_start = (sector_start > layout->prefix_len) ? sector_start : layout->prefix_len;
        uint32_t copy_end   = (sector_end < layout->stsz_table_end) ? sector_end : layout->stsz_table_end;
        uint32_t rel_phase  = (copy_start - layout->prefix_len) & 3U;
        uint32_t dst_off    = copy_start - sector_start;
        uint32_t count      = copy_end - copy_start;

        for (uint32_t i = 0; i < count; i++) {
            out_sector[dst_off + i] = kEntryBe[(rel_phase + i) & 3U];
        }
    }

    /* Region 3: suffix [stsz_table_end, free_offset) = stco + udta */
    copy_region_slice(out_sector, sector_start,
                      layout->stsz_table_end, layout->suffix_len, layout->suffix);

    /* Region 4: free box 8-byte header [free_offset, free_offset + 8) (body is already zeroed) */
    uint8_t free_hdr[8];
    put_u32be(free_hdr, layout->free_size);
    free_hdr[4] = 'f';
    free_hdr[5] = 'r';
    free_hdr[6] = 'e';
    free_hdr[7] = 'e';
    copy_region_slice(out_sector, sector_start, layout->free_offset, 8U, free_hdr);

    /* Region 5: mdat box 8-byte header [header_bytes - 8, header_bytes) */
    uint8_t mdat_hdr[8];
    uint32_t mdat_box_size = 8U + (layout->total_frames * AAC_FIXED_FRAME_BYTES);
    put_u32be(mdat_hdr, mdat_box_size);
    mdat_hdr[4] = 'm';
    mdat_hdr[5] = 'd';
    mdat_hdr[6] = 'a';
    mdat_hdr[7] = 't';
    copy_region_slice(out_sector, sector_start, layout->header_bytes - 8U, 8U, mdat_hdr);
}

void m4a_read_header_sector(uint32_t header_sector_idx,
                            uint8_t out_sector[DISK_SECTOR_BYTES]) {
    static m4a_layout_t s_default_layout;
    static bool s_initialized = false;

    if (!s_initialized) {
        s_initialized = m4a_init_layout(&s_default_layout, M4A_TOTAL_FRAMES, M4A_HEADER_BYTES);
    }

    m4a_read_layout_header_sector(&s_default_layout, header_sector_idx, out_sector);
}
