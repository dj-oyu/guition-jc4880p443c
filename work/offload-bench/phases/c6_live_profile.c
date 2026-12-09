#include <inttypes.h>
#include <stdatomic.h>
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "vpn_rx_profile.h"

static _Atomic uint32_t sums[STAGE_COUNT];
static _Atomic uint32_t counts[STAGE_COUNT];
uint32_t vpn_probe_start(void) { return (uint32_t)esp_timer_get_time(); }

void vpn_probe_count(enum vpn_stage stage, uint32_t value)
{
    atomic_fetch_add_explicit(&sums[stage], value, memory_order_relaxed);
    atomic_fetch_add_explicit(&counts[stage], 1, memory_order_relaxed);
}

void vpn_probe_stop(enum vpn_stage stage, uint32_t start)
{
    if (start) {
        vpn_probe_count(stage, vpn_probe_start() - start);
    }
}

static void report(void *unused)
{
    static const struct { enum vpn_stage stage; const char *name; } stages[] = {
        {WG_AEAD_CHACHA, "chacha_us"}, {WG_AEAD_AUTH, "poly_us"}, {WG_AEAD_KEY, "key_us"},
        {WG_AEAD_BYTES, "aead_bytes"}, {WG_DIRECT_BYTES, "direct_bytes"}, {WG_DERP_BYTES, "derp_bytes"},
        {WG_RX, "wg_rx_us"}, {WG_DECRYPT, "wg_decrypt_us"}, {WG_TX_AEAD, "wg_tx_us"},
        {LIVE_TCP, "lwip_tcp_us"}, {LIVE_CREDIT, "lwip_credit_us"}, {TCP_MBOX_FULL, "tcp_mbox_full"},
        {LIVE_APP_BYTES, "socket_bytes"}, {LIVE_WAIT, "tcp_timeout_us"}, {LIVE_READ, "tcp_read_wall_us"},
        {LIVE_SDIO_WAIT, "sdio_credit_wait_us"}, {LIVE_DMA_WAIT, "sdio_dma_wait_us"},
        {WG_RAW_FALLBACK, "wg_raw_fallback_bytes"}, {WG_RAW_CHAIN_DROP, "wg_raw_chain_drop_bytes"},
        {WG_PLAIN_POOL_FULL, "wg_plain_pool_full"}, {LIVE_TCP_AHEAD, "tcp_ahead_bytes"},
        {LIVE_TCP_WND_CLOSED, "tcp_closed_window_segments"},
    };
    uint32_t last_wall = (uint32_t)esp_timer_get_time();
    uint32_t last_idle = ulTaskGetIdleRunTimeCounter();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        const uint32_t wall = (uint32_t)esp_timer_get_time();
        const uint32_t idle = ulTaskGetIdleRunTimeCounter();
        uint32_t sum[STAGE_COUNT], count[STAGE_COUNT];
        for (int stage = 0; stage < STAGE_COUNT; ++stage) {
            sum[stage] = atomic_exchange_explicit(&sums[stage], 0, memory_order_relaxed);
            count[stage] = atomic_exchange_explicit(&counts[stage], 0, memory_order_relaxed);
        }
        if (sum[LIVE_APP_BYTES] || sum[WG_AEAD_BYTES]) {
            ESP_LOGI("c6_live", "window_us=%" PRIu32 " idle_us=%" PRIu32 " clock_us=%" PRIi64,
                     wall - last_wall, idle - last_idle, esp_timer_get_time());
            wifi_ap_record_t ap;
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                ESP_LOGI("c6_live", "wifi_rssi_dbm=%d", ap.rssi);
            }
            for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); ++i) {
                enum vpn_stage stage = stages[i].stage;
                ESP_LOGI("c6_live", "%s=%" PRIu32 " count=%" PRIu32, stages[i].name, sum[stage], count[stage]);
            }
        }
        last_wall = wall;
        last_idle = idle;
    }
}

void guition_c6_live_profile_start(void)
{
    ESP_LOGI("c6_live", "starting live profiler");
    if (xTaskCreate(report, "live_profile", 2560, NULL, 8, NULL) != pdPASS) {
        ESP_LOGE("c6_live", "Could not start profiler");
    }
}
