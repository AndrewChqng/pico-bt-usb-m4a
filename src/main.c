#include "config.h"
#include "bt_a2dp_sink.h"
#include "stream_ringbuf.h"

#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "pico/flash.h"
#include "pico/sync.h"
#include "btstack_run_loop.h"
#include "tusb.h"

static semaphore_t g_core1_flash_ready;

static void core1_usb_entry(void) {
    /* Register Core 1 with flash_safe_execute before Core 0 initializes BTstack TLV */
    flash_safe_execute_core_init();
    sem_release(&g_core1_flash_ready);

    tusb_init();

    while (true) {
        tud_task();
    }
}

int main(void) {
    stdio_init_all();
    stream_ringbuf_init();

    sem_init(&g_core1_flash_ready, 0, 1);

    /* Launch USB Mass Storage device stack on Core 1 and wait for flash lockout init */
    multicore_launch_core1(core1_usb_entry);
    sem_acquire_blocking(&g_core1_flash_ready);

    /* Initialize Bluetooth Classic A2DP Sink (44.1 kHz Stereo AAC-LC) on Core 0 */
    if (bt_a2dp_sink_init() != 0) {
        while (true) {
            tight_loop_contents();
        }
    }

    btstack_run_loop_execute();
    return 0;
}
