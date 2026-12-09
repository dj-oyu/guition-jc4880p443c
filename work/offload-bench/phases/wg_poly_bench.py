"""Compare Poly1305 implementations in the C6 emulator at benchmark startup."""


def instrument(host, component, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 29)", "(phase >= 24 && phase <= 31)")
    edit(phase, "bench_plain_pool_start((phase - 25) * 8)",
         "bench_plain_pool_start(phase >= 30 ? 16 : (phase - 25) * 8)")
    rv32_setup = "bench_chacha_rv32 = phase == 22 || phase >= 24;"
    edit(phase, rv32_setup, rv32_setup + """
    extern bool bench_wg_mbedtls_poly;
    bench_wg_mbedtls_poly = phase == 31;
    if (phase == 30) {
        extern bool bench_poly1305_compare(void);
        ESP_RETURN_ON_FALSE(bench_poly1305_compare(), ESP_FAIL, TAG, "Poly1305 benchmark failed");
    }
    if (phase == 31) {
        extern bool bench_wg_mbedtls_selftest(void);
        ESP_RETURN_ON_FALSE(bench_wg_mbedtls_selftest(), ESP_FAIL, TAG, "Poly1305 benchmark failed");
        ESP_LOGI(TAG, "WireGuard data uses Mbed TLS Poly1305");
    }
""".rstrip())

    aead = component / "components/wireguard_lwip/src/crypto/refc/chacha20poly1305.c"
    edit(aead, '#include "poly1305-donna.h"', '#include "poly1305-donna.h"\n' + SOURCE)
    signature = "static void generate_poly1305_key("
    edit(aead, signature, AUTH_HELPER + "\n" + signature)

    edit(aead, "\t\tgenerate_poly1305_key(&poly1305_state, &chacha20_state, key, nonce);",
         """        const bool use_mbedtls = measure && bench_wg_mbedtls_poly;
        uint8_t one_time_key[POLY1305_KEY_SIZE] = {0};
        if (use_mbedtls) {
            chacha20_init(&chacha20_state, key, nonce);
            chacha20(&chacha20_state, one_time_key, one_time_key, sizeof(one_time_key));
        } else {
            generate_poly1305_key(&poly1305_state, &chacha20_state, key, nonce);
        }""")
    edit(aead, "\t\t// Calculate the MAC before attempting decryption",
         """        bool tag_ready = true;
        if (use_mbedtls) {
            tag_ready = bench_wg_mbedtls_tag(one_time_key, src, dst_len, mac);
            crypto_zero(one_time_key, sizeof(one_time_key));
        } else {
        // Calculate the MAC before attempting decryption""")
    edit(aead, "\t\tpoly1305_finish(&poly1305_state, mac);",
         "\t\tpoly1305_finish(&poly1305_state, mac);\n        }")
    edit(aead, "const bool authenticated = crypto_equal(mac, src + dst_len, POLY1305_MAC_SIZE);",
         "const bool authenticated = tag_ready && crypto_equal(mac, src + dst_len, POLY1305_MAC_SIZE);")
    edit(aead, "// AEAD_XChaCha20_Poly1305\n", SELFTEST + "\n// AEAD_XChaCha20_Poly1305\n")


AUTH_HELPER = r'''
bool bench_wg_mbedtls_poly;

// WireGuard data has no associated data. Feed the two length fields together.
static bool bench_wg_mbedtls_tag(const uint8_t key[32], const uint8_t *src, size_t size,
                                 uint8_t tag[16])
{
    uint8_t lengths[16] = {0};
    U64TO8_LITTLE(lengths + 8, (uint64_t)size);
    mbedtls_poly1305_context state;
    mbedtls_poly1305_init(&state);
    const size_t padding = (16 - size % 16) % 16;
    bool ok = mbedtls_poly1305_starts(&state, key) == 0 &&
              mbedtls_poly1305_update(&state, src, size) == 0 &&
              (padding == 0 || mbedtls_poly1305_update(&state, zero, padding) == 0) &&
              mbedtls_poly1305_update(&state, lengths, sizeof(lengths)) == 0 &&
              mbedtls_poly1305_finish(&state, tag) == 0;
    mbedtls_poly1305_free(&state);
    return ok;
}
'''


SELFTEST = r'''
bool bench_wg_mbedtls_selftest(void)
{
    const uint8_t key[32] = {0x08, 0x27, 0x65, 0xce};
    const uint64_t nonce = UINT64_C(0x12345);
    const uint8_t message[17] = "Poly1305 testdata";
    uint8_t packet[sizeof(message) + 16], out[sizeof(message)];
    chacha20poly1305_encrypt(packet, message, sizeof(message), NULL, 0, nonce, key);
    if (!bench_wg_aead_decrypt(out, packet, sizeof(packet), nonce, key) ||
        memcmp(out, message, sizeof(out)) != 0) {
        return false;
    }
    packet[sizeof(packet) - 1] ^= 1;
    memset(out, 0, sizeof(out));
    return !bench_wg_aead_decrypt(out, packet, sizeof(packet), nonce, key) &&
           memcmp(out, zero, sizeof(out)) == 0;
}
'''


SOURCE = r'''
#include <inttypes.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "mbedtls/poly1305.h"

typedef int (*bench_poly_mac)(const unsigned char *, const unsigned char *,
                             size_t, unsigned char *);

static int bench_donna_mac(const unsigned char *key, const unsigned char *data,
                           size_t size, unsigned char *tag)
{
    poly1305_context ctx;
    poly1305_init(&ctx, key);
    poly1305_update(&ctx, data, size);
    poly1305_finish(&ctx, tag);
    return 0;
}

static int64_t bench_poly_time(bench_poly_mac mac, const unsigned char *key,
                               const unsigned char *data, size_t size,
                               unsigned char *tag)
{
    int64_t start = esp_timer_get_time();
    for (unsigned i = 0; i < 512; ++i) {
        if (mac(key, data, size, tag) != 0) {
            return -1;
        }
    }
    return esp_timer_get_time() - start;
}

bool bench_poly1305_compare(void)
{
    static const unsigned char key[32] = {
        0x85, 0xd6, 0xbe, 0x78, 0x57, 0x55, 0x6d, 0x33,
        0x7f, 0x44, 0x52, 0xfe, 0x42, 0xd5, 0x06, 0xa8,
        0x01, 0x03, 0x80, 0x8a, 0xfb, 0x0d, 0xb2, 0xfd,
        0x4a, 0xbf, 0xf6, 0xaf, 0x41, 0x49, 0xf5, 0x1b,
    };
    static const unsigned char expected[16] = {
        0xa8, 0x06, 0x1d, 0xc1, 0x30, 0x51, 0x36, 0xc6,
        0xc2, 0x2b, 0x8b, 0xaf, 0x0c, 0x01, 0x27, 0xa9,
    };
    static const unsigned char message[] = "Cryptographic Forum Research Group";
    static _Alignas(4) unsigned char input[1248 + 16];
    static const size_t payload_sizes[] = {1024, 1248};
    static const bench_poly_mac implementations[] = {bench_donna_mac, mbedtls_poly1305_mac};
    unsigned char tags[2][16];

    for (unsigned implementation = 0; implementation < 2; ++implementation) {
        if (implementations[implementation](key, message, sizeof(message) - 1,
                                             tags[implementation]) != 0 ||
            memcmp(tags[implementation], expected, sizeof(expected)) != 0) {
            return false;
        }
    }

    for (unsigned size_index = 0; size_index < 2; ++size_index) {
        size_t payload = payload_sizes[size_index];
        for (size_t i = 0; i < payload; ++i) {
            input[i] = (unsigned char)(i * 29 + 7);
        }
        // WireGuard data MAC input: ciphertext, zero AD length, and LE ciphertext length.
        memset(input + payload, 0, 16);
        input[payload + 8] = (unsigned char)payload;
        input[payload + 9] = (unsigned char)(payload >> 8);

        for (unsigned round = 0; round < 2; ++round) {
            int64_t elapsed[2];
            for (unsigned pass = 0; pass < 2; ++pass) {
                unsigned implementation = (round + pass) % 2;
                elapsed[implementation] = bench_poly_time(implementations[implementation], key,
                    input, payload + 16, tags[implementation]);
            }
            if (elapsed[0] < 0 || elapsed[1] < 0 ||
                memcmp(tags[0], tags[1], sizeof(tags[0])) != 0) {
                return false;
            }
            ESP_LOGI("poly_bench", "payload=%u round=%u n=512 donna_us=%" PRId64 " mbedtls_us=%" PRId64,
                     (unsigned)payload, round, elapsed[0], elapsed[1]);
        }
    }
    return true;
}
'''
