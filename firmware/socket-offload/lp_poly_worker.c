#include "lp_poly.h"

#include <stddef.h>
#include <string.h>

#include "riscv/csr.h"
#include "ulp_lp_core_utils.h"

lp_poly_slot_t poly_slots[LP_POLY_SLOTS];

extern void bench_chacha_rv32_blocks(uint32_t *state, uint8_t *output,
                                     const uint8_t *input, uint32_t blocks);

static void generate_key(lp_poly_slot_t *slot)
{
    uint32_t state[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        [14] = (uint32_t)slot->nonce,
        [15] = (uint32_t)(slot->nonce >> 32),
    };
    uint32_t block[16] = { 0 };
    memcpy(state + 4, slot->session_key, LP_POLY_KEY_SIZE);
    bench_chacha_rv32_blocks(state, (uint8_t *)block, (const uint8_t *)block, 1);
    memcpy(slot->one_time_key, block, LP_POLY_KEY_SIZE);

    volatile uint32_t *state_words = state;
    volatile uint32_t *block_words = block;
    for (size_t i = 0; i < 16; ++i) {
        state_words[i] = 0;
        block_words[i] = 0;
    }
}

int main(void)
{
    for (;;) {
        bool worked = false;
        for (unsigned i = 0; i < LP_POLY_SLOTS; ++i) {
            lp_poly_slot_t *slot = &poly_slots[i];
            if (__atomic_load_n(&slot->status, __ATOMIC_ACQUIRE) == LP_POLY_PENDING) {
                uint32_t start = RV_READ_CSR(mcycle);
                generate_key(slot);
                slot->cycles = RV_READ_CSR(mcycle) - start;
                __atomic_store_n(&slot->status, LP_POLY_READY, __ATOMIC_RELEASE);
                worked = true;
            }
        }
        if (!worked) {
            ulp_lp_core_delay_us(6);
        }
    }
}
