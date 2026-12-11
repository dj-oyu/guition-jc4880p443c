#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int64_t next;
    bool repeated;
} p4_key_repeat_t;

static inline void p4_key_repeat_start(p4_key_repeat_t *repeat, int64_t now)
{
    *repeat = (p4_key_repeat_t){ .next = now + 400000 };
}

static inline bool p4_key_repeat_tick(p4_key_repeat_t *repeat, bool inside, int64_t now)
{
    if (!inside) repeat->next = 0;
    if (!repeat->next || now < repeat->next) return false;
    repeat->next = now + 65000;
    repeat->repeated = true;
    return true;
}

static inline bool p4_key_repeat_release(p4_key_repeat_t *repeat)
{
    const bool tap = repeat->next && !repeat->repeated;
    *repeat = (p4_key_repeat_t){0};
    return tap;
}
