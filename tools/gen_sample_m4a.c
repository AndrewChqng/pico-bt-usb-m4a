#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "aac_latm.h"
#include "m4a_container.h"

/*
 * Host utility to generate a short static BT_Audio.m4a file using the exact
 * procedural explicit-stsz container header and AAC-LC silent frame produced
 * by the Pico WH firmware. Copy the resulting file onto a normal FAT32 USB
 * thumb drive to pre-verify compatibility with your car stereo head unit.
 */
int main(int argc, char **argv) {
    const char *out_path = (argc > 1) ? argv[1] : "BT_Audio.m4a";
    const uint32_t sample_frames = 432U; /* ~10.03 s @ 44.1 kHz (multiple of 4) */
    const uint32_t header_bytes  = 4096U;

    m4a_layout_t layout;
    if (!m4a_init_layout(&layout, sample_frames, header_bytes)) {
        fprintf(stderr, "Failed to initialize M4A layout\n");
        return 1;
    }

    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        perror("fopen");
        return 1;
    }

    uint8_t sec[DISK_SECTOR_BYTES];
    uint32_t hdr_sectors = header_bytes / DISK_SECTOR_BYTES;
    for (uint32_t s = 0; s < hdr_sectors; s++) {
        m4a_read_layout_header_sector(&layout, s, sec);
        if (fwrite(sec, 1, DISK_SECTOR_BYTES, fp) != DISK_SECTOR_BYTES) {
            perror("fwrite header");
            fclose(fp);
            return 1;
        }
    }

    uint8_t silent_frame[AAC_FIXED_FRAME_BYTES];
    aac_fill_silent_frame(silent_frame);
    for (uint32_t f = 0; f < sample_frames; f++) {
        if (fwrite(silent_frame, 1, AAC_FIXED_FRAME_BYTES, fp) != AAC_FIXED_FRAME_BYTES) {
            perror("fwrite frame");
            fclose(fp);
            return 1;
        }
    }

    fclose(fp);
    printf("Generated %s (%u frames, %u bytes header, %u bytes total)\n",
           out_path,
           sample_frames,
           header_bytes,
           header_bytes + sample_frames * AAC_FIXED_FRAME_BYTES);
    return 0;
}
