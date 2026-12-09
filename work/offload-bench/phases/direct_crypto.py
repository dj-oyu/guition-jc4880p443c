"""Optimize the existing WireGuard ChaCha20 implementation for aligned buffers."""

ALIGNED = r'''
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
static void chacha20_aligned(struct chacha20_ctx *ctx, uint8_t *out,
                            const uint8_t *in, uint32_t len)
{
    out = __builtin_assume_aligned(out, sizeof(uint32_t));
    in = __builtin_assume_aligned(in, sizeof(uint32_t));
    while (len > 0) {
        uint32_t stream[16];
        memcpy(stream, ctx->state, sizeof(stream));
        TWENTY_ROUNDS(stream);
        for (unsigned i = 0; i < 16; ++i) {
            stream[i] += ctx->state[i];
        }
        ctx->state[12] = PLUSONE(ctx->state[12]);

        const uint32_t size = len > CHACHA20_BLOCK_SIZE ? CHACHA20_BLOCK_SIZE : len;
        const uint32_t words = size / sizeof(uint32_t);
        for (uint32_t i = 0; i < words; ++i) {
            uint32_t word;
            memcpy(&word, in + i * sizeof(word), sizeof(word));
            word ^= stream[i];
            memcpy(out + i * sizeof(word), &word, sizeof(word));
        }
        for (uint32_t i = words * sizeof(uint32_t); i < size; ++i) {
            out[i] = in[i] ^ ((const uint8_t *)stream)[i];
        }
        len -= size;
        out += size;
        in += size;
    }
}
#endif

'''

ENTRY = "void chacha20(struct chacha20_ctx *ctx, uint8_t *out, const uint8_t *in, uint32_t len) {"
DISPATCH = r'''
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    if ((((uintptr_t)out | (uintptr_t)in) & (sizeof(uint32_t) - 1)) == 0) {
        chacha20_aligned(ctx, out, in, len);
        return;
    }
#endif
'''


def optimize(component, edit):
    source = component / "components/wireguard_lwip/src/crypto/refc/chacha20.c"
    edit(source, ENTRY, ALIGNED + ENTRY + DISPATCH)
    edit(component / "CMakeLists.txt",
         '    set_source_files_properties(src/nacl_box.c ${WG_CRYPTO} PROPERTIES COMPILE_OPTIONS "-O2")',
         '''    set_source_files_properties(src/nacl_box.c ${WG_CRYPTO} PROPERTIES COMPILE_OPTIONS "-O2")
    set_source_files_properties(
        "${WG_DIR}/crypto/refc/chacha20.c"
        "${WG_DIR}/crypto/refc/poly1305-donna.c"
        PROPERTIES COMPILE_OPTIONS "-O3"
    )''')
