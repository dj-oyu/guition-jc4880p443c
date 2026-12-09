#include "vpn_rx_profile.h"

const void *vpn_probe_tls;
uint32_t vpn_probe_timeout_us = 200000;
static volatile bool profile_active;
static bool profile_route_only;
static bool profile_pool_counts __attribute__((unused));
static uint32_t profile_begin;

static struct {
    uint32_t count;
    uint32_t total;
    uint32_t max;
} profile_samples[STAGE_COUNT];

uint32_t vpn_probe_start(void)
{
    return profile_active && !profile_route_only ? (uint32_t)esp_timer_get_time() : 0;
}

void vpn_probe_count(enum vpn_stage stage, uint32_t value)
{
    const bool pool_stage = (stage >= WG_PLAIN_POOL_HIT && stage <= WG_PLAIN_POOL_IN_USE) ||
                            (stage >= WG_PLAIN_SMALL && stage <= WG_PLAIN_LARGE) ||
                            stage == WG_RX_PLAIN_ALLOC;
    if (profile_active && (!profile_route_only || stage == WG_DIRECT_BYTES || stage == WG_DERP_BYTES ||
                           (profile_pool_counts && pool_stage))) {
        ++profile_samples[stage].count;
        profile_samples[stage].total += value;
        if (value > profile_samples[stage].max) {
            profile_samples[stage].max = value;
        }
    }
}

void vpn_probe_stop(enum vpn_stage stage, uint32_t start)
{
    if (start && profile_active) {
        vpn_probe_count(stage, (uint32_t)esp_timer_get_time() - start);
    }
}

static void vpn_profile_begin(void)
{
    profile_begin = esp_timer_get_time();
    profile_active = true;
}

static void vpn_profile_end(void)
{
    profile_active = false;
    const char *names[] = {
        "derp_socket", "derp_timeout", "derp_tls", "derp_poll", "derp_idle",
        "derp_rx_queue", "derp_tx_queue", "derp_tx", "wg_rx", "wg_decrypt",
        "tcp_input", "tcp_mbox_ok", "tcp_mbox_full", "wg_direct_bytes", "wg_derp_bytes",
        "wg_aead_key", "wg_aead_auth", "wg_aead_chacha", "wg_aead_bytes",
        "wg_chacha_round_cycles", "wg_chacha_xor_cycles", "wg_chacha_sample_bytes", "wg_chacha_sample_blocks",
        "wg_timeout_set",
        "wg_rx_plain_alloc", "wg_rx_inplace", "wg_udp_pbuf", "wg_udp_copy",
        "wg_raw_queued", "wg_raw_fallback", "wg_raw_coalesced", "wg_raw_chain_drop",
        "wg_plain_pool_hit", "wg_plain_pool_full", "wg_plain_pool_oversize", "wg_plain_pool_in_use",
        "wg_rx_tail_bytes", "wg_rx_unaligned_bytes", "wg_tx_aead",
        "wg_plain_small", "wg_plain_1056", "wg_plain_1120", "wg_plain_large",
    };
    ESP_LOGI("vpn_profile", "period=%" PRIu32 " timeout_us=%" PRIu32 " heap_min=%u",
             (uint32_t)esp_timer_get_time() - profile_begin, vpn_probe_timeout_us,
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    for (unsigned i = 0; i < STAGE_COUNT; ++i) {
        ESP_LOGI("vpn_profile", "%s count=%" PRIu32 " total=%" PRIu32 " max=%" PRIu32,
                 names[i], profile_samples[i].count, profile_samples[i].total, profile_samples[i].max);
    }
}
