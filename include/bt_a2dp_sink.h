#ifndef PICO_BT_USB_M4A_BT_A2DP_SINK_H
#define PICO_BT_USB_M4A_BT_A2DP_SINK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize CYW43439 Bluetooth Classic stack, SDP records, A2DP Sink
 * (44.1 kHz Stereo AAC-LC), AVRCP, auto-reconnect timer, and status LED.
 *
 * Returns 0 on success.
 */
int bt_a2dp_sink_init(void);

/**
 * Returns true if a remote Bluetooth A2DP source is currently connected.
 */
bool bt_a2dp_is_connected(void);

/**
 * Returns true if A2DP audio stream is in the started state.
 */
bool bt_a2dp_is_streaming(void);

/**
 * Returns true if A2DP is started AND an RTP AAC frame arrived within
 * BT_ACTIVE_AUDIO_TIMEOUT_MS (cross-core atomic check for USB MSC pacing).
 */
bool bt_a2dp_is_active_audio(uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* PICO_BT_USB_M4A_BT_A2DP_SINK_H */
