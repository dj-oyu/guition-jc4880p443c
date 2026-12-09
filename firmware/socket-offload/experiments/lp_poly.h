#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { LP_POLY_SLOTS = 2, LP_POLY_KEY_SIZE = 32 };
enum { LP_POLY_FREE = 0, LP_POLY_PENDING, LP_POLY_READY };

typedef struct {
    uint32_t status;
    uint32_t cycles;
    uint64_t nonce;
    uint8_t session_key[LP_POLY_KEY_SIZE];
    uint8_t one_time_key[LP_POLY_KEY_SIZE];
} lp_poly_slot_t;

_Static_assert(sizeof(lp_poly_slot_t) == 80, "Shared HP and LP slot layout");

void lp_poly_start(void);
bool lp_poly_submit(const uint8_t key[LP_POLY_KEY_SIZE], uint64_t nonce);
bool lp_poly_take(const uint8_t key[LP_POLY_KEY_SIZE], uint64_t nonce,
                  uint8_t result[LP_POLY_KEY_SIZE]);
