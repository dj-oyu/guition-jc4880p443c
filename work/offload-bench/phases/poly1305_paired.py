"""Compare two-block Poly1305 with the existing aligned Mbed TLS implementation."""

from pathlib import Path


def instrument(host, work, component, edit, *, wait_profile, limbs32=False):
    phase = host / "main/c6_phase.c"
    high = 54 if wait_profile else 53
    valid = f"((phase >= 24 && phase <= {high}) || phase == 56)"
    paired_phase = 60 if limbs32 else 59
    edit(phase, valid, f"({valid} || phase == {paired_phase})")
    edit(phase, "    bench_poly1305_aligned = phase == 56;", f"""    bench_poly1305_aligned = phase == 56 || phase == {paired_phase};
    if (phase == {paired_phase}) {{
        profile_route_only = false;
        extern bool bench_wg_poly1305_pair_check(void);
        ESP_RETURN_ON_FALSE(bench_wg_poly1305_pair_check(), ESP_FAIL, TAG, "Poly1305 paired self-test failed");
    }}""")

    poly = work / "idf554/components/mbedtls/mbedtls/library/poly1305.c"
    start = "int mbedtls_poly1305_mac(const unsigned char key[32],"
    filename = "poly1305_paired32.inc" if limbs32 else "poly1305_paired.inc"
    implementation = Path(__file__).with_name(filename).read_text(encoding="utf-8")
    edit(poly, start, implementation + "\n" + start)

    aead = component / "components/wireguard_lwip/src/crypto/refc/chacha20poly1305.c"
    edit(aead, "// WireGuard data has no associated data.", DECLARATIONS + "\n// WireGuard data has no associated data.")
    edit(aead, "    uint8_t lengths[16] = {0};\n    U64TO8_LITTLE(lengths + 8, (uint64_t)size);", """    if (bench_poly1305_paired) {
        return bench_poly1305_paired_tag(key, src, size, tag);
    }
    uint8_t lengths[16] = {0};
    U64TO8_LITTLE(lengths + 8, (uint64_t)size);""")
    selftest = "bool bench_wg_mbedtls_selftest(void)\n{"
    edit(aead, selftest, SELFTEST + "\n" + selftest)


DECLARATIONS = r'''
bool bench_poly1305_paired_tag(const unsigned char key[32], const unsigned char *input,
                              size_t size, unsigned char tag[16]);
bool bench_wg_mbedtls_selftest(void);
bool bench_wg_poly1305_pair_check(void);
static bool bench_poly1305_paired;
'''


SELFTEST = r'''
bool bench_wg_poly1305_pair_check(void)
{
    static const size_t sizes[] = {0, 1, 15, 16, 17, 31, 32, 33, 47, 48, 63, 64, 65,
                                   1024, 1232, 1248, 1280};
    static _Alignas(4) uint8_t input[1280 + 3];
    uint8_t key[32], expected[16], actual[16];
    uint32_t state = 0x624ec407U;

    for (unsigned pattern = 0; pattern < 6; ++pattern) {
        for (size_t i = 0; i < sizeof(input); ++i) {
            state = state * 1664525U + 1013904223U;
            input[i] = pattern == 1 ? 0xff : (uint8_t)(state >> 24);
        }
        for (size_t i = 0; i < sizeof(key); ++i) {
            state = state * 1664525U + 1013904223U;
            key[i] = pattern == 0 ? 0 : pattern == 1 ? 0xff : (uint8_t)(state >> 24);
        }
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
            for (size_t offset = 0; offset < 4; ++offset) {
                if (!bench_wg_mbedtls_tag(key, input + offset, sizes[i], expected) ||
                    !bench_poly1305_paired_tag(key, input + offset, sizes[i], actual) ||
                    memcmp(expected, actual, sizeof(expected)) != 0) {
                    ESP_LOGE("poly_paired", "Tag mismatch pattern=%u size=%u offset=%u", pattern,
                             (unsigned)sizes[i], (unsigned)offset);
                    return false;
                }
            }
        }
    }
    bench_poly1305_paired = true;
    if (!bench_wg_mbedtls_selftest()) {
        bench_poly1305_paired = false;
        return false;
    }
    ESP_LOGI("poly_paired", "Paired tags and invalid-tag test passed");
    return true;
}
'''
