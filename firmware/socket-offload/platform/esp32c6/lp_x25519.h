#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { LP_X25519_BYTES = 32 };
enum { LP_X25519_PENDING = 1, LP_X25519_RUNNING, LP_X25519_READY, LP_X25519_FAILED };

typedef struct {
    uint32_t state;
    uint32_t cycles;
    uint8_t private_key[LP_X25519_BYTES];
    uint8_t public_key[LP_X25519_BYTES];
} lp_x25519_mailbox_t;

void lp_x25519_start(void);
bool lp_x25519_take(uint8_t private_key[LP_X25519_BYTES], uint8_t public_key[LP_X25519_BYTES],
                    uint32_t *cycles);
