#pragma once

#include <stdatomic.h>
#include <stdint.h>

enum { ZERO_WIRE_ITEMS = 30, ZERO_WIRE_BODY_CAPACITY = 16 * 1024 };

typedef struct {
    char title[220], link[240], creator[64], summary[560], action[48];
    int year, month, day;
    char *body; /* Newline-delimited HTML blocks prefixed by kind. */
} zero_wire_article_t;

typedef struct {
    unsigned count;
    zero_wire_article_t items[ZERO_WIRE_ITEMS];
} zero_wire_feed_t;

zero_wire_feed_t *zero_wire_fetch(const _Atomic unsigned *generation, unsigned request);
void zero_wire_feed_free(zero_wire_feed_t *feed);
