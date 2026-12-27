#include "tusb.h"
#include "config.h"
#include "bt_a2dp_sink.h"
#include "fat32_virtual.h"
#include "stream_ringbuf.h"
#include "pico/stdlib.h"
#include <string.h>

#ifndef SCSI_CMD_VERIFY_10
#define SCSI_CMD_VERIFY_10              0x2FU
#endif
#ifndef SCSI_CMD_SYNCHRONIZE_CACHE_10
#define SCSI_CMD_SYNCHRONIZE_CACHE_10   0x35U
#endif
#ifndef SCSI_CMD_MODE_SENSE_10
#define SCSI_CMD_MODE_SENSE_10          0x5AU
#endif

static bool            g_ejected             = false;
static bool            g_cbw_active          = false;
static uint32_t        g_cbw_start_ms        = 0U;
static bool            g_sector_deadline_set = false;
static uint32_t        g_sector_wait_lba     = 0U;
static uint32_t        g_sector_wait_off     = 0U;
static absolute_time_t g_sector_deadline;

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8],
                        uint8_t product_id[16], uint8_t product_rev[4]) {
    (void)lun;
    const char vid[] = "PICO-WH ";
    const char pid[] = "BT-M4A-STREAMER ";
    const char rev[] = "1.0 ";

    memcpy(vendor_id, vid, 8);
    memcpy(product_id, pid, 16);
    memcpy(product_rev, rev, 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun) {
    if (g_ejected) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
        return false;
    }
    return true;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size) {
    (void)lun;
    *block_count = DISK_TOTAL_SECTORS;
    *block_size  = DISK_SECTOR_BYTES;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject) {
    (void)lun;
    (void)power_condition;
    if (load_eject) {
        g_ejected = !start;
    }
    return true;
}

bool tud_msc_is_writable_cb(uint8_t lun) {
    (void)lun;
    return false;
}

static void read_slice_from_lba(uint32_t lba, uint32_t off, uint8_t *dst, uint32_t len) {
    if (off == 0U && len == DISK_SECTOR_BYTES) {
        fat32_read_sector(lba, dst);
        return;
    }
    uint8_t sector_tmp[DISK_SECTOR_BYTES];
    fat32_read_sector(lba, sector_tmp);
    memcpy(dst, sector_tmp + off, len);
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                          void *buffer, uint32_t bufsize) {
    (void)lun;
    if (lba >= DISK_TOTAL_SECTORS || bufsize == 0U) {
        return -1;
    }

    uint32_t cur_lba = lba + (offset / DISK_SECTOR_BYTES);
    uint32_t cur_off = offset % DISK_SECTOR_BYTES;
    if (cur_lba >= DISK_TOTAL_SECTORS) {
        return -1;
    }

    /*
     * Fast path for non-live sectors (MBR, BPB, FAT, Root Dir, M4A header):
     * transfer full contiguous chunks at USB 12 Mbps speed, stopping before
     * crossing into the live streaming mdat region.
     */
    if (!fat32_is_live_mdat_lba(cur_lba)) {
        uint8_t *out = (uint8_t *)buffer;
        uint32_t remaining = bufsize;
        int32_t  copied = 0;

        while (remaining > 0U && cur_lba < DISK_TOTAL_SECTORS && !fat32_is_live_mdat_lba(cur_lba)) {
            uint32_t chunk = DISK_SECTOR_BYTES - cur_off;
            if (chunk > remaining) {
                chunk = remaining;
            }
            read_slice_from_lba(cur_lba, cur_off, out, chunk);
            out       += chunk;
            copied    += (int32_t)chunk;
            remaining -= chunk;
            cur_off    = 0U;
            cur_lba++;
        }
        return copied;
    }

    /*
     * Non-blocking single-sector paced path for live BT_Audio.m4a mdat sectors:
     * returning 0 yields back to TinyUSB tud_task() so EP0 control transfers stay
     * responsive while waiting for the next AAC frame (capped per CBW at 650 ms).
     */
    uint32_t now_ms = to_ms_since_boot(get_absolute_time());
    if (!g_cbw_active) {
        g_cbw_active          = true;
        g_cbw_start_ms        = now_ms;
        g_sector_deadline_set = false;
    }

    uint32_t mdat_sector_idx = cur_lba - FAT32_MDAT_PAYLOAD_START_LBA;
    if (!g_sector_deadline_set || g_sector_wait_lba != cur_lba || g_sector_wait_off != cur_off) {
        stream_ringbuf_prepare_mdat_access(mdat_sector_idx, now_ms);
        uint32_t wait_ms = bt_a2dp_is_streaming() ? USB_FRAME_WAIT_STREAMING_MS : USB_FRAME_WAIT_IDLE_MS;
        g_sector_deadline     = make_timeout_time_ms(wait_ms);
        g_sector_wait_lba     = cur_lba;
        g_sector_wait_off     = cur_off;
        g_sector_deadline_set = true;
    }

    uint32_t needed = stream_ringbuf_frames_needed_for_sector(mdat_sector_idx);
    uint32_t cbw_elapsed_ms = (uint32_t)(now_ms - g_cbw_start_ms);
    bool have_frames = (needed == 0U) || (stream_ringbuf_available_frames() >= needed);
    bool timed_out   = time_reached(g_sector_deadline) || (cbw_elapsed_ms >= USB_MAX_CBW_WAIT_MS);

    if (!have_frames && !timed_out) {
        busy_wait_us_32(150U);
        return 0;
    }

    g_sector_deadline_set = false;

    uint32_t chunk = DISK_SECTOR_BYTES - cur_off;
    if (chunk > bufsize) {
        chunk = bufsize;
    }
    read_slice_from_lba(cur_lba, cur_off, (uint8_t *)buffer, chunk);
    return (int32_t)chunk;
}

void tud_msc_read10_complete_cb(uint8_t lun) {
    (void)lun;
    g_cbw_active          = false;
    g_sector_deadline_set = false;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                           uint8_t *buffer, uint32_t bufsize) {
    (void)lun;
    (void)lba;
    (void)offset;
    (void)buffer;
    /* Virtual disk is read-only; absorb any host metadata writes gracefully */
    return (int32_t)bufsize;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16],
                        void *buffer, uint16_t bufsize) {
    switch (scsi_cmd[0]) {
        case SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL:
        case SCSI_CMD_SYNCHRONIZE_CACHE_10:
        case SCSI_CMD_VERIFY_10:
            return 0;

        case SCSI_CMD_MODE_SENSE_10: {
            static const uint8_t kModeSense10Hdr[8] = {
                0x00U, 0x06U, /* Mode Data Length = 6 */
                0x00U,        /* Medium Type */
                0x80U,        /* Device-Specific Parameter: Write Protected (WP = 1) */
                0x00U, 0x00U,
                0x00U, 0x00U  /* Block Descriptor Length = 0 */
            };
            uint16_t resp_len = (bufsize < sizeof(kModeSense10Hdr))
                                    ? bufsize
                                    : (uint16_t)sizeof(kModeSense10Hdr);
            if (buffer && resp_len > 0U) {
                memcpy(buffer, kModeSense10Hdr, resp_len);
            }
            return (int32_t)resp_len;
        }

        default:
            tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
            return -1;
    }
}
