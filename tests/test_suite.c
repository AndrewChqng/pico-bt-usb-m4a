#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "aac_latm.h"
#include "m4a_container.h"
#include "fat32_virtual.h"
#include "stream_ringbuf.h"

/* Bitwriter helper to synthesize real bit-shifted RFC 3016 LATM packets */
typedef struct {
    uint8_t *buf;
    size_t   cap_bytes;
    size_t   bit_pos;
} bitwriter_t;

static void bw_put_bits(bitwriter_t *bw, uint32_t val, size_t nbits) {
    for (size_t i = 0; i < nbits; i++) {
        uint32_t bit = (val >> (nbits - 1U - i)) & 1U;
        size_t byte_idx = bw->bit_pos >> 3;
        size_t bit_idx = 7U - (bw->bit_pos & 7U);
        assert(byte_idx < bw->cap_bytes);
        if (bit) {
            bw->buf[byte_idx] |= (uint8_t)(1U << bit_idx);
        }
        bw->bit_pos++;
    }
}

static void bw_write_payload_len(bitwriter_t *bw, size_t len) {
    while (len >= 0xFFU) {
        bw_put_bits(bw, 0xFFU, 8U);
        len -= 0xFFU;
    }
    bw_put_bits(bw, (uint32_t)len, 8U);
}

static void bw_write_rtp_header(uint8_t *out_pkt) {
    out_pkt[0] = 0x80U; /* V=2, P=0, X=0, CC=0 */
    out_pkt[1] = 0x60U; /* PT=96 */
    out_pkt[2] = 0x00U;
    out_pkt[3] = 0x01U; /* Seq=1 */
}

static size_t build_test_rtp_latm_packet_v0(const uint8_t *const *frames,
                                            const size_t *lens,
                                            size_t num_frames,
                                            bool use_same_mux,
                                            bool ext_flag,
                                            uint8_t *out_pkt,
                                            size_t max_pkt_len) {
    assert(num_frames >= 1U);
    memset(out_pkt, 0, max_pkt_len);
    bw_write_rtp_header(out_pkt);

    bitwriter_t bw = {
        .buf = out_pkt + 12,
        .cap_bytes = max_pkt_len - 12,
        .bit_pos = 0
    };

    bw_put_bits(&bw, use_same_mux ? 1U : 0U, 1U);
    if (!use_same_mux) {
        bw_put_bits(&bw, 0U, 1U);      /* audioMuxVersion = 0 */
        bw_put_bits(&bw, 1U, 1U);      /* allStreamsSameTimeFraming = 1 */
        bw_put_bits(&bw, (uint32_t)(num_frames - 1U), 6U); /* numSubFrames */
        bw_put_bits(&bw, 0U, 4U);      /* numProgram = 0 */
        bw_put_bits(&bw, 0U, 3U);      /* numLayer = 0 */
        /* AudioSpecificConfig: AOT=2 (AAC-LC), freqIdx=4 (44.1kHz), ch=2 (stereo) */
        bw_put_bits(&bw, 2U, 5U);
        bw_put_bits(&bw, 4U, 4U);
        bw_put_bits(&bw, 2U, 4U);
        bw_put_bits(&bw, 0U, 1U);      /* frameLengthFlag */
        bw_put_bits(&bw, 0U, 1U);      /* dependsOnCoreCoder */
        bw_put_bits(&bw, ext_flag ? 1U : 0U, 1U); /* extensionFlag */
        if (ext_flag) {
            bw_put_bits(&bw, 0U, 1U);  /* extensionFlag3 */
        }
        bw_put_bits(&bw, 0U, 3U);      /* frameLengthType = 0 */
        bw_put_bits(&bw, 0xFFU, 8U);   /* latmBufferFullness */
        bw_put_bits(&bw, 0U, 1U);      /* otherDataPresent = 0 */
        bw_put_bits(&bw, 0U, 1U);      /* crcCheckPresent = 0 */
    }

    for (size_t s = 0; s < num_frames; s++) {
        bw_write_payload_len(&bw, lens[s]);
        for (size_t i = 0; i < lens[s]; i++) {
            bw_put_bits(&bw, frames[s][i], 8U);
        }
    }

    return 12U + ((bw.bit_pos + 7U) >> 3);
}

static size_t build_test_rtp_latm_packet_v1(const uint8_t *raw_aac,
                                            size_t raw_len,
                                            uint8_t *out_pkt,
                                            size_t max_pkt_len) {
    memset(out_pkt, 0, max_pkt_len);
    bw_write_rtp_header(out_pkt);

    bitwriter_t bw = {
        .buf = out_pkt + 12,
        .cap_bytes = max_pkt_len - 12,
        .bit_pos = 0
    };

    bw_put_bits(&bw, 0U, 1U);      /* useSameStreamMux = 0 */
    bw_put_bits(&bw, 1U, 1U);      /* audioMuxVersion = 1 */
    bw_put_bits(&bw, 0U, 1U);      /* audioMuxVersionA = 0 */
    /* taraBufferFullness: bytesForValue=0 (1 byte) + 0xFF */
    bw_put_bits(&bw, 0U, 2U);
    bw_put_bits(&bw, 0xFFU, 8U);
    bw_put_bits(&bw, 1U, 1U);      /* allStreamsSameTimeFraming = 1 */
    bw_put_bits(&bw, 0U, 6U);      /* numSubFrames = 0 */
    bw_put_bits(&bw, 0U, 4U);      /* numProgram = 0 */
    bw_put_bits(&bw, 0U, 3U);      /* numLayer = 0 */
    /* ascLen = 16 bits: bytesForValue=0 (1 byte) + 16 */
    bw_put_bits(&bw, 0U, 2U);
    bw_put_bits(&bw, 16U, 8U);
    bw_put_bits(&bw, 0x1210U, 16U);/* AudioSpecificConfig */
    bw_put_bits(&bw, 0U, 3U);      /* frameLengthType = 0 */
    bw_put_bits(&bw, 0xFFU, 8U);   /* latmBufferFullness */
    bw_put_bits(&bw, 0U, 1U);      /* otherDataPresent = 0 */
    bw_put_bits(&bw, 0U, 1U);      /* crcCheckPresent = 0 */

    bw_write_payload_len(&bw, raw_len);
    for (size_t i = 0; i < raw_len; i++) {
        bw_put_bits(&bw, raw_aac[i], 8U);
    }

    return 12U + ((bw.bit_pos + 7U) >> 3);
}

typedef struct {
    uint8_t frames[4][AAC_FIXED_FRAME_BYTES];
    size_t  raw_lens[4];
    size_t  count;
} test_sink_t;

static void test_sink_cb(const uint8_t frame[AAC_FIXED_FRAME_BYTES],
                         size_t raw_len,
                         void *user_data) {
    test_sink_t *s = (test_sink_t *)user_data;
    assert(s->count < 4U);
    memcpy(s->frames[s->count], frame, AAC_FIXED_FRAME_BYTES);
    s->raw_lens[s->count] = raw_len;
    s->count++;
}

static bool tool_available(const char *name) {
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "command -v %s >/dev/null 2>&1", name);
    return system(cmd) == 0;
}

static void test_latm_stateful_parser(void) {
    printf("[1/4] Testing stateful multi-subframe RFC 3016 LATM parser...\n");

    uint8_t p0[540], p1[320], p_big[AAC_FIXED_FRAME_BYTES + 24U];
    for (size_t i = 0; i < sizeof(p0); i++) {
        p0[i] = (uint8_t)((i * 73U + 19U) & 0xFFU);
    }
    for (size_t i = 0; i < sizeof(p1); i++) {
        p1[i] = (uint8_t)((i * 37U + 5U) & 0xFFU);
    }
    memset(p_big, 0x5A, sizeof(p_big));

    uint8_t rtp_pkt[2048];
    aac_latm_ctx_t ctx;
    aac_latm_ctx_init(&ctx);

    /* A. Reject useSameStreamMux = 1 before StreamMuxConfig has been received */
    {
        const uint8_t *arr[1] = { p0 };
        size_t lens[1] = { sizeof(p0) };
        size_t pkt_len = build_test_rtp_latm_packet_v0(arr, lens, 1U, true, false,
                                                       rtp_pkt, sizeof(rtp_pkt));
        test_sink_t sink;
        memset(&sink, 0, sizeof(sink));
        assert(aac_latm_parse_rtp(&ctx, rtp_pkt, pkt_len, test_sink_cb, &sink) == 0U);
        assert(sink.count == 0U);
        assert(ctx.parse_errors == 1U);
    }

    /* B. Parse audioMuxVersion = 0 with ext_flag = 1 and 2 subframes */
    {
        const uint8_t *arr[2] = { p0, p1 };
        size_t lens[2] = { sizeof(p0), sizeof(p1) };
        size_t pkt_len = build_test_rtp_latm_packet_v0(arr, lens, 2U, false, true,
                                                       rtp_pkt, sizeof(rtp_pkt));
        test_sink_t sink;
        memset(&sink, 0, sizeof(sink));
        assert(aac_latm_parse_rtp(&ctx, rtp_pkt, pkt_len, test_sink_cb, &sink) == 2U);
        assert(sink.count == 2U);
        assert(sink.raw_lens[0] == sizeof(p0));
        assert(sink.raw_lens[1] == sizeof(p1));
        assert(memcmp(sink.frames[0], p0, sizeof(p0)) == 0);
        assert(memcmp(sink.frames[1], p1, sizeof(p1)) == 0);
        for (size_t i = sizeof(p0); i < AAC_FIXED_FRAME_BYTES; i++) {
            assert(sink.frames[0][i] == 0U);
        }
        assert(ctx.config_valid);
        assert(ctx.num_sub_frames == 1U);
    }

    /* C. Parse follow-up packet with useSameStreamMux = 1 reusing saved 2-subframe config */
    {
        const uint8_t *arr[2] = { p1, p0 };
        size_t lens[2] = { sizeof(p1), sizeof(p0) };
        size_t pkt_len = build_test_rtp_latm_packet_v0(arr, lens, 2U, true, false,
                                                       rtp_pkt, sizeof(rtp_pkt));
        test_sink_t sink;
        memset(&sink, 0, sizeof(sink));
        assert(aac_latm_parse_rtp(&ctx, rtp_pkt, pkt_len, test_sink_cb, &sink) == 2U);
        assert(memcmp(sink.frames[0], p1, sizeof(p1)) == 0);
        assert(memcmp(sink.frames[1], p0, sizeof(p0)) == 0);
    }

    /* D. Parse audioMuxVersion = 1 with explicit ascLen */
    {
        size_t pkt_len = build_test_rtp_latm_packet_v1(p0, sizeof(p0), rtp_pkt, sizeof(rtp_pkt));
        test_sink_t sink;
        memset(&sink, 0, sizeof(sink));
        assert(aac_latm_parse_rtp(&ctx, rtp_pkt, pkt_len, test_sink_cb, &sink) == 1U);
        assert(sink.raw_lens[0] == sizeof(p0));
        assert(memcmp(sink.frames[0], p0, sizeof(p0)) == 0);
        assert(ctx.audio_mux_version == 1U);
    }

    /* E. Oversized frame (> 896B) substituted cleanly with valid silent AAC-LC frame */
    {
        uint8_t silent_ref[AAC_FIXED_FRAME_BYTES];
        aac_fill_silent_frame(silent_ref);

        const uint8_t *arr[1] = { p_big };
        size_t lens[1] = { sizeof(p_big) };
        size_t pkt_len = build_test_rtp_latm_packet_v0(arr, lens, 1U, false, false,
                                                       rtp_pkt, sizeof(rtp_pkt));
        test_sink_t sink;
        memset(&sink, 0, sizeof(sink));
        assert(aac_latm_parse_rtp(&ctx, rtp_pkt, pkt_len, test_sink_cb, &sink) == 1U);
        assert(sink.raw_lens[0] == 0U);
        assert(memcmp(sink.frames[0], silent_ref, AAC_FIXED_FRAME_BYTES) == 0);
        assert(ctx.oversize_substituted == 1U);
    }

    printf("      PASS: v0/ext_flag, v1/ascLen, 2-subframe, useSameStreamMux, and oversize fallback verified.\n");
}

static void test_ringbuf_lazy_cache_and_trimming(void) {
    printf("[2/4] Testing lazy 4-frame/7-sector group cache, latency trim, overflow & idle flush...\n");
    stream_ringbuf_init();

    uint8_t frames[AAC_GROUP_FRAMES][AAC_FIXED_FRAME_BYTES];
    for (uint32_t f = 0; f < AAC_GROUP_FRAMES; f++) {
        for (size_t i = 0; i < AAC_FIXED_FRAME_BYTES; i++) {
            frames[f][i] = (uint8_t)(((f + 1U) * 41U + i * 7U) & 0xFFU);
        }
        assert(stream_ringbuf_push_frame(frames[f]));
    }
    assert(stream_ringbuf_available_frames() == AAC_GROUP_FRAMES);

    /* Expected per-sector new frames needed across phases 0..6: 1, 1, 0, 1, 0, 1, 0 */
    static const uint32_t kExpectedNeed[AAC_GROUP_SECTORS] = { 1U, 1U, 0U, 1U, 0U, 1U, 0U };
    uint8_t reassembled[AAC_GROUP_BYTES];
    uint8_t reread_sec0[DISK_SECTOR_BYTES];

    for (uint32_t s = 0; s < AAC_GROUP_SECTORS; s++) {
        stream_ringbuf_prepare_mdat_access(s, 1000U + s * 10U);
        uint32_t need = stream_ringbuf_frames_needed_for_sector(s);
        assert(need == kExpectedNeed[s]);
        fat32_read_sector(FAT32_MDAT_PAYLOAD_START_LBA + s, reassembled + s * DISK_SECTOR_BYTES);
        assert(stream_ringbuf_frames_needed_for_sector(s) == 0U);
    }

    /* Re-reading sector 0 must stay coherent and require 0 frames */
    assert(stream_ringbuf_frames_needed_for_sector(0U) == 0U);
    fat32_read_sector(FAT32_MDAT_PAYLOAD_START_LBA, reread_sec0);
    assert(memcmp(reread_sec0, reassembled, DISK_SECTOR_BYTES) == 0);

    for (uint32_t f = 0; f < AAC_GROUP_FRAMES; f++) {
        assert(memcmp(reassembled + f * AAC_FIXED_FRAME_BYTES,
                      frames[f], AAC_FIXED_FRAME_BYTES) == 0);
    }
    assert(stream_ringbuf_available_frames() == 0U);

    /* High-water latency trim (> 44 -> 4 frames on new group) */
    uint8_t dummy[AAC_FIXED_FRAME_BYTES];
    memset(dummy, 0x11, sizeof(dummy));
    for (uint32_t i = 0; i < 50U; i++) {
        assert(stream_ringbuf_push_frame(dummy));
    }
    assert(stream_ringbuf_available_frames() == 50U);
    stream_ringbuf_prepare_mdat_access(AAC_GROUP_SECTORS, 1100U);
    uint8_t sec[DISK_SECTOR_BYTES];
    stream_ringbuf_read_mdat_sector(AAC_GROUP_SECTORS, sec);
    /* Trimmed to target, then popped 1 frame for sector phase 0 */
    assert(stream_ringbuf_available_frames() == (AAC_LATENCY_TRIM_TARGET_FRAMES - 1U));

    /* Chunked sequential pause mid-group (500 ms < 1500 ms) must NOT flush or tear cache */
    for (uint32_t i = 0; i < 12U; i++) {
        assert(stream_ringbuf_push_frame(dummy));
    }
    uint32_t expected_after_push = (AAC_LATENCY_TRIM_TARGET_FRAMES - 1U) + 12U;
    assert(stream_ringbuf_available_frames() == expected_after_push);
    assert(stream_ringbuf_is_host_actively_reading(1500U));
    assert(!stream_ringbuf_is_host_actively_reading(1800U));
    stream_ringbuf_prepare_mdat_access(AAC_GROUP_SECTORS + 1U, 1600U);
    assert(stream_ringbuf_available_frames() == expected_after_push);
    assert(stream_ringbuf_frames_needed_for_sector(AAC_GROUP_SECTORS + 1U) == 1U);

    /* True seek discards backlog down to AAC_LATENCY_TRIM_TARGET_FRAMES (4) */
    stream_ringbuf_prepare_mdat_access(AAC_GROUP_SECTORS + 100U, 1700U);
    assert(stream_ringbuf_available_frames() == AAC_LATENCY_TRIM_TARGET_FRAMES);

    /* Idle gap flush (> AAC_HOST_IDLE_FLUSH_MS = 1500 ms) drops stale frames completely */
    for (uint32_t i = 0; i < 12U; i++) {
        assert(stream_ringbuf_push_frame(dummy));
    }
    assert(stream_ringbuf_available_frames() == (AAC_LATENCY_TRIM_TARGET_FRAMES + 12U));
    stream_ringbuf_prepare_mdat_access(AAC_GROUP_SECTORS + 101U, 1700U + AAC_HOST_IDLE_FLUSH_MS + 50U);
    assert(stream_ringbuf_available_frames() == 0U);

    /* Overflow flag recovery drops frozen stale frames completely */
    while (stream_ringbuf_push_frame(dummy)) {
    }
    assert(stream_ringbuf_available_frames() == AAC_RINGBUF_CAPACITY_FRAMES);
    stream_ringbuf_prepare_mdat_access(AAC_GROUP_SECTORS + 102U, 3400U);
    assert(stream_ringbuf_available_frames() == 0U);

    stream_stats_t st;
    stream_ringbuf_get_stats(&st);
    assert(st.overflow_drops == 1U);
    assert(st.latency_trims >= 4U);

    printf("      PASS: Lazy group cache (1,1,0,1,0,1,0), trim, chunked pause, seek, idle & overflow recovery verified.\n");
}

static void test_fat32_and_vfat_geometry(void) {
    printf("[3/4] Validating 512 MiB virtual FAT32 + VFAT LFN ('BT_Audio.m4a')...\n");
    uint8_t sec[DISK_SECTOR_BYTES];
    uint8_t sec2[DISK_SECTOR_BYTES];

    /* MBR check */
    fat32_read_sector(0U, sec);
    assert(sec[510] == 0x55U && sec[511] == 0xAAU);
    assert(sec[446 + 4] == 0x0CU);
    /* Non-zero start/end CHS */
    assert(sec[446 + 2] != 0U && sec[446 + 6] != 0U);

    /* BPB and backup BPB match */
    fat32_read_sector(FAT32_PARTITION_START_LBA, sec);
    fat32_read_sector(FAT32_PARTITION_START_LBA + 6U, sec2);
    assert(sec[510] == 0x55U && sec[511] == 0xAAU);
    assert(memcmp(sec, sec2, DISK_SECTOR_BYTES) == 0);

    /* FAT1 and FAT2 match at start and end of file chain */
    uint32_t last_fat_sec = FAT32_FILE_LAST_CLUSTER / 128U;
    fat32_read_sector(FAT32_FAT1_START_LBA, sec);
    fat32_read_sector(FAT32_FAT2_START_LBA, sec2);
    assert(memcmp(sec, sec2, DISK_SECTOR_BYTES) == 0);

    fat32_read_sector(FAT32_FAT1_START_LBA + last_fat_sec, sec);
    fat32_read_sector(FAT32_FAT2_START_LBA + last_fat_sec, sec2);
    assert(memcmp(sec, sec2, DISK_SECTOR_BYTES) == 0);
    uint32_t end_off = (FAT32_FILE_LAST_CLUSTER % 128U) * 4U;
    uint32_t eoc = (uint32_t)sec[end_off] |
                   ((uint32_t)sec[end_off + 1] << 8) |
                   ((uint32_t)sec[end_off + 2] << 16) |
                   ((uint32_t)sec[end_off + 3] << 24);
    assert(eoc == 0x0FFFFFFFU);

    /* Root Dir: Volume label (0), VFAT LFN (32), 8.3 entry (64) */
    fat32_read_sector(FAT32_ROOT_DIR_START_LBA, sec);
    assert(sec[11] == 0x08U);
    assert(sec[32] == 0x41U && sec[32 + 11] == 0x0FU && sec[32 + 13] == 0xEBU);
    assert(memcmp(sec + 64, "BT_AUDIOM4A", 11) == 0);
    uint32_t dir_file_size = (uint32_t)sec[64 + 28] |
                             ((uint32_t)sec[64 + 29] << 8) |
                             ((uint32_t)sec[64 + 30] << 16) |
                             ((uint32_t)sec[64 + 31] << 24);
    assert(dir_file_size == M4A_FILE_TOTAL_BYTES);

    /* Verify full 310,272-frame procedural M4A header boundaries */
    uint8_t hdr0[DISK_SECTOR_BYTES];
    uint8_t hdr_last[DISK_SECTOR_BYTES];
    fat32_read_sector(FAT32_FILE_START_LBA, hdr0);
    assert(memcmp(hdr0 + 4, "ftypM4A ", 8) == 0);
    fat32_read_sector(FAT32_FILE_START_LBA + M4A_HEADER_SECTORS - 1U, hdr_last);
    assert(memcmp(hdr_last + DISK_SECTOR_BYTES - 4U, "mdat", 4) == 0);

    /* Run fsck.fat and mdir on a sparse partition dump when available */
    if (tool_available("fsck.fat") && tool_available("mdir")) {
        const char *tmp_fat = "/tmp/pico_bt_usb_part.fat";
        FILE *ffat = fopen(tmp_fat, "wb");
        assert(ffat != NULL);
        uint32_t meta_sectors = (FAT32_DATA_START_LBA - FAT32_PARTITION_START_LBA) + 32U;
        for (uint32_t i = 0; i < meta_sectors; i++) {
            fat32_read_sector(FAT32_PARTITION_START_LBA + i, sec);
            assert(fwrite(sec, 1, DISK_SECTOR_BYTES, ffat) == DISK_SECTOR_BYTES);
        }
        assert(fseeko(ffat, (off_t)FAT32_PARTITION_TOTAL_SECTORS * DISK_SECTOR_BYTES - 1, SEEK_SET) == 0);
        assert(fputc(0, ffat) == 0);
        fclose(ffat);

        assert(system("fsck.fat -n /tmp/pico_bt_usb_part.fat >/dev/null") == 0);
        int mdir_rc = system("mdir -i /tmp/pico_bt_usb_part.fat | grep -q 'BT_Audio.m4a'");
        remove(tmp_fat);
        assert(mdir_rc == 0);
        printf("      PASS: FAT32 + VFAT LFN verified by fsck.fat and mdir (size = %u bytes).\n",
               dir_file_size);
    } else {
        printf("      PASS: FAT32 + VFAT LFN geometry verified (size = %u bytes; fsck.fat/mdir skipped).\n",
               dir_file_size);
    }
}

static void test_m4a_end_to_end_decoders(void) {
    printf("[4/4] End-to-end: 50-frame FFmpeg AAC -> RTP/LATM -> RingBuf -> M4A -> decoders...\n");
    const char *tmp_adts = "/tmp/pico_bt_usb_sine.aac";
    const char *tmp_m4a  = "/tmp/pico_bt_usb_test.m4a";

    /* Generate 50 frames of 440 Hz Stereo AAC-LC @ 192 kbps (includes ~796B transient frame) */
    int gen_rc = system("ffmpeg -y -v error -f lavfi -i sine=frequency=440:sample_rate=44100 "
                        "-ac 2 -frames:a 50 -c:a aac -b:a 192k /tmp/pico_bt_usb_sine.aac");
    assert(gen_rc == 0);

    FILE *f_adts = fopen(tmp_adts, "rb");
    assert(f_adts != NULL);
    uint8_t adts_buf[65536];
    size_t adts_len = fread(adts_buf, 1, sizeof(adts_buf), f_adts);
    fclose(f_adts);
    remove(tmp_adts);
    assert(adts_len > 7U);

    stream_ringbuf_init();
    aac_latm_ctx_t latm_ctx;
    aac_latm_ctx_init(&latm_ctx);

    size_t pos = 0U;
    uint32_t pushed = 0U;
    size_t max_raw_len = 0U;
    uint8_t rtp_pkt[2048];
    uint8_t fixed_frame[AAC_FIXED_FRAME_BYTES];

    while (pos + 7U <= adts_len) {
        size_t frm_len = ((size_t)(adts_buf[pos + 3] & 0x03U) << 11) |
                         ((size_t)adts_buf[pos + 4] << 3) |
                         ((size_t)adts_buf[pos + 5] >> 5);
        assert(frm_len > 7U && pos + frm_len <= adts_len);
        const uint8_t *raw_aac = adts_buf + pos + 7U;
        size_t raw_len = frm_len - 7U;
        if (raw_len > max_raw_len) {
            max_raw_len = raw_len;
        }
        assert(raw_len <= AAC_FIXED_FRAME_BYTES);

        const uint8_t *arr[1] = { raw_aac };
        size_t lens[1] = { raw_len };
        size_t pkt_len = build_test_rtp_latm_packet_v0(arr, lens, 1U, pushed > 0U, false,
                                                       rtp_pkt, sizeof(rtp_pkt));

        test_sink_t sink;
        memset(&sink, 0, sizeof(sink));
        assert(aac_latm_parse_rtp(&latm_ctx, rtp_pkt, pkt_len, test_sink_cb, &sink) == 1U);
        assert(sink.raw_lens[0] == raw_len);
        memcpy(fixed_frame, sink.frames[0], AAC_FIXED_FRAME_BYTES);
        assert(stream_ringbuf_push_frame(fixed_frame));

        pushed++;
        pos += frm_len;
    }

    /* Append silent underrun frames and round up to a 4-frame group boundary */
    uint32_t total_frames = pushed + 4U;
    while ((total_frames % AAC_GROUP_FRAMES) != 0U) {
        total_frames++;
    }

    /* Use procedural explicit-stsz layout (header = 4096 bytes for this test stream) */
    m4a_layout_t layout;
    assert(m4a_init_layout(&layout, total_frames, 4096U));

    FILE *fp = fopen(tmp_m4a, "wb");
    assert(fp != NULL);
    uint8_t sec[DISK_SECTOR_BYTES];
    for (uint32_t s = 0; s < (layout.header_bytes / DISK_SECTOR_BYTES); s++) {
        m4a_read_layout_header_sector(&layout, s, sec);
        assert(fwrite(sec, 1, DISK_SECTOR_BYTES, fp) == DISK_SECTOR_BYTES);
    }
    uint32_t mdat_sectors = (total_frames * AAC_FIXED_FRAME_BYTES) / DISK_SECTOR_BYTES;
    for (uint32_t s = 0; s < mdat_sectors; s++) {
        fat32_read_sector(FAT32_MDAT_PAYLOAD_START_LBA + s, sec);
        assert(fwrite(sec, 1, DISK_SECTOR_BYTES, fp) == DISK_SECTOR_BYTES);
    }
    fclose(fp);

    /* Verify with FFmpeg (float) and FFmpeg (aac_fixed) */
    assert(system("ffmpeg -v error -i /tmp/pico_bt_usb_test.m4a -f null -") == 0);
    assert(system("ffmpeg -v error -c:a aac_fixed -i /tmp/pico_bt_usb_test.m4a -f null -") == 0);

    /* Verify ffprobe stream parameters and udta tags */
    assert(system("ffprobe -v error -show_entries format_tags=title,artist:stream=codec_name,sample_rate,channels,bit_rate "
                  "-of compact /tmp/pico_bt_usb_test.m4a | grep -q 'sample_rate=44100'") == 0);
    assert(system("ffprobe -v error -show_entries format_tags=title,artist "
                  "-of compact /tmp/pico_bt_usb_test.m4a | grep -q 'tag:title=Bluetooth Audio'") == 0);
    assert(system("ffprobe -v error -show_entries stream=bit_rate "
                  "-of compact /tmp/pico_bt_usb_test.m4a | grep -q 'bit_rate=308700'") == 0);

    /* Verify with strict embedded-style MP4 parser (FAAD2) when available */
    if (tool_available("faad")) {
        int faad_rc = system("faad -w /tmp/pico_bt_usb_test.m4a >/dev/null 2>&1");
        assert(faad_rc == 0);
    }

    remove(tmp_m4a);
    printf("      PASS: Decoded %u frames (max raw=%zu B) via ffmpeg, aac_fixed, ffprobe%s.\n",
           total_frames, max_raw_len, tool_available("faad") ? " and faad" : "");
}

int main(void) {
    test_latm_stateful_parser();
    test_ringbuf_lazy_cache_and_trimming();
    test_fat32_and_vfat_geometry();
    test_m4a_end_to_end_decoders();
    printf("\nAll verification checks passed!\n");
    return 0;
}
