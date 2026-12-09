#include "lp_poly.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "ulp_lp_core.h"

extern lp_poly_slot_t ulp_poly_slots[LP_POLY_SLOTS];

extern const uint8_t guition_lp_poly_bin_start[] asm("_binary_guition_lp_poly_bin_start");
extern const uint8_t guition_lp_poly_bin_end[] asm("_binary_guition_lp_poly_bin_end");

static const char *TAG = "lp_poly";
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static _Atomic bool enabled;
static unsigned next_slot;
static uint32_t published_us[LP_POLY_SLOTS];

typedef struct {
    uint32_t submitted, hits, fallback, pending, enqueue_us, lookup_us, ready_age_us, lp_cycles;
} lp_poly_stats_t;

static lp_poly_stats_t stats;

static lp_poly_slot_t *mailbox(void)
{
    return ulp_poly_slots;
}

static uint32_t slot_status(const lp_poly_slot_t *slot)
{
    return __atomic_load_n(&slot->status, __ATOMIC_ACQUIRE);
}

static void clear_slot(lp_poly_slot_t *slot)
{
    mbedtls_platform_zeroize(slot->session_key, sizeof(slot->session_key));
    mbedtls_platform_zeroize(slot->one_time_key, sizeof(slot->one_time_key));
    __atomic_store_n(&slot->status, LP_POLY_FREE, __ATOMIC_RELEASE);
}

bool lp_poly_submit(const uint8_t key[LP_POLY_KEY_SIZE], uint64_t nonce)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) {
        return false;
    }
    const uint32_t start = (uint32_t)esp_timer_get_time();
    bool submitted = false;
    taskENTER_CRITICAL(&lock);
    lp_poly_slot_t *slots = mailbox();
    int selected = -1;
    for (unsigned offset = 0; offset < LP_POLY_SLOTS; ++offset) {
        unsigned i = (next_slot + offset) % LP_POLY_SLOTS;
        uint32_t status = slot_status(&slots[i]);
        if (status != LP_POLY_FREE && slots[i].nonce == nonce &&
            memcmp(slots[i].session_key, key, LP_POLY_KEY_SIZE) == 0) {
            selected = -1;
            break;
        }
        if (status == LP_POLY_FREE || (selected < 0 && status == LP_POLY_READY)) {
            selected = (int)i;
        }
    }
    if (selected >= 0) {
        lp_poly_slot_t *slot = &slots[selected];
        clear_slot(slot);
        slot->nonce = nonce;
        memcpy(slot->session_key, key, LP_POLY_KEY_SIZE);
        published_us[selected] = (uint32_t)esp_timer_get_time();
        __atomic_store_n(&slot->status, LP_POLY_PENDING, __ATOMIC_RELEASE);
        next_slot = ((unsigned)selected + 1) % LP_POLY_SLOTS;
        ++stats.submitted;
        stats.enqueue_us += (uint32_t)esp_timer_get_time() - start;
        submitted = true;
    }
    taskEXIT_CRITICAL(&lock);
    return submitted;
}

bool lp_poly_take(const uint8_t key[LP_POLY_KEY_SIZE], uint64_t nonce,
                  uint8_t result[LP_POLY_KEY_SIZE])
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) {
        return false;
    }
    const uint32_t start = (uint32_t)esp_timer_get_time();
    bool hit = false;
    taskENTER_CRITICAL(&lock);
    lp_poly_slot_t *slots = mailbox();
    for (unsigned i = 0; i < LP_POLY_SLOTS; ++i) {
        lp_poly_slot_t *slot = &slots[i];
        uint32_t status = slot_status(slot);
        if (status == LP_POLY_FREE || slot->nonce != nonce ||
            memcmp(slot->session_key, key, LP_POLY_KEY_SIZE) != 0) {
            continue;
        }
        if (status == LP_POLY_READY) {
            memcpy(result, slot->one_time_key, LP_POLY_KEY_SIZE);
            stats.ready_age_us += start - published_us[i];
            stats.lp_cycles += slot->cycles;
            clear_slot(slot);
            hit = true;
        } else {
            ++stats.pending;
        }
        break;
    }
    stats.hits += hit;
    stats.fallback += !hit;
    stats.lookup_us += (uint32_t)esp_timer_get_time() - start;
    taskEXIT_CRITICAL(&lock);
    return hit;
}

static bool self_test(void)
{
    static const uint8_t reference[2][LP_POLY_KEY_SIZE] = {
        { 0x76,0xb8,0xe0,0xad,0xa0,0xf1,0x3d,0x90,0x40,0x5d,0x6a,0xe5,0x53,0x86,0xbd,0x28,
          0xbd,0xd2,0x19,0xb8,0xa0,0x8d,0xed,0x1a,0xa8,0x36,0xef,0xcc,0x8b,0x77,0x0d,0xc7 },
        { 0x2e,0xf4,0x41,0xc1,0xf0,0x22,0x09,0x93,0x29,0x30,0x56,0xc8,0x9f,0xc5,0x90,0x53,
          0xbc,0x3b,0x27,0x43,0xe4,0x35,0xc4,0x9c,0xe1,0xef,0x9e,0xcd,0x81,0x70,0xa3,0x50 },
    };
    const uint64_t nonce = UINT64_C(0x0123456789abcdef);
    uint8_t key[LP_POLY_KEY_SIZE] = { 0 };
    uint8_t other[LP_POLY_KEY_SIZE];
    uint8_t out[LP_POLY_KEY_SIZE];
    for (unsigned i = 0; i < sizeof(other); ++i) {
        other[i] = (uint8_t)i;
    }
    if (lp_poly_take(key, 0, out) || !lp_poly_submit(key, 0) || !lp_poly_submit(other, nonce)) {
        return false;
    }
    for (unsigned i = 0; i < 40; ++i) {
        lp_poly_slot_t *slots = mailbox();
        if (slot_status(&slots[0]) == LP_POLY_READY && slot_status(&slots[1]) == LP_POLY_READY) {
            return !lp_poly_take(key, nonce, out) &&
                   lp_poly_take(key, 0, out) && memcmp(out, reference[0], sizeof(out)) == 0 &&
                   lp_poly_take(other, nonce, out) && memcmp(out, reference[1], sizeof(out)) == 0 &&
                   !lp_poly_take(other, nonce, out);
        }
        vTaskDelay(1);
    }
    return false;
}

static void log_stats(void *arg)
{
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        taskENTER_CRITICAL(&lock);
        lp_poly_stats_t interval = stats;
        stats = (lp_poly_stats_t){ 0 };
        taskEXIT_CRITICAL(&lock);
        if (interval.hits || interval.fallback) {
            ESP_LOGI(TAG, "LP key submitted=%" PRIu32 " hit=%" PRIu32 " fallback=%" PRIu32
                     " pending=%" PRIu32 " enqueue_us=%" PRIu32 " lookup_us=%" PRIu32
                     " ready_age_us=%" PRIu32 " lp_cycles=%" PRIu32,
                     interval.submitted, interval.hits, interval.fallback, interval.pending,
                     interval.enqueue_us, interval.lookup_us, interval.ready_age_us, interval.lp_cycles);
        }
    }
}

void lp_poly_start(void)
{
    ulp_lp_core_cfg_t wake = { .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU };
    esp_err_t err = ulp_lp_core_load_binary(guition_lp_poly_bin_start,
                                          guition_lp_poly_bin_end - guition_lp_poly_bin_start);
    if (err == ESP_OK) {
        err = ulp_lp_core_run(&wake);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LP key startup failed: %s", esp_err_to_name(err));
        return;
    }
    atomic_store(&enabled, true);
    if (!self_test() || xTaskCreate(log_stats, "lp_key_stats", 2560, NULL, 3, NULL) != pdPASS) {
        atomic_store(&enabled, false);
        ulp_lp_core_stop();
        ESP_LOGW(TAG, "LP key self-test or telemetry failed, using HP");
        return;
    }
    taskENTER_CRITICAL(&lock);
    stats = (lp_poly_stats_t){ 0 };
    taskEXIT_CRITICAL(&lock);
    ESP_LOGI(TAG, "LP key self-test passed (two slots)");
}
