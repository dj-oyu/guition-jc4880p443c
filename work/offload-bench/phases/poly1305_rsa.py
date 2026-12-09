"""Use the C6 RSA modular multiplier with the ESP-IDF completion interrupt."""


def instrument(host, work, component, edit, *, wait_profile):
    phase = host / "main/c6_phase.c"
    high = 54 if wait_profile else 53
    valid = f"((phase >= 24 && phase <= {high}) || phase == 56)"
    edit(phase, valid, f"({valid} || phase == 57 || phase == 58)")
    edit(phase, "    bench_poly1305_aligned = phase == 56;", """    bench_poly1305_aligned = phase == 56 || phase == 57 || phase == 58;
    if (phase == 58) {
        profile_route_only = false;
    }
    if (phase == 57 || phase == 58) {
        extern bool bench_wg_poly1305_rsa_check(void);
        ESP_RETURN_ON_FALSE(bench_wg_poly1305_rsa_check(), ESP_FAIL, TAG, "Poly1305 RSA self-test failed");
    }""")

    bignum = work / "idf554/components/mbedtls/port/bignum/esp_bignum.c"
    edit(bignum, "    BaseType_t higher_woken;", "    BaseType_t higher_woken = pdFALSE;")
    edit(bignum, "#endif // CONFIG_MBEDTLS_MPI_USE_INTERRUPT", IRQ_HELPERS + "\n#endif // CONFIG_MBEDTLS_MPI_USE_INTERRUPT")

    poly = work / "idf554/components/mbedtls/mbedtls/library/poly1305.c"
    anchor = "int mbedtls_poly1305_mac(const unsigned char key[32],"
    edit(poly, anchor, RSA_TAG + "\n" + anchor)

    aead = component / "components/wireguard_lwip/src/crypto/refc/chacha20poly1305.c"
    edit(aead, "// WireGuard data has no associated data.", DECLARATIONS + "\n// WireGuard data has no associated data.")
    edit(aead, "    uint8_t lengths[16] = {0};\n    U64TO8_LITTLE(lengths + 8, (uint64_t)size);",
         """    if (bench_poly1305_rsa) {
        if (bench_poly1305_rsa_tag(key, src, size, tag)) {
            return true;
        }
        bench_poly1305_rsa = false;
    }
    uint8_t lengths[16] = {0};
    U64TO8_LITTLE(lengths + 8, (uint64_t)size);""")
    selftest = "bool bench_wg_mbedtls_selftest(void)\n{"
    edit(aead, selftest, SELFTEST + "\n" + selftest)


IRQ_HELPERS = r'''
/* Share ESP-IDF's MPI interrupt and semaphore. The caller holds the MPI lock. */
esp_err_t bench_mpi_completion_begin(void);
bool bench_mpi_completion_wait(void);
void bench_mpi_completion_end(void);

esp_err_t bench_mpi_completion_begin(void)
{
    if (op_complete_sem != NULL) {
        (void)xSemaphoreTake(op_complete_sem, 0);
    }
    esp_err_t result = esp_mpi_isr_initialise();
    if (result != ESP_OK) {
        mpi_hal_interrupt_enable(false);
    }
    return result;
}

bool bench_mpi_completion_wait(void)
{
    return xSemaphoreTake(op_complete_sem, pdMS_TO_TICKS(2000)) == pdTRUE;
}

void bench_mpi_completion_end(void)
{
    mpi_hal_interrupt_enable(false);
    mpi_hal_clear_interrupt();
    (void)xSemaphoreTake(op_complete_sem, 0);
#if defined(CONFIG_PM_ENABLE)
    esp_pm_lock_release(s_pm_cpu_lock);
    esp_pm_lock_release(s_pm_sleep_lock);
#endif
}
'''


RSA_TAG = r'''
#include "bignum_impl.h"
#include "esp_err.h"
#include "hal/mpi_hal.h"
#include "hal/mpi_ll.h"
#include "esp_log.h"

#ifndef CONFIG_MBEDTLS_MPI_USE_INTERRUPT
#error "RSA Poly1305 requires the ESP-IDF MPI completion interrupt"
#endif

esp_err_t bench_mpi_completion_begin(void);
bool bench_mpi_completion_wait(void);
void bench_mpi_completion_end(void);

bool bench_poly1305_rsa_tag(const unsigned char key[32], const unsigned char *input,
                           size_t size, unsigned char tag[16]);

enum { BENCH_POLY_RSA_WORDS = 5 };
static const uint32_t bench_poly_modulus[BENCH_POLY_RSA_WORDS] = {
    0xfffffffbU, 0xffffffffU, 0xffffffffU, 0xffffffffU, 3U
};
// R = 2^160, R^2 mod (2^130 - 5) = 25 * 2^60.
static const uint32_t bench_poly_rr[BENCH_POLY_RSA_WORDS] = {0, 0x90000000U, 1U, 0, 0};

static bool bench_poly_rsa_step(uint32_t h[5], const unsigned char block[16])
{
    uint64_t carry = 0;
    for (size_t i = 0; i < 4; ++i) {
        carry = (uint64_t)h[i] + MBEDTLS_GET_UINT32_LE(block, i * 4) + (carry >> 32);
        h[i] = (uint32_t)carry;
    }
    h[4] += 1U + (uint32_t)(carry >> 32);

    // h is now below 2p. Select h-p only when subtraction does not borrow.
    uint32_t reduced[5];
    uint64_t borrow = 0;
    for (size_t i = 0; i < 5; ++i) {
        const uint64_t diff = (uint64_t)h[i] - bench_poly_modulus[i] - borrow;
        reduced[i] = (uint32_t)diff;
        borrow = diff >> 63;
    }
    const uint32_t keep = 0U - (uint32_t)borrow;
    for (size_t i = 0; i < 5; ++i) {
        h[i] = (h[i] & keep) | (reduced[i] & ~keep);
    }

    mpi_hal_write_to_mem_block(MPI_PARAM_X, 0, h, 5, 5);
    mpi_hal_write_to_mem_block(MPI_PARAM_Z, 0, bench_poly_rr, 5, 5);
    mpi_hal_start_op(MPI_MODMULT);
    if (!bench_mpi_completion_wait()) {
        return false;
    }
    mpi_ll_read_from_mem_block(h, 5, 5);
    return true;
}

bool bench_poly1305_rsa_tag(const unsigned char key[32], const unsigned char *input,
                           size_t size, unsigned char tag[16])
{
    mbedtls_poly1305_context ctx;
    unsigned char block[16] = {0};
    static const uint32_t zeros[5] = {0};
    mbedtls_poly1305_init(&ctx);
    if (mbedtls_poly1305_starts(&ctx, key) != 0) {
        mbedtls_poly1305_free(&ctx);
        return false;
    }

    esp_mpi_enable_hardware_hw_op();
    mpi_hal_set_mode(BENCH_POLY_RSA_WORDS - 1);
    mpi_hal_enable_constant_time(true);
    mpi_hal_enable_search(false);
    mpi_hal_write_m_prime(0xcccccccdU); // -p^-1 mod 2^32
    mpi_hal_write_to_mem_block(MPI_PARAM_M, 0, bench_poly_modulus, 5, 5);
    mpi_hal_write_to_mem_block(MPI_PARAM_Y, 0, ctx.r, 4, 5);
    if (bench_mpi_completion_begin() != ESP_OK) {
        ESP_LOGE("poly_rsa", "Could not enable RSA completion interrupt");
        esp_mpi_disable_hardware_hw_op();
        mbedtls_poly1305_free(&ctx);
        return false;
    }

    size_t remaining = size;
    while (remaining >= 16) {
        if (!bench_poly_rsa_step(ctx.acc, input)) {
            goto timeout;
        }
        input += 16;
        remaining -= 16;
    }
    if (remaining) {
        memcpy(block, input, remaining);
        if (!bench_poly_rsa_step(ctx.acc, block)) {
            goto timeout;
        }
        memset(block, 0, sizeof(block));
    }
    // WireGuard data AEAD has zero AAD length followed by LE ciphertext length.
    MBEDTLS_PUT_UINT32_LE((uint32_t)size, block, 8);
    if (!bench_poly_rsa_step(ctx.acc, block)) {
        goto timeout;
    }

    mpi_hal_write_to_mem_block(MPI_PARAM_X, 0, zeros, 5, 5);
    mpi_hal_write_to_mem_block(MPI_PARAM_Y, 0, zeros, 5, 5);
    mpi_hal_write_to_mem_block(MPI_PARAM_Z, 0, zeros, 5, 5);
    bench_mpi_completion_end();
    esp_mpi_disable_hardware_hw_op();
    const int result = mbedtls_poly1305_finish(&ctx, tag);
    mbedtls_poly1305_free(&ctx);
    return result == 0;

timeout:
    ESP_LOGE("poly_rsa", "RSA completion interrupt timed out");
    bench_mpi_completion_end();
    esp_mpi_disable_hardware_hw_op();
    mbedtls_poly1305_free(&ctx);
    return false;
}
'''


DECLARATIONS = r'''
bool bench_poly1305_rsa_tag(const unsigned char key[32], const unsigned char *input,
                           size_t size, unsigned char result[16]);
bool bench_wg_mbedtls_selftest(void);
static bool bench_poly1305_rsa;
'''


SELFTEST = r'''
bool bench_wg_poly1305_rsa_check(void)
{
    static const size_t lengths[] = {0, 1, 15, 16, 17, 32, 63, 64, 1024, 1248};
    static _Alignas(4) uint8_t input[1248 + 1];
    uint8_t key[32], expected[16], actual[16];

    for (unsigned pass = 0; pass < 3; ++pass) {
        for (size_t i = 0; i < sizeof(input); ++i) {
            input[i] = pass == 1 ? 0xff : (uint8_t)(i * 73 + 11);
        }
        for (size_t i = 0; i < sizeof(key); ++i) {
            key[i] = pass == 0 ? 0 : pass == 1 ? 0xff : (uint8_t)(i * 29 + 13);
        }
        for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); ++i) {
            for (size_t offset = 0; offset < 2; ++offset) {
                if (!bench_wg_mbedtls_tag(key, input + offset, lengths[i], expected) ||
                    !bench_poly1305_rsa_tag(key, input + offset, lengths[i], actual) ||
                    memcmp(expected, actual, sizeof(expected)) != 0) {
                    ESP_LOGE("poly_rsa", "Tag mismatch pattern=%u size=%u offset=%u", pass,
                             (unsigned)lengths[i], (unsigned)offset);
                    return false;
                }
            }
        }
    }

    bench_poly1305_rsa = true;
    if (!bench_wg_mbedtls_selftest() || !bench_poly1305_rsa) {
        bench_poly1305_rsa = false;
        return false;
    }
    ESP_LOGI("poly_rsa", "RSA tags and invalid-tag test passed");
    return true;
}
'''
