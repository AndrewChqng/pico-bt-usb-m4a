# pico-bt-usb-m4a

> [!WARNING]
> **Experimental AI-Generated Firmware**: Bench-verified on a physical Raspberry Pi Pico WH with Android A2DP `AAC-LC` over USB MSC and against `FFmpeg`, `FAAD2`, `fsck.fat`, `mdir`, and `CTest`, but **not yet tested on physical in-vehicle head-unit hardware**. It was designed, refactored, and hardened with **Antigravity (Google DeepMind)**. Use at your own risk and test at low volume before connecting to automotive audio equipment.

Raspberry Pi Pico W / WH firmware that receives Bluetooth Classic A2DP audio (`AAC-LC`) and exposes a virtual **FAT32 + VFAT USB Mass Storage** flash drive containing a single ~2-hour (`~266 MiB`) `.m4a` file (`BT_Audio.m4a` / `BT_AUDIO.M4A`) streamed on-the-fly when played by automotive head units that only support USB media files (e.g., Suzuki `84MS0-14E`).

## Target Head Unit Compatibility (`84MS0-14E`)

| Parameter | Head Unit Requirement | Firmware Implementation |
| :--- | :--- | :--- |
| **USB Class** | USB Mass Storage Class (USB 1.1/2.0 Full Speed) | TinyUSB MSC Bulk-Only Transport (`12 Mbps`), `MODE SENSE(6)/(10)`, `VERIFY(10)`, `SYNCHRONIZE CACHE(10)` |
| **Filesystem** | `FAT12 / FAT16 / FAT32 / VFAT` | Procedural `512 MiB` `FAT32` + VFAT LFN (`BT_Audio.m4a` / `BT_AUDIO.M4A`), `4 KiB` clusters, dual mirrored FATs, valid MBR CHS+LBA |
| **Codec & Container** | `AAC (.m4a)`, `16 – 320 kbps`, `32 / 44.1 / 48 kHz` | Zero-transcode `44.1 kHz` Stereo `AAC-LC` (`896 B` fixed frames = `308.7 kbps` container rate, `256 kbps` VBR A2DP ceiling) |
| **MP4 Index Format** | Strict embedded C demuxer compatibility | Explicit `sample_size = 0` `stsz` table (`1.245 MiB` faststart `moov` header, `< 1 KB` RAM), `0x808080xx` `esds`, `udta` Title/Artist tags |
| **Track Length** | `< 2 GiB` (`int32_t` parser safety) | `310,272` frames (`2h 00m 04.7s`, `279,248,896` bytes total — mounts in `~1.1 s` over FS USB) |

## Architecture

1. **Zero-Transcode Bluetooth A2DP `AAC-LC` Passthrough (Core 0)**
   - Advertises a locked `44.1 kHz` Stereo `MPEG-2/4 AAC-LC` A2DP Sink endpoint (up to `256 kbps` VBR for iOS/Android compatibility) via `BTstack` on the Pico WH's CYW43439 radio.
   - Enables HCI controller-to-host flow control (`HCI_ACL_PAYLOAD_SIZE = 920`) to prevent CYW43 shared PIO-SPI bus overruns and bound peer media MTU so raw AAC frames fit inside `896` bytes.
   - Explicitly handles `A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CAPABILITY` via `a2dp_sink_set_config_mpeg_aac(...)` so outgoing auto-reconnects succeed with AAC sources.
   - Parses stateful multi-subframe RFC 3016 LATM packets (`audioMuxVersion` 0/1, `useSameStreamMux`, `PCE`, `extensionFlag3`) in [`src/aac_latm.c`](src/aac_latm.c), gracefully substituting valid silent frames for any oversized packet.

2. **Zero-RAM Procedural Explicit-`stsz` `.m4a` & `FAT32` Synthesis**
   - [`src/m4a_container.c`](src/m4a_container.c) uses a compact `< 1 KB` `m4a_layout_t` descriptor to slice `[ftyp][moov (explicit sample_size=0 stsz + standard esds + udta/meta/ilst)][free][8B mdat hdr]` across the first `1,245,184` bytes (`304` clusters).
   - Every `4` AAC frames (`4 × 896 = 3584` bytes) align to exactly `7` USB `512`-byte sectors. [`src/stream_ringbuf.c`](src/stream_ringbuf.c) implements a power-of-2 lock-free SPSC ring buffer (`64` frames), a lazy 4-slot 7-sector group cache (`frame_loaded_mask`), high-water latency trimming (`> 44` → `4` frames), overflow recovery, and `> 1500 ms` idle flush.
   - [`src/fat32_virtual.c`](src/fat32_virtual.c) exposes a `512 MiB` read-only FAT32 partition with valid MBR CHS/LBA fields and a VFAT long filename entry (`BT_Audio.m4a`) paired with `BT_AUDIO.M4A`.

3. **Non-Blocking Single-Sector USB MSC Pacing (Core 1)**
   - [`src/usb_msc_driver.c`](src/usb_msc_driver.c) serves header/metadata sectors at full USB speed and paces live `mdat` reads one `512`-byte sector at a time, returning `0` to TinyUSB while waiting so `EP0` stays responsive (up to `160 ms` per missing frame during active BT RTP audio, exact `1.000×` `23,220 µs`/frame when idle, capped at `4500 ms` per SCSI `READ(10)` CBW so full `120 KiB` host reads never dump mid-CBW silence).
   - Core 1 completes `flash_safe_execute_core_init()` and signals Core 0 via a `semaphore_t` before BTstack TLV flash storage initializes.

4. **Pairing, Auto-Play, LED Status & UART Diagnostics**
   - Just-Works SSP pairing + legacy PIN `"0000"`, bondable by default (`Pico-USB-Audio`).
   - Bounded 6-attempt backoff auto-reconnect (`2s, 6s, 12s, 20s, 30s, 45s`) so inquiry/page scan stays responsive when the last paired phone is absent.
   - Sends `AVRCP PLAY` once when connected and the car stereo starts reading live audio sectors.
   - **Onboard LED**:
     - Fast blink (`200 ms`): disconnected / discoverable
     - Slow blink (`1000 ms`): Bluetooth connected, idle/paused
     - Solid ON: actively streaming audio
   - **UART0 Debug Console (`GP0` TX / `GP1` RX, `115200 8N1`)**: prints Bluetooth address, negotiated AAC parameters, AVRCP auto-play events, and 5-second `[STAT]` queue/LATM counters.

## Building

### Firmware (`.uf2` for Raspberry Pi Pico W / WH)

```bash
cmake -S . -B build -DPICO_BOARD=pico_w -DPICO_SDK_FETCH_FROM_GIT=ON
cmake --build build --parallel
```

Hold `BOOTSEL` while plugging the Pico WH into a computer and copy `build/pico_bt_usb_m4a.uf2` to the `RPI-RP2` drive.

### Host Verification Suite & Sample `.m4a` Generator

```bash
cmake -S . -B build-tests -DBUILD_HOST_TESTS=ON
cmake --build build-tests --parallel
ctest --test-dir build-tests --output-on-failure -V
```

## Hardware Testing Checklist

1. **Head-Unit Container Pre-Check (Optional)**: Generate a ~10 s static sample using the exact firmware header and silent frame:
   ```bash
   ./build-tests/gen_sample_m4a BT_Audio.m4a
   ```
   Copy `BT_Audio.m4a` to a normal FAT32 USB flash drive and confirm the car stereo detects, displays title `"Bluetooth Audio"`, and plays it without errors.
2. **Flash Firmware**: Copy `pico_bt_usb_m4a.uf2` from GitHub Actions artifacts (or local build) onto the Pico WH in `BOOTSEL` mode.
3. **PC Bench Test**: Plug the Pico WH into a PC. Confirm a read-only `PICO_BTAUD` FAT32 volume mounts with `BT_Audio.m4a` (`~266 MiB`). Pair a phone to `Pico-USB-Audio`, play audio, and test with low player buffering. On Linux, the default block queue (`read_ahead_kb=256`, `max_sectors_kb=120`) plus `mpv`'s default cache adds 10+ s of desktop buffering; lower them to mimic an embedded car stereo:
   ```bash
   pkexec sh -c 'echo 16 > /sys/block/sdX/queue/read_ahead_kb && echo 16 > /sys/block/sdX/queue/max_sectors_kb && echo 3 > /proc/sys/vm/drop_caches'
   mpv --no-video --cache=no --demuxer-max-bytes=16384 --demuxer-readahead-secs=0.2 --audio-buffer=0.05 --start=00:15:00 /run/media/$USER/PICO_BTAUD/BT_Audio.m4a
   ```
4. **UART Telemetry (Optional)**: Wire a 3.3 V USB-UART adapter to `GP0` (Pico TX → adapter RX) and `GND` at `115200` baud to inspect `[BT]`, `[AVRCP]`, and `[STAT]` logs (`sil`, `ovf`, `trim`, `ovsz`, `err`).
5. **Car Stereo Test**: Start at low volume. Confirm the stereo mounts `BT_Audio.m4a` within a couple of seconds, begins playing silence/live audio, and switches cleanly to Bluetooth playback when the phone streams.

## Credits & Disclaimer

- **AI-Assisted Engineering**: Designed, refactored, and hardened with assistance from **Antigravity (Google DeepMind)** (with earlier SDK/CI commits by GitHub Copilot).
- **Experimental Disclaimer**: This software is provided as an experimental open-source project "as is" without warranty of any kind. Automotive USB host implementations vary in internal buffer sizes, parser strictness, and SCSI timeout behavior; test at low volume before regular vehicle use.
