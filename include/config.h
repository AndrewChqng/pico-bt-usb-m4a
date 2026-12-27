#ifndef PICO_BT_USB_M4A_CONFIG_H
#define PICO_BT_USB_M4A_CONFIG_H

#include <stdint.h>

/*
 * Target Head Unit Specification (Suzuki 84MS0-14E):
 * - USB 1.1/2.0 Full Speed Mass Storage Class (FAT12/16/32, VFAT)
 * - AAC (.m4a): ABR/CBR 16k - 320 kbps, 32 / 44.1 / 48 kHz
 */

/* Bluetooth Device Configuration */
#define BT_DEVICE_NAME                  "Pico-USB-Audio"
#define BT_STATUS_TIMER_MS              200U
#define BT_MAX_RECONNECT_ATTEMPTS       6U
#define BT_AVRCP_AUTO_PLAY_ON_USB_READ  1
#define BT_ACTIVE_AUDIO_TIMEOUT_MS      300U    /* Treat BT as streaming while RTP frames arrived recently */

/* Audio & AAC-LC Stream Parameters */
#define AAC_SAMPLE_RATE                 44100U
#define AAC_CHANNELS                    2U
#define AAC_SAMPLES_PER_FRAME           1024U
/* Fixed MP4 sample size in bytes:
 * 896 bytes/frame @ 44.1 kHz (1024 samples/frame) = 308,700 bps (308.7 kbps),
 * strictly below the 320 kbps hardware ceiling while fitting 256 kbps VBR iOS/Android
 * A2DP AAC frames (including transient peaks up to ~879 bytes).
 * Every 4 frames (3584 bytes) align exactly to 7 x 512-byte USB sectors.
 */
#define AAC_FIXED_FRAME_BYTES           896U
#define AAC_MAX_A2DP_BITRATE            256000U

/* Sector-to-Frame Group Alignment (4 frames = 7 sectors = 3584 bytes) */
#define AAC_GROUP_FRAMES                4U
#define AAC_GROUP_SECTORS               7U
#define AAC_GROUP_BYTES                 (AAC_GROUP_FRAMES * AAC_FIXED_FRAME_BYTES)

/* Ring Buffer, Latency Trimming & USB Read Pacing */
#define AAC_RINGBUF_CAPACITY_FRAMES     64U     /* Power of 2: 64 * 896B = 56 KB (~1.49s max buffer) */
#define AAC_LATENCY_TRIM_HIGH_FRAMES    44U     /* Trim queue when buffered depth exceeds ~1.02 s */
#define AAC_LATENCY_TRIM_TARGET_FRAMES  4U      /* Target depth after trim (1 group / ~93 ms cushion) */
#define AAC_HOST_IDLE_FLUSH_MS          1500U   /* Flush stale buffer after host read pause */
#define USB_FRAME_WAIT_STREAMING_MS     160U    /* Absorb phone BT RF burst jitter during active streaming */
#define USB_FRAME_WAIT_IDLE_US          23220U  /* Exact 1.000x real-time pacing (1024 / 44100 s) when idle */
#define USB_MAX_CBW_WAIT_MS             4500U   /* Allow full 120 KiB READ(10) CBW (3.185 s) without silence cutoff */

/* Virtual Disk Sector & FAT32 Cluster Geometry */
#define DISK_SECTOR_BYTES               512U
#define FAT32_SECTORS_PER_CLUSTER       8U      /* 4096 bytes per cluster */

/* Virtual MP4 (.m4a) Container Layout (~2 hours, explicit sample_size=0 stsz table) */
#define M4A_TOTAL_FRAMES                310272U /* 2424 * 128 frames = 2h 00m 04.7s */
#define M4A_HEADER_BYTES                1245184U /* 304 clusters (2432 sectors): ftyp+moov(stsz)+free+mdat hdr */
#define M4A_HEADER_SECTORS              (M4A_HEADER_BYTES / DISK_SECTOR_BYTES)
#define M4A_MDAT_PAYLOAD_BYTES          ((uint32_t)M4A_TOTAL_FRAMES * AAC_FIXED_FRAME_BYTES)
#define M4A_MDAT_BOX_BYTES              (8U + M4A_MDAT_PAYLOAD_BYTES)
#define M4A_FILE_TOTAL_BYTES            (M4A_HEADER_BYTES + M4A_MDAT_PAYLOAD_BYTES)
#define M4A_FILE_TOTAL_SECTORS          (M4A_FILE_TOTAL_BYTES / DISK_SECTOR_BYTES)
#define M4A_FILE_TOTAL_CLUSTERS         (M4A_FILE_TOTAL_SECTORS / FAT32_SECTORS_PER_CLUSTER)

/* Virtual FAT32 Disk Layout (512 MiB data area, 4096 bytes per cluster) */
#define FAT32_PARTITION_START_LBA       64U
#define FAT32_RESERVED_SECTORS          32U
#define FAT32_NUM_FATS                  2U
#define FAT32_TOTAL_CLUSTERS            131072U /* >= 65525 required for FAT32 */
/* Each FAT sector holds 128 32-bit entries; 132,096 >= 131,074 entries */
#define FAT32_SECTORS_PER_FAT           1032U
#define FAT32_FAT1_START_LBA            (FAT32_PARTITION_START_LBA + FAT32_RESERVED_SECTORS)
#define FAT32_FAT2_START_LBA            (FAT32_FAT1_START_LBA + FAT32_SECTORS_PER_FAT)
#define FAT32_DATA_START_LBA            (FAT32_FAT2_START_LBA + FAT32_SECTORS_PER_FAT)

/* Cluster assignments:
 * Cluster 2: Root Directory (8 sectors)
 * Cluster 3 .. (3 + M4A_FILE_TOTAL_CLUSTERS - 1): BT_Audio.m4a (8.3: BT_AUDIO.M4A)
 */
#define FAT32_ROOT_DIR_CLUSTER          2U
#define FAT32_FILE_FIRST_CLUSTER        3U
#define FAT32_FILE_LAST_CLUSTER         (FAT32_FILE_FIRST_CLUSTER + M4A_FILE_TOTAL_CLUSTERS - 1U)

#define FAT32_ROOT_DIR_START_LBA        FAT32_DATA_START_LBA
#define FAT32_FILE_START_LBA            (FAT32_DATA_START_LBA + FAT32_SECTORS_PER_CLUSTER)
#define FAT32_MDAT_PAYLOAD_START_LBA    (FAT32_FILE_START_LBA + M4A_HEADER_SECTORS)
#define FAT32_FILE_END_LBA              (FAT32_FILE_START_LBA + M4A_FILE_TOTAL_SECTORS)

#define FAT32_PARTITION_TOTAL_SECTORS   (FAT32_RESERVED_SECTORS + (FAT32_NUM_FATS * FAT32_SECTORS_PER_FAT) + (FAT32_TOTAL_CLUSTERS * FAT32_SECTORS_PER_CLUSTER))
#define DISK_TOTAL_SECTORS              (FAT32_PARTITION_START_LBA + FAT32_PARTITION_TOTAL_SECTORS)

/* Compile-time geometry and invariant assertions */
_Static_assert((AAC_RINGBUF_CAPACITY_FRAMES & (AAC_RINGBUF_CAPACITY_FRAMES - 1U)) == 0U,
               "AAC_RINGBUF_CAPACITY_FRAMES must be a power of 2");
_Static_assert(AAC_GROUP_FRAMES * AAC_FIXED_FRAME_BYTES == AAC_GROUP_SECTORS * DISK_SECTOR_BYTES,
               "AAC frame group must align exactly to USB disk sectors");
_Static_assert((M4A_HEADER_BYTES % (DISK_SECTOR_BYTES * FAT32_SECTORS_PER_CLUSTER)) == 0U,
               "M4A_HEADER_BYTES must be cluster-aligned");
_Static_assert((M4A_MDAT_PAYLOAD_BYTES % (DISK_SECTOR_BYTES * FAT32_SECTORS_PER_CLUSTER)) == 0U,
               "M4A_MDAT_PAYLOAD_BYTES must be cluster-aligned");
_Static_assert(M4A_FILE_TOTAL_BYTES < 0x7FFFFFFFU,
               "M4A_FILE_TOTAL_BYTES must stay below signed 32-bit offset limit");
_Static_assert(FAT32_TOTAL_CLUSTERS >= 65525U,
               "FAT32 requires at least 65525 data clusters");
_Static_assert(FAT32_FILE_LAST_CLUSTER < (FAT32_TOTAL_CLUSTERS + 2U),
               "Virtual M4A file must fit within FAT32 data clusters");
_Static_assert((FAT32_SECTORS_PER_FAT * 128U) >= (FAT32_TOTAL_CLUSTERS + 2U),
               "FAT must have enough entries for all data clusters");
_Static_assert(((AAC_FIXED_FRAME_BYTES * 8U * AAC_SAMPLE_RATE) / AAC_SAMPLES_PER_FRAME) <= 320000U,
               "Container bitrate must not exceed 320 kbps head-unit limit");

#endif /* PICO_BT_USB_M4A_CONFIG_H */
