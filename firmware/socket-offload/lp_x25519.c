#include "lp_x25519.h"

#include <inttypes.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/platform_util.h"
#include "ulp_lp_core.h"

extern lp_x25519_mailbox_t ulp_x25519_mailbox;
extern const uint8_t lp_x25519_bin_start[] asm("_binary_guition_lp_x25519_bin_start");
extern const uint8_t lp_x25519_bin_end[] asm("_binary_guition_lp_x25519_bin_end");

static const char *TAG = "lp_x25519";
static bool enabled;
static bool checking;
static int64_t self_test_started;
static uint32_t last_test_state;


static bool launch(void)
{
    ulp_lp_core_cfg_t wake = { .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU };
    __atomic_store_n(&ulp_x25519_mailbox.state, LP_X25519_PENDING, __ATOMIC_RELEASE);
    if (ulp_lp_core_run(&wake) == ESP_OK) {
        return true;
    }
    __atomic_store_n(&ulp_x25519_mailbox.state, LP_X25519_FAILED, __ATOMIC_RELEASE);
    return false;
}

static void prepare_next(void)
{
    esp_fill_random(ulp_x25519_mailbox.private_key, LP_X25519_BYTES);
    ulp_x25519_mailbox.private_key[0] &= 248;
    ulp_x25519_mailbox.private_key[31] = (ulp_x25519_mailbox.private_key[31] & 127) | 64;
    enabled = launch();
    if (!enabled) {
        mbedtls_platform_zeroize(ulp_x25519_mailbox.private_key, LP_X25519_BYTES);
    }
}

void lp_x25519_start(void)
{
    static const uint8_t scalar[LP_X25519_BYTES] = {
        0x77, 0x07, 0x6d, 0x0a, 0x73, 0x18, 0xa5, 0x7d, 0x3c, 0x16, 0xc1, 0x72, 0x51, 0xb2, 0x66, 0x45,
        0xdf, 0x4c, 0x2f, 0x87, 0xeb, 0xc0, 0x99, 0x2a, 0xb1, 0x77, 0xfb, 0xa5, 0x1d, 0xb9, 0x2c, 0x2a,
    };
    const size_t length = (size_t)(lp_x25519_bin_end - lp_x25519_bin_start);
    if (ulp_lp_core_load_binary(lp_x25519_bin_start, length) != ESP_OK) {
        ESP_LOGW(TAG, "LP program unavailable, using HP");
        return;
    }

    memcpy(ulp_x25519_mailbox.private_key, scalar, sizeof(scalar));
    self_test_started = esp_timer_get_time();
    enabled = checking = launch();
    if (enabled) {
        ESP_LOGI(TAG, "RFC7748 self-test started");
    }
}

static void check_self_test(uint32_t status)
{
    static const uint8_t expected[LP_X25519_BYTES] = {
        0x85, 0x20, 0xf0, 0x09, 0x89, 0x30, 0xa7, 0x54, 0x74, 0x8b, 0x7d, 0xdc, 0xb4, 0x3e, 0xf7, 0x5a,
        0x0d, 0xbf, 0x3a, 0x0d, 0x26, 0x38, 0x1a, 0xf4, 0xeb, 0xa4, 0xa9, 0x8e, 0xaa, 0x9b, 0x4e, 0x6a,
    };
    const int64_t elapsed = esp_timer_get_time() - self_test_started;
    if (status == LP_X25519_PENDING || status == LP_X25519_RUNNING) {
        if (status != last_test_state) {
            last_test_state = status;
            ESP_LOGI(TAG, "RFC7748 self-test in progress state=%" PRIu32 " elapsed_us=%" PRIi64,
                     status, elapsed);
        }
        return;
    }
    checking = false;
    if (status == LP_X25519_READY &&
        !memcmp(ulp_x25519_mailbox.public_key, expected, sizeof(expected))) {
        ESP_LOGI(TAG, "RFC7748 self-test passed cycles=%" PRIu32 " observed_us=%" PRIi64,
                 ulp_x25519_mailbox.cycles, elapsed);
        prepare_next();
    } else {
        enabled = false;
        ESP_LOGW(TAG, "RFC7748 self-test failed state=%" PRIu32 " cycles=%" PRIu32,
                 status, ulp_x25519_mailbox.cycles);
    }
}

/* Handshake builders serialize this single-consumer slot under the existing
 * handshake lock. A published result is used once, then replaced. */
bool lp_x25519_take(uint8_t private_key[LP_X25519_BYTES], uint8_t public_key[LP_X25519_BYTES],
                    uint32_t *cycles)
{
    if (!enabled) {
        return false;
    }
    const uint32_t status = __atomic_load_n(&ulp_x25519_mailbox.state, __ATOMIC_ACQUIRE);
    if (checking) {
        check_self_test(status);
        return false;
    }
    if (status == LP_X25519_FAILED) {
        mbedtls_platform_zeroize(ulp_x25519_mailbox.private_key, LP_X25519_BYTES);
        enabled = false;
    }
    if (status != LP_X25519_READY) {
        return false;
    }

    memcpy(private_key, ulp_x25519_mailbox.private_key, LP_X25519_BYTES);
    memcpy(public_key, ulp_x25519_mailbox.public_key, LP_X25519_BYTES);
    *cycles = ulp_x25519_mailbox.cycles;
    mbedtls_platform_zeroize(ulp_x25519_mailbox.private_key, LP_X25519_BYTES);
    prepare_next();
    return true;
}
