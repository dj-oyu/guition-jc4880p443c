#pragma once

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *data;
    size_t size;
} netmap_span_t;

typedef enum {
    NETMAP_NODE,
    NETMAP_PEERS,
    NETMAP_PEERS_CHANGED,
    NETMAP_PEERS_REMOVED,
    NETMAP_PEERS_PATCH,
    NETMAP_FILTER,
    NETMAP_FILTERS,
    NETMAP_DERP,
    NETMAP_HEALTH,
    NETMAP_FIELD_COUNT,
} netmap_field_t;

extern const char *const netmap_names[NETMAP_FIELD_COUNT];

/* Validate the JSON and index selected fields without allocating a DOM. */
bool netmap_json_index(const char *json, size_t size, netmap_span_t fields[NETMAP_FIELD_COUNT]);

typedef bool (*netmap_value_visitor_t)(netmap_span_t value, void *context);

/* Visit each DERP region without allocating the full DERPMap DOM. */
bool netmap_json_visit_derp_regions(netmap_span_t map, netmap_value_visitor_t visit,
                                    void *context, bool *found);
