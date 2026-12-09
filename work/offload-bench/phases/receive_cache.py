"""Experiments for per-packet ChaCha20 state and per-socket receive settings."""

from direct_crypto import ALIGNED


def cached_chacha_source():
    return ALIGNED.replace("chacha20_aligned(", "chacha20_cached(").replace(
        "    while (len > 0) {\n        uint32_t stream[16];\n"
        "        memcpy(stream, ctx->state, sizeof(stream));\n        TWENTY_ROUNDS(stream);",
        """    uint32_t prefix[3][4];
    for (unsigned column = 1; column < 4; ++column) {
        uint32_t *words = prefix[column - 1];
        for (unsigned row = 0; row < 4; ++row) {
            words[row] = ctx->state[row * 4 + column];
        }
        QUARTERROUND(words[0], words[1], words[2], words[3]);
    }

    while (len > 0) {
        uint32_t stream[16];
        for (unsigned row = 0; row < 4; ++row) {
            stream[row * 4] = ctx->state[row * 4];
            for (unsigned column = 1; column < 4; ++column) {
                stream[row * 4 + column] = prefix[column - 1][row];
            }
        }
        QUARTERROUND(stream[0], stream[4], stream[8], stream[12]);
        QUARTERROUND(stream[0], stream[5], stream[10], stream[15]);
        QUARTERROUND(stream[1], stream[6], stream[11], stream[12]);
        QUARTERROUND(stream[2], stream[7], stream[8], stream[13]);
        QUARTERROUND(stream[3], stream[4], stream[9], stream[14]);
        #pragma GCC unroll 9
        for (unsigned round_pair = 1; round_pair < 10; ++round_pair) {
            INNER_BLOCK(stream);
        }""").replace("        in += size;\n    }", """        in += size;
    }
    for (unsigned column = 0; column < 3; ++column) {
        volatile uint32_t *words = prefix[column];
        for (unsigned row = 0; row < 4; ++row) {
            words[row] = 0;
        }
    }""")


PAYLOAD_ENTRY = "void bench_cached_payload(struct chacha20_ctx *ctx, uint8_t *out, const uint8_t *in, uint32_t len)"


def chacha_source():
    return cached_chacha_source() + PAYLOAD_ENTRY + """
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if (len >= 128 && (((uintptr_t)out | (uintptr_t)in) & 3u) == 0) {
        chacha20_cached(ctx, out, in, len);
        return;
    }
#endif
    chacha20(ctx, out, in, len);
}

"""


def instrument(host, component, probe_header, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "phase <= 14", "phase <= 17")
    edit(phase, "    int phase = read_phase();", """    int phase = read_phase();
    extern bool bench_cache_chacha, bench_cache_timeout;
    bench_cache_chacha = phase == 15 || phase == 17;
    bench_cache_timeout = phase == 16 || phase == 17;""")

    refc = component / "components/wireguard_lwip/src/crypto/refc"
    chacha = refc / "chacha20.c"
    edit(chacha, "void hchacha20(", chacha_source() + "void hchacha20(")
    aead = refc / "chacha20poly1305.c"
    edit(aead, "static bool decrypt(", "bool bench_cache_chacha;\n" + PAYLOAD_ENTRY + ";\n\nstatic bool decrypt(")
    edit(aead, "\t\t\tchacha20(&chacha20_state, dst, src, dst_len);",
         """            if (measure && bench_cache_chacha) {
                bench_cached_payload(&chacha20_state, dst, src, dst_len);
            } else {
                chacha20(&chacha20_state, dst, src, dst_len);
            }""")

    tcp = component / "src/ml_tcp.c"
    edit(tcp, "struct microlink_tcp_socket {", f'''#include "{probe_header}"

bool bench_cache_timeout;
struct microlink_tcp_socket {{
    uint32_t configured_recv_timeout_ms;''')
    edit(tcp, "    if (timeout_ms > 0) {\n        struct timeval tv = {",
         "    if (timeout_ms > 0 && (!bench_cache_timeout || sock->configured_recv_timeout_ms != timeout_ms)) {\n"
         "        struct timeval tv = {")
    edit(tcp, "        setsockopt(sock->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));",
         """        vpn_probe_count(WG_TIMEOUT_SET, 1);
        if (setsockopt(sock->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0) {
            sock->configured_recv_timeout_ms = timeout_ms;
        }""")
