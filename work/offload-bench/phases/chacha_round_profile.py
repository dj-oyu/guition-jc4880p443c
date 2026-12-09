"""Sample ChaCha20 round and payload XOR cycles on aligned WireGuard packets."""


def instrument(component, probe_header, edit):
    refc = component / "components/wireguard_lwip/src/crypto/refc"
    chacha = refc / "chacha20.c"
    edit(chacha, '#include "chacha20.h"',
         f'#include "chacha20.h"\n#include "esp_cpu.h"\n#include "{probe_header}"')
    edit(chacha, "static void chacha20_aligned(struct chacha20_ctx *ctx, uint8_t *out,\n"
                 "                            const uint8_t *in, uint32_t len)",
         "static inline void chacha20_aligned(struct chacha20_ctx *ctx, uint8_t *out,\n"
         "                                    const uint8_t *in, uint32_t len, bool sample)")
    edit(chacha, "    in = __builtin_assume_aligned(in, sizeof(uint32_t));",
         """    in = __builtin_assume_aligned(in, sizeof(uint32_t));
    const uint32_t bytes = len;
    uint32_t rounds_cycles = 0, xor_cycles = 0;
    uint32_t blocks = 0;""")
    edit(chacha, "        TWENTY_ROUNDS(stream);", """        uint32_t started = 0;
        if (sample) {
            __asm__ volatile ("" : : "m"(stream) : "memory");
            started = esp_cpu_get_cycle_count();
        }
        TWENTY_ROUNDS(stream);
        if (sample) {
            __asm__ volatile ("" : : "m"(stream) : "memory");
            rounds_cycles += esp_cpu_get_cycle_count() - started;
        }""")
    edit(chacha, "        const uint32_t words = size / sizeof(uint32_t);", """        const uint32_t words = size / sizeof(uint32_t);
        if (sample) {
            __asm__ volatile ("" : : "m"(stream) : "memory");
            started = esp_cpu_get_cycle_count();
            __asm__ volatile ("" : : : "memory");
        }""")
    edit(chacha, "        len -= size;", """        if (sample) {
            __asm__ volatile ("" : : : "memory");
            xor_cycles += esp_cpu_get_cycle_count() - started;
            ++blocks;
        }
        len -= size;""")
    edit(chacha, "        in += size;\n    }\n}\n#endif", """        in += size;
    }
    if (sample) {
        vpn_probe_count(WG_CHACHA_ROUND_CYCLES, rounds_cycles);
        vpn_probe_count(WG_CHACHA_XOR_CYCLES, xor_cycles);
        vpn_probe_count(WG_CHACHA_SAMPLE_BYTES, bytes);
        vpn_probe_count(WG_CHACHA_SAMPLE_BLOCKS, blocks);
    }
}
#endif""")
    edit(chacha, "        chacha20_aligned(ctx, out, in, len);",
         "        chacha20_aligned(ctx, out, in, len, false);")
    aead = refc / "chacha20poly1305.c"
    edit(aead, "static bool decrypt(", """void bench_chacha20_payload(struct chacha20_ctx *ctx, uint8_t *out, const uint8_t *in, uint32_t len);

static bool decrypt(""")
    edit(aead, "\t\t\tchacha20(&chacha20_state, dst, src, dst_len);",
         """            if (started) {
                bench_chacha20_payload(&chacha20_state, dst, src, dst_len);
            } else {
                chacha20(&chacha20_state, dst, src, dst_len);
            }""")
    edit(chacha, "void hchacha20(", """void bench_chacha20_payload(struct chacha20_ctx *ctx, uint8_t *out, const uint8_t *in, uint32_t len)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    static uint32_t aligned_packets;
    if (len >= CHACHA20_BLOCK_SIZE && (((uintptr_t)out | (uintptr_t)in) & 3u) == 0 &&
        (++aligned_packets & 31u) == 0) {
        chacha20_aligned(ctx, out, in, len, true);
        return;
    }
#endif
    chacha20(ctx, out, in, len);
}

void hchacha20(""")
