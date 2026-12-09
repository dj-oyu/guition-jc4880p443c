"""Measure and reduce the C6 data-channel ChaCha20 setup and tail work."""


def instrument(host, component, probe_header, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 31)", "(phase >= 24 && phase <= 34)")
    edit(phase, "bench_wg_mbedtls_poly = phase == 31;", """bench_wg_mbedtls_poly = phase >= 31;
    extern bool bench_wg_chacha_tail, bench_wg_chacha_tx;
    bench_wg_chacha_tail = phase >= 32;
    bench_wg_chacha_tx = phase >= 33;
    profile_route_only = phase == 34;""")
    edit(phase, "if (phase == 31) {", "if (phase >= 31) {")

    wireguard = component / "components/wireguard_lwip/src"
    refc = wireguard / "crypto/refc"
    chacha = refc / "chacha20.c"
    edit(chacha, "extern void bench_chacha_rv32_blocks(", "bool bench_wg_chacha_tail;\n\nextern void bench_chacha_rv32_blocks(")
    edit(chacha, "    if (len) {\n        chacha20(ctx, out, in, len);\n    }", TAIL)
    edit(chacha, "129, 1192, 1280", "129, 1024, 1056, 1192, 1248, 1280")

    aead = refc / "chacha20poly1305.c"
    edit(aead, "static void generate_poly1305_key(", KEY_HELPER + "\nstatic void generate_poly1305_key(")
    edit(aead, "        uint8_t one_time_key[POLY1305_KEY_SIZE] = {0};",
         "        _Alignas(4) uint8_t one_time_key[POLY1305_KEY_SIZE] = {0};")
    edit(aead, "            chacha20(&chacha20_state, one_time_key, one_time_key, sizeof(one_time_key));",
         """            if (bench_wg_chacha_tail) {
                bench_wg_poly_key(&chacha20_state, one_time_key);
            } else {
                chacha20(&chacha20_state, one_time_key, one_time_key, sizeof(one_time_key));
            }""")
    edit(aead, "            if (measure && bench_chacha_rv32) {", """            if (started) {
                if ((((uintptr_t)dst | (uintptr_t)src) & 3u) != 0) {
                    vpn_probe_count(WG_RX_UNALIGNED_BYTES, dst_len);
                } else if (dst_len % CHACHA20_BLOCK_SIZE != 0) {
                    vpn_probe_count(WG_RX_TAIL_BYTES, dst_len % CHACHA20_BLOCK_SIZE);
                }
            }
            if (measure && bench_chacha_rv32) {""")
    edit(aead, "bool bench_wg_mbedtls_selftest(void)", TX + "\nbool bench_wg_mbedtls_selftest(void)")
    edit(aead, "    packet[sizeof(packet) - 1] ^= 1;", """    if (bench_wg_chacha_tx) {
        uint8_t benchmark_packet[sizeof(packet)];
        bench_wg_aead_encrypt(benchmark_packet, message, sizeof(message), nonce, key);
        if (memcmp(benchmark_packet, packet, sizeof(packet)) != 0) {
            return false;
        }
    }
    packet[sizeof(packet) - 1] ^= 1;""")

    netif = wireguard / "wireguardif.c"
    edit(netif, "static err_t wireguardif_output_to_peer(", f'''#include "{probe_header}"
void bench_wg_aead_encrypt(uint8_t *dst, const uint8_t *src, size_t size,
                           uint64_t nonce, const uint8_t *key);

static err_t wireguardif_output_to_peer(''')
    edit(netif, "wireguard_aead_encrypt(dst, dst, padded_len, NULL, 0, counter, sending_key);",
         """uint32_t tx_start = vpn_probe_start();
    bench_wg_aead_encrypt(dst, dst, padded_len, counter, sending_key);
    vpn_probe_stop(WG_TX_AEAD, tx_start);""")


TAIL = """    if (len && bench_wg_chacha_tail && (((uintptr_t)out | (uintptr_t)in) & 3u) == 0) {
        // Run one final block without reading or writing beyond the payload.
        uint32_t stream[CHACHA20_BLOCK_SIZE / sizeof(uint32_t)] = {0};
        bench_chacha_rv32_blocks(ctx->state, (uint8_t *)stream, (uint8_t *)stream, 1);
        const uint8_t *bytes = (const uint8_t *)stream;
        for (uint32_t i = 0; i < len; i++) {
            out[i] = in[i] ^ bytes[i];
        }
    } else if (len) {
        chacha20(ctx, out, in, len);
    }"""


KEY_HELPER = r'''
extern bool bench_wg_chacha_tail;
extern void bench_chacha_rv32_blocks(uint32_t *state, uint8_t *out, const uint8_t *in,
                                     uint32_t blocks);

static void bench_wg_poly_key(struct chacha20_ctx *ctx, uint8_t key[32])
{
    uint32_t stream[16] = {0};
    bench_chacha_rv32_blocks(ctx->state, (uint8_t *)stream, (uint8_t *)stream, 1);
    memcpy(key, stream, 32);
    crypto_zero(stream, sizeof(stream));
}
'''


TX = r'''
bool bench_wg_chacha_tx;

void bench_wg_aead_encrypt(uint8_t *dst, const uint8_t *src, size_t size,
                           uint64_t nonce, const uint8_t *key)
{
    if (!bench_wg_chacha_tx) {
        chacha20poly1305_encrypt(dst, src, size, NULL, 0, nonce, key);
        return;
    }
    struct poly1305_context poly;
    struct chacha20_ctx chacha;
    uint8_t one_time_key[32], lengths[16] = {0};
    chacha20_init(&chacha, key, nonce);
    bench_wg_poly_key(&chacha, one_time_key);
    poly1305_init(&poly, one_time_key);
    crypto_zero(one_time_key, sizeof(one_time_key));

    bench_rv32_payload(&chacha, dst, src, size);
    poly1305_update(&poly, dst, size);
    const size_t padding = (16 - size % 16) % 16;
    if (padding) {
        poly1305_update(&poly, zero, padding);
    }
    U64TO8_LITTLE(lengths + 8, (uint64_t)size);
    poly1305_update(&poly, lengths, sizeof(lengths));
    poly1305_finish(&poly, dst + size);
    crypto_zero(&chacha, sizeof(chacha));
}
'''
