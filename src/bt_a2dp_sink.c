#include "bt_a2dp_sink.h"
#include "config.h"
#include "aac_latm.h"
#include "stream_ringbuf.h"

#include "btstack.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"
#include <stdio.h>
#include <string.h>

static uint8_t g_sdp_a2dp_sink_service_buffer[150];
static uint8_t g_sdp_avrcp_target_service_buffer[150];
static uint8_t g_sdp_avrcp_controller_service_buffer[150];
static uint8_t g_device_id_sdp_service_buffer[100];

static btstack_packet_callback_registration_t g_hci_event_callback_registration;
static btstack_timer_source_t g_status_timer;

static aac_latm_ctx_t g_latm_ctx;

static uint16_t  g_a2dp_cid             = 0U;
static uint16_t  g_avrcp_cid            = 0U;
static uint8_t   g_local_seid           = 0U;
static volatile uint8_t  g_connected          = 0U;
static volatile uint8_t  g_streaming          = 0U;
static volatile uint32_t g_has_rtp_frame      = 0U;
static volatile uint32_t g_last_rtp_frame_ms  = 0U;
static bool              g_autoplay_sent      = false;
static bool      g_led_state            = false;

static bool      g_has_last_bonded      = false;
static bd_addr_t g_last_bonded_addr;
static bool      g_reconnect_in_progress = false;
static uint8_t   g_reconnect_attempts   = 0U;
static uint32_t  g_next_reconnect_ms    = 0U;
static uint32_t  g_led_ticks            = 0U;
static uint32_t  g_telemetry_ticks      = 0U;

static const uint32_t kReconnectBackoffMs[BT_MAX_RECONNECT_ATTEMPTS] = {
    2000U, 6000U, 12000U, 20000U, 30000U, 45000U
};

/*
 * Bluetooth A2DP v1.3 Section 4.5.2: MPEG-2,4 AAC Codec Specific Information Elements (6 bytes)
 * - Octet 0: MPEG-2 AAC LC (0x80) | MPEG-4 AAC LC (0x40)
 * - Octet 1: 44.1 kHz only (bit 0 = 0x01)
 * - Octet 2: 48..96 kHz disabled (0x00) | Channels 2 Stereo only (bit 2 = 0x04)
 * - Octet 3: VBR supported (0x80) | Bitrate[22:16]
 * - Octet 4: Bitrate[15:8]
 * - Octet 5: Bitrate[7:0]
 */
static uint8_t g_media_aac_codec_capabilities[6] = {
    0xC0U,
    0x01U, /* 44100 Hz */
    0x04U, /* Stereo (2 channels) */
    (uint8_t)(0x80U | ((AAC_MAX_A2DP_BITRATE >> 16) & 0x7FU)),
    (uint8_t)((AAC_MAX_A2DP_BITRATE >> 8) & 0xFFU),
    (uint8_t)(AAC_MAX_A2DP_BITRATE & 0xFFU)
};

static uint8_t g_media_aac_codec_configuration[6];

bool bt_a2dp_is_connected(void) {
    return __atomic_load_n(&g_connected, __ATOMIC_ACQUIRE) != 0U;
}

bool bt_a2dp_is_streaming(void) {
    return __atomic_load_n(&g_streaming, __ATOMIC_ACQUIRE) != 0U;
}

bool bt_a2dp_is_active_audio(uint32_t now_ms) {
    if (__atomic_load_n(&g_streaming, __ATOMIC_ACQUIRE) == 0U) {
        return false;
    }
    if (__atomic_load_n(&g_has_rtp_frame, __ATOMIC_ACQUIRE) == 0U) {
        return false;
    }
    uint32_t last_ms = __atomic_load_n(&g_last_rtp_frame_ms, __ATOMIC_ACQUIRE);
    return (uint32_t)(now_ms - last_ms) < BT_ACTIVE_AUDIO_TIMEOUT_MS;
}

static void find_last_bonded_device(void) {
    bd_addr_t addr;
    link_key_t link_key;
    link_key_type_t type;
    btstack_link_key_iterator_t it;

    if (!gap_link_key_iterator_init(&it)) {
        return;
    }
    bool found = false;
    while (gap_link_key_iterator_get_next(&it, addr, link_key, &type)) {
        memcpy(g_last_bonded_addr, addr, sizeof(bd_addr_t));
        found = true;
    }
    gap_link_key_iterator_done(&it);
    g_has_last_bonded = found;
}

static void schedule_reconnect(uint32_t now_ms) {
    if (g_reconnect_attempts < BT_MAX_RECONNECT_ATTEMPTS) {
        g_next_reconnect_ms = now_ms + kReconnectBackoffMs[g_reconnect_attempts];
    }
}

static void status_timer_handler(btstack_timer_source_t *ts) {
    uint32_t now_ms = btstack_run_loop_get_time_ms();

    /* 3-state LED indicator:
     * - Streaming:    solid ON
     * - Connected:    slow toggle (1000 ms)
     * - Disconnected: fast blink  (200 ms)
     */
    if (g_streaming) {
        if (!g_led_state) {
            g_led_state = true;
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, 1);
        }
        g_led_ticks = 0U;
    } else if (g_connected) {
        g_led_ticks++;
        if (g_led_ticks >= 5U) { /* 5 * 200 ms = 1000 ms */
            g_led_ticks = 0U;
            g_led_state = !g_led_state;
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, g_led_state ? 1 : 0);
        }
    } else {
        g_led_ticks = 0U;
        g_led_state = !g_led_state;
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, g_led_state ? 1 : 0);
    }

    /* Bounded backoff auto-reconnect so inquiry/page scan is never starved */
    if (!g_connected && !g_reconnect_in_progress &&
        g_has_last_bonded && g_reconnect_attempts < BT_MAX_RECONNECT_ATTEMPTS &&
        (int32_t)(now_ms - g_next_reconnect_ms) >= 0) {
        uint8_t status = a2dp_sink_establish_stream(g_last_bonded_addr, &g_a2dp_cid);
        if (status == ERROR_CODE_SUCCESS) {
            g_reconnect_in_progress = true;
            g_reconnect_attempts++;
            printf("[BT] Reconnect attempt %u/%u to %s\n",
                   (unsigned)g_reconnect_attempts,
                   (unsigned)BT_MAX_RECONNECT_ATTEMPTS,
                   bd_addr_to_str(g_last_bonded_addr));
        } else {
            g_reconnect_attempts++;
            schedule_reconnect(now_ms);
            printf("[BT] Reconnect start failed (0x%02x)\n", status);
        }
    }

#if BT_AVRCP_AUTO_PLAY_ON_USB_READ
    if (g_connected && !g_streaming && g_avrcp_cid != 0U && !g_autoplay_sent &&
        stream_ringbuf_is_host_actively_reading(now_ms)) {
        uint8_t rc = avrcp_controller_play(g_avrcp_cid);
        if (rc == ERROR_CODE_SUCCESS) {
            g_autoplay_sent = true;
            printf("[AVRCP] Auto-play sent (USB host reading)\n");
        }
    }
#endif

    /* Terse UART health telemetry every 5 s while connected */
    if (g_connected) {
        g_telemetry_ticks++;
        if (g_telemetry_ticks >= 25U) { /* 25 * 200 ms = 5000 ms */
            g_telemetry_ticks = 0U;
            stream_stats_t st;
            stream_ringbuf_get_stats(&st);
            printf("[STAT] stream=%u q=%lu push=%lu pop=%lu sil=%lu ovf=%lu trim=%lu latm_ok=%lu ovsz=%lu err=%lu\n",
                   g_streaming ? 1U : 0U,
                   (unsigned long)stream_ringbuf_available_frames(),
                   (unsigned long)st.frames_pushed,
                   (unsigned long)st.frames_popped,
                   (unsigned long)st.silence_frames,
                   (unsigned long)st.overflow_drops,
                   (unsigned long)st.latency_trims,
                   (unsigned long)g_latm_ctx.frames_extracted,
                   (unsigned long)g_latm_ctx.oversize_substituted,
                   (unsigned long)g_latm_ctx.parse_errors);
        }
    } else {
        g_telemetry_ticks = 0U;
    }

    btstack_run_loop_set_timer(ts, BT_STATUS_TIMER_MS);
    btstack_run_loop_add_timer(ts);
}

static void on_latm_aac_frame(const uint8_t frame[AAC_FIXED_FRAME_BYTES],
                              size_t raw_len,
                              void *user_data) {
    (void)raw_len;
    (void)user_data;
    __atomic_store_n(&g_last_rtp_frame_ms, to_ms_since_boot(get_absolute_time()), __ATOMIC_RELEASE);
    __atomic_store_n(&g_has_rtp_frame, 1U, __ATOMIC_RELEASE);
    (void)stream_ringbuf_push_frame(frame);
}

static void a2dp_sink_media_packet_handler(uint8_t seid, uint8_t *packet, uint16_t size) {
    (void)seid;
    (void)aac_latm_parse_rtp(&g_latm_ctx, packet, size, on_latm_aac_frame, NULL);
}

static void a2dp_sink_packet_handler(uint8_t packet_type, uint16_t channel,
                                     uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET ||
        hci_event_packet_get_type(packet) != HCI_EVENT_A2DP_META) {
        return;
    }

    uint32_t now_ms = btstack_run_loop_get_time_ms();

    switch (hci_event_a2dp_meta_get_subevent_code(packet)) {
        case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED: {
            uint8_t status = a2dp_subevent_signaling_connection_established_get_status(packet);
            if (status == ERROR_CODE_SUCCESS) {
                g_a2dp_cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet);
                a2dp_subevent_signaling_connection_established_get_bd_addr(packet, g_last_bonded_addr);
                g_has_last_bonded = true;
                __atomic_store_n(&g_connected, 1U, __ATOMIC_RELEASE);
                g_reconnect_in_progress = false;
                g_reconnect_attempts = 0U;
                g_autoplay_sent = false;
                gap_discoverable_control(0);
                printf("[BT] A2DP signaling connected: %s (cid=0x%04x)\n",
                       bd_addr_to_str(g_last_bonded_addr), g_a2dp_cid);
            } else {
                g_reconnect_in_progress = false;
                g_a2dp_cid = 0U;
                gap_discoverable_control(1);
                gap_connectable_control(1);
                schedule_reconnect(now_ms);
                printf("[BT] A2DP signaling failed (0x%02x)\n", status);
            }
            break;
        }
        case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CAPABILITY: {
            uint16_t cid         = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_a2dp_cid(packet);
            uint8_t  remote_seid = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_remote_seid(packet);
            uint8_t  obj_bitmap  = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_object_type_bitmap(packet);
            uint16_t freq_bitmap = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_sampling_frequency_bitmap(packet);
            uint8_t  ch_bitmap   = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_channels_bitmap(packet);
            uint32_t remote_br   = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_bit_rate(packet);
            uint8_t  remote_vbr  = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_vbr(packet);

            bool has_44k1   = (freq_bitmap & 0x0010U) != 0U;
            bool has_stereo = (ch_bitmap & 0x04U) != 0U;
            bool has_lc     = (obj_bitmap & 0x60U) != 0U; /* MPEG-4 LC (0x20) or MPEG-2 LC (0x40) */

            if (has_44k1 && has_stereo && has_lc) {
                avdtp_configuration_mpeg_aac_t cfg;
                memset(&cfg, 0, sizeof(cfg));
                cfg.object_type        = (obj_bitmap & 0x20U) ? AVDTP_AAC_MPEG4_LC : AVDTP_AAC_MPEG2_LC;
                cfg.sampling_frequency = AAC_SAMPLE_RATE;
                cfg.channels           = AAC_CHANNELS;
                cfg.bit_rate           = (remote_br > 0U && remote_br < AAC_MAX_A2DP_BITRATE)
                                             ? remote_br
                                             : AAC_MAX_A2DP_BITRATE;
                cfg.vbr                = remote_vbr ? 1U : 0U;
                cfg.drc                = false;

                uint8_t rc = a2dp_sink_set_config_mpeg_aac(cid, g_local_seid, remote_seid, &cfg);
                printf("[BT] Set AAC config (seid=%u->%u, br=%lu, vbr=%u) rc=0x%02x\n",
                       (unsigned)g_local_seid, (unsigned)remote_seid,
                       (unsigned long)cfg.bit_rate, (unsigned)cfg.vbr, rc);
            } else {
                printf("[BT] Remote AAC caps incompatible (obj=0x%02x freq=0x%04x ch=0x%02x)\n",
                       obj_bitmap, freq_bitmap, ch_bitmap);
            }
            break;
        }
        case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CONFIGURATION: {
            uint32_t sr  = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_sampling_frequency(packet);
            uint8_t  ch  = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_num_channels(packet);
            uint32_t br  = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_bit_rate(packet);
            uint8_t  vbr = a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_vbr(packet);
            printf("[BT] AAC negotiated: %lu Hz, %u ch, %lu bps, vbr=%u\n",
                   (unsigned long)sr, (unsigned)ch, (unsigned long)br, (unsigned)vbr);
            break;
        }
        case A2DP_SUBEVENT_STREAM_ESTABLISHED: {
            uint8_t status = a2dp_subevent_stream_established_get_status(packet);
            g_reconnect_in_progress = false;
            if (status == ERROR_CODE_SUCCESS) {
                __atomic_store_n(&g_connected, 1U, __ATOMIC_RELEASE);
                g_reconnect_attempts = 0U;
                aac_latm_ctx_init(&g_latm_ctx);
                printf("[BT] A2DP stream established\n");
            } else {
                schedule_reconnect(now_ms);
                printf("[BT] A2DP stream establish failed (0x%02x)\n", status);
            }
            break;
        }
        case A2DP_SUBEVENT_STREAM_STARTED:
            __atomic_store_n(&g_has_rtp_frame, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&g_streaming, 1U, __ATOMIC_RELEASE);
            aac_latm_ctx_init(&g_latm_ctx);
            printf("[BT] A2DP stream started\n");
            break;
        case A2DP_SUBEVENT_STREAM_SUSPENDED:
        case A2DP_SUBEVENT_STREAM_STOPPED:
            __atomic_store_n(&g_streaming, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&g_has_rtp_frame, 0U, __ATOMIC_RELEASE);
            printf("[BT] A2DP stream paused/stopped\n");
            break;
        case A2DP_SUBEVENT_STREAM_RELEASED:
            __atomic_store_n(&g_streaming, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&g_has_rtp_frame, 0U, __ATOMIC_RELEASE);
            aac_latm_ctx_init(&g_latm_ctx);
            printf("[BT] A2DP stream released\n");
            break;
        case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
            __atomic_store_n(&g_streaming, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&g_has_rtp_frame, 0U, __ATOMIC_RELEASE);
            __atomic_store_n(&g_connected, 0U, __ATOMIC_RELEASE);
            g_a2dp_cid = 0U;
            g_avrcp_cid = 0U;
            g_autoplay_sent = false;
            g_reconnect_in_progress = false;
            aac_latm_ctx_init(&g_latm_ctx);
            gap_discoverable_control(1);
            gap_connectable_control(1);
            schedule_reconnect(now_ms);
            printf("[BT] A2DP signaling released\n");
            break;
        default:
            break;
    }
}

static void avrcp_packet_handler(uint8_t packet_type, uint16_t channel,
                                 uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET ||
        hci_event_packet_get_type(packet) != HCI_EVENT_AVRCP_META) {
        return;
    }

    switch (hci_event_avrcp_meta_get_subevent_code(packet)) {
        case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
            g_avrcp_cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
            avrcp_controller_enable_notification(g_avrcp_cid,
                                                 AVRCP_NOTIFICATION_EVENT_PLAYBACK_STATUS_CHANGED);
            printf("[AVRCP] Connected (cid=0x%04x)\n", g_avrcp_cid);
            break;
        case AVRCP_SUBEVENT_CONNECTION_RELEASED:
            g_avrcp_cid = 0U;
            g_autoplay_sent = false;
            printf("[AVRCP] Released\n");
            break;
        default:
            break;
    }
}

static void avrcp_controller_packet_handler(uint8_t packet_type, uint16_t channel,
                                            uint8_t *packet, uint16_t size) {
    (void)packet_type;
    (void)channel;
    (void)packet;
    (void)size;
}

static void avrcp_target_packet_handler(uint8_t packet_type, uint16_t channel,
                                        uint8_t *packet, uint16_t size) {
    (void)packet_type;
    (void)channel;
    (void)packet;
    (void)size;
}

static void hci_packet_handler(uint8_t packet_type, uint16_t channel,
                               uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET) {
        return;
    }

    switch (hci_event_packet_get_type(packet)) {
        case BTSTACK_EVENT_STATE:
            if (btstack_event_state_get_state(packet) == HCI_STATE_WORKING) {
                bd_addr_t local_addr;
                gap_local_bd_addr(local_addr);
                printf("[BT] Ready as '%s' (%s)\n", BT_DEVICE_NAME, bd_addr_to_str(local_addr));

                find_last_bonded_device();
                gap_discoverable_control(1);
                gap_connectable_control(1);
                if (g_has_last_bonded) {
                    g_reconnect_attempts = 0U;
                    schedule_reconnect(btstack_run_loop_get_time_ms());
                }
            }
            break;
        case HCI_EVENT_PIN_CODE_REQUEST: {
            bd_addr_t addr;
            hci_event_pin_code_request_get_bd_addr(packet, addr);
            gap_pin_code_response(addr, "0000");
            printf("[BT] Legacy PIN request from %s -> 0000\n", bd_addr_to_str(addr));
            break;
        }
        default:
            break;
    }
}

int bt_a2dp_sink_init(void) {
    aac_latm_ctx_init(&g_latm_ctx);

    if (cyw43_arch_init()) {
        return -1;
    }

    l2cap_init();
    sdp_init();

    /* Initialize AVDTP + A2DP Sink */
    a2dp_sink_init();
    a2dp_sink_register_packet_handler(&a2dp_sink_packet_handler);
    a2dp_sink_register_media_handler(&a2dp_sink_media_packet_handler);

    /* Create 44.1 kHz Stereo AAC-LC Stream Endpoint */
    avdtp_stream_endpoint_t *local_stream_endpoint = a2dp_sink_create_stream_endpoint(
        AVDTP_AUDIO,
        AVDTP_CODEC_MPEG_2_4_AAC,
        g_media_aac_codec_capabilities,
        sizeof(g_media_aac_codec_capabilities),
        g_media_aac_codec_configuration,
        sizeof(g_media_aac_codec_configuration)
    );
    if (!local_stream_endpoint) {
        return -2;
    }
    g_local_seid = avdtp_local_seid(local_stream_endpoint);

    /* Initialize AVRCP Controller & Target */
    avrcp_init();
    avrcp_register_packet_handler(&avrcp_packet_handler);
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(&avrcp_controller_packet_handler);
    avrcp_target_init();
    avrcp_target_register_packet_handler(&avrcp_target_packet_handler);

    /* Register SDP records */
    memset(g_sdp_a2dp_sink_service_buffer, 0, sizeof(g_sdp_a2dp_sink_service_buffer));
    a2dp_sink_create_sdp_record(g_sdp_a2dp_sink_service_buffer,
                                sdp_create_service_record_handle(),
                                AVDTP_SINK_FEATURE_MASK_HEADPHONE,
                                NULL, NULL);
    sdp_register_service(g_sdp_a2dp_sink_service_buffer);

    /* Controller sends Category 1 commands (Play/Pause) to phone media player */
    memset(g_sdp_avrcp_controller_service_buffer, 0, sizeof(g_sdp_avrcp_controller_service_buffer));
    avrcp_controller_create_sdp_record(g_sdp_avrcp_controller_service_buffer,
                                       sdp_create_service_record_handle(),
                                       AVRCP_FEATURE_MASK_CATEGORY_PLAYER_OR_RECORDER,
                                       NULL, NULL);
    sdp_register_service(g_sdp_avrcp_controller_service_buffer);

    /* Target receives Category 2 commands (Volume) */
    memset(g_sdp_avrcp_target_service_buffer, 0, sizeof(g_sdp_avrcp_target_service_buffer));
    avrcp_target_create_sdp_record(g_sdp_avrcp_target_service_buffer,
                                   sdp_create_service_record_handle(),
                                   AVRCP_FEATURE_MASK_CATEGORY_MONITOR_OR_AMPLIFIER,
                                   NULL, NULL);
    sdp_register_service(g_sdp_avrcp_target_service_buffer);

    memset(g_device_id_sdp_service_buffer, 0, sizeof(g_device_id_sdp_service_buffer));
    device_id_create_sdp_record(g_device_id_sdp_service_buffer,
                                sdp_create_service_record_handle(),
                                DEVICE_ID_VENDOR_ID_SOURCE_BLUETOOTH,
                                BLUETOOTH_COMPANY_ID_BROADCOM_CORPORATION,
                                1, 1);
    sdp_register_service(g_device_id_sdp_service_buffer);

    /* Configure GAP + Just-Works SSP pairing */
    gap_set_local_name(BT_DEVICE_NAME);
    gap_set_bondable_mode(1);
    gap_ssp_set_enable(1);
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_ssp_set_auto_accept(1);
    gap_discoverable_control(1);
    gap_connectable_control(1);
    gap_set_class_of_device(0x240414U); /* Audio/Video: Loudspeaker / Car Audio */
    gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_ROLE_SWITCH |
                                         LM_LINK_POLICY_ENABLE_SNIFF_MODE);
    gap_set_allow_role_switch(true);

    g_hci_event_callback_registration.callback = &hci_packet_handler;
    hci_add_event_handler(&g_hci_event_callback_registration);

    /* Start status LED, auto-reconnect, auto-play, and telemetry timer */
    g_status_timer.process = &status_timer_handler;
    btstack_run_loop_set_timer(&g_status_timer, BT_STATUS_TIMER_MS);
    btstack_run_loop_add_timer(&g_status_timer);

    hci_power_control(HCI_POWER_ON);
    return 0;
}
