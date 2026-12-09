"""Compare aligned 32-bit loads with the original Mbed TLS Poly1305 loads."""


def instrument(host, work, edit, *, wait_profile):
    phase = host / "main/c6_phase.c"
    original_max = 54 if wait_profile else 53
    valid_range = f"(phase >= 24 && phase <= {original_max})"
    edit(phase, valid_range, f"({valid_range} || phase == 56)")
    edit(phase, "    cpu_profile_enabled = phase >= 52;", """    cpu_profile_enabled = phase >= 52;
    extern bool bench_poly1305_aligned;
    extern bool bench_poly1305_loads_selftest(void);
    if (phase == 56) {
        ESP_RETURN_ON_FALSE(bench_poly1305_loads_selftest(), ESP_FAIL, TAG, "Poly1305 aligned loads self-test failed");
        ESP_LOGI(TAG, "Poly1305 aligned loads self-test passed");
    }
    bench_poly1305_aligned = phase == 56;""")
    if not wait_profile:
        edit(phase, "if (phase == 53)", "if (phase == 53 || phase == 56)")

    poly = work / "idf554/components/mbedtls/mbedtls/library/poly1305.c"
    edit(poly, "static void poly1305_process(mbedtls_poly1305_context *ctx,", ALIGNED_LOAD + "\n"
         "static inline __attribute__((always_inline)) void poly1305_process_blocks(mbedtls_poly1305_context *ctx,")
    edit(poly, "uint32_t needs_padding)\n{", "uint32_t needs_padding, bool aligned)\n{")
    for offset in (0, 4, 8, 12):
        old = f"MBEDTLS_GET_UINT32_LE(input, offset + {offset});"
        edit(poly, old, f"aligned ? bench_poly_read_aligned(input + offset + {offset})\n"
                        f"                       : {old}")
    edit(poly, "    ctx->acc[4] = acc4;\n}", "    ctx->acc[4] = acc4;\n}\n" + DISPATCH)


ALIGNED_LOAD = r'''
#include <stdbool.h>

bool bench_poly1305_aligned;
bool bench_poly1305_loads_selftest(void);

static inline uint32_t bench_poly_read_aligned(const unsigned char *data)
{
    uint32_t word;
    __builtin_memcpy(&word, __builtin_assume_aligned(data, 4), sizeof(word));
    return word;
}
'''


DISPATCH = r'''
static void poly1305_process(mbedtls_poly1305_context *ctx, size_t nblocks,
                             const unsigned char *input, uint32_t needs_padding)
{
    if (bench_poly1305_aligned && ((uintptr_t)input & 3U) == 0) {
        poly1305_process_blocks(ctx, nblocks, input, needs_padding, true);
    } else {
        poly1305_process_blocks(ctx, nblocks, input, needs_padding, false);
    }
}

bool bench_poly1305_loads_selftest(void)
{
    static const size_t sizes[] = {0, 1, 15, 16, 17, 31, 32, 48, 63, 64, 65, 1024, 1248};
    static _Alignas(4) unsigned char input[1248 + 3];
    unsigned char key[32], expected[16], actual[16];
    bool ok = true;
    for (size_t i = 0; i < sizeof(input); ++i) {
        input[i] = (unsigned char)(i * 29 + 7);
    }
    for (size_t i = 0; i < sizeof(key); ++i) {
        key[i] = (unsigned char)(i * 73 + 19);
    }
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        for (size_t offset = 0; offset < 4; ++offset) {
            bench_poly1305_aligned = false;
            int baseline = mbedtls_poly1305_mac(key, input + offset, sizes[i], expected);
            bench_poly1305_aligned = true;
            int candidate = mbedtls_poly1305_mac(key, input + offset, sizes[i], actual);
            if (baseline != 0 || candidate != 0 || memcmp(expected, actual, sizeof(actual)) != 0) {
                ok = false;
            }
        }
    }
    bench_poly1305_aligned = false;
    return ok;
}
'''
