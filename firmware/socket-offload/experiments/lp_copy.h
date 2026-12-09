#pragma once

#include <stddef.h>
#include <stdint.h>

enum { LP_COPY_SLOTS = 2, LP_COPY_SPANS = 4, LP_COPY_MAX_BYTES = 1536 };
enum { LP_COPY_FREE, LP_COPY_PENDING, LP_COPY_RUNNING, LP_COPY_READY };

typedef struct {
    const uint8_t *src;
    uint8_t *dst;
    uint32_t length;
} lp_copy_span_t;

typedef struct {
    uint32_t status;
    uint32_t spans;
    uint32_t cycles;
    lp_copy_span_t span[LP_COPY_SPANS];
} lp_copy_job_t;

_Static_assert(sizeof(lp_copy_job_t) == 60, "C6 HP/LP descriptor layout");

struct pbuf;
void lp_copy_start(void);
void lp_copy_pbuf(const struct pbuf *source, void *dest, uint16_t bytes);
void lp_copy_report(void);
void lp_copy_record_sdio_ready(void);
