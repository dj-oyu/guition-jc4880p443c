"""Add a register-resident RV32IMAC ChaCha20 payload variant."""

import json


ENTRY = "void bench_rv32_payload(struct chacha20_ctx *ctx, uint8_t *out, const uint8_t *in, uint32_t len)"


def instrument(host, component, assembly, edit, *, iram=False):
    phase = host / "main/c6_phase.c"
    edit(phase, "phase <= 20", "(phase <= 20 || phase == 22)")
    edit(phase, "bench_wg_inplace = phase == 18 || phase == 20;",
         "bench_wg_inplace = phase == 18 || phase == 20 || phase == 22;\n"
         "    extern bool bench_chacha_rv32, bench_chacha_rv32_selftest(void);\n"
         "    bench_chacha_rv32 = phase == 22;\n"
         "    if (bench_chacha_rv32) {\n"
         '        ESP_RETURN_ON_FALSE(bench_chacha_rv32_selftest(), ESP_FAIL, TAG, "RV32 ChaCha20 self-test failed");\n'
         '        ESP_LOGI(TAG, "RV32 ChaCha20 self-test passed");\n'
         "    }")

    refc = component / "components/wireguard_lwip/src/crypto/refc"
    aead = refc / "chacha20poly1305.c"
    edit(aead, "static bool decrypt(", "bool bench_chacha_rv32;\n" + ENTRY + ";\n\nstatic bool decrypt(")
    edit(aead, "\t\t\tchacha20(&chacha20_state, dst, src, dst_len);",
         """            if (measure && bench_chacha_rv32) {
                bench_rv32_payload(&chacha20_state, dst, src, dst_len);
            } else {
                chacha20(&chacha20_state, dst, src, dst_len);
            }""")

    chacha = refc / "chacha20.c"
    source = assembly.read_text(encoding="utf-8")
    if iram:
        source = source.replace(".text.bench_chacha_rv32_blocks", ".iram1.bench_chacha_rv32_blocks")
    assembly_literal = "\n".join(json.dumps(line + "\n") for line in source.splitlines())
    edit(chacha, '#include "chacha20.h"', '#include "chacha20.h"\n#include <stdbool.h>')
    edit(chacha, "void hchacha20(", "\n__asm__(\n" + assembly_literal + "\n);\n\n" + '''
extern void bench_chacha_rv32_blocks(uint32_t *state, uint8_t *out, const uint8_t *in, uint32_t blocks);

''' + ENTRY + '''
{
    if (len >= CHACHA20_BLOCK_SIZE && (((uintptr_t)out | (uintptr_t)in) & 3u) == 0) {
        const uint32_t blocks = len / CHACHA20_BLOCK_SIZE;
        const uint32_t bytes = blocks * CHACHA20_BLOCK_SIZE;
        bench_chacha_rv32_blocks(ctx->state, out, in, blocks);
        out += bytes;
        in += bytes;
        len -= bytes;
    }
    if (len) {
        chacha20(ctx, out, in, len);
    }
}

bool bench_chacha_rv32_selftest(void)
{
    static const uint16_t sizes[] = {0, 1, 63, 64, 65, 127, 128, 129, 1192, 1280};
    uint8_t key[32] = {0x5a, 0xbe, 0x1c};
    _Alignas(4) uint8_t input[1284], expected[1284], actual[1284];

    for (size_t i = 0; i < sizeof(input); ++i) {
        input[i] = (i * 37u) ^ (i >> 2);
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        const unsigned offset = mode == 2 ? 1 : 0;
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
            struct chacha20_ctx base, fast;
            chacha20_init(&base, key, UINT64_C(0x0123456789abcdef) + i);
            base.state[12] = UINT32_MAX - 4;
            fast = base;
            memcpy(expected, input, sizeof(input));
            memcpy(actual, input, sizeof(input));
            chacha20(&base, expected + offset, input + offset, sizes[i]);
            bench_rv32_payload(&fast, actual + offset, mode == 1 ? input : actual + offset, sizes[i]);
            if (memcmp(actual, expected, sizeof(actual)) || memcmp(fast.state, base.state, sizeof(base.state))) {
                return false;
            }
        }
    }
    return true;
}

void hchacha20(''')
