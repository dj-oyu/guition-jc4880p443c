/* Included by the MicroLink coordinator in the C6 build. */
#include "netmap_json.h"

static bool c6_netmap_group(cJSON *object, const netmap_span_t *fields,
                            const netmap_field_t *group, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        netmap_field_t key = group[i];
        const netmap_span_t field = fields[key];
        if (!field.data) {
            continue;
        }
        const char *end = NULL;
        cJSON *value = cJSON_ParseWithLengthOpts(field.data, field.size, &end, false);
        if (!value || end != field.data + field.size ||
            !cJSON_AddItemToObjectCS(object, netmap_names[key], value)) {
            ESP_LOGE(TAG, "Netmap %s parse failed at %u/%u B (free=%u B, largest=%u B)",
                     netmap_names[key], end ? (unsigned)(end - field.data) : 0, (unsigned)field.size,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
            cJSON_Delete(value);
            return false;
        }
    }
    return true;
}

static void c6_netmap_clear_group(cJSON *object)
{
    cJSON_Delete(object->child);
    object->child = NULL;
}

static void c6_netmap_update_address(microlink_t *ml, cJSON *object)
{
    cJSON *node = cJSON_GetObjectItem(object, "Node");
    cJSON *addresses = cJSON_GetObjectItem(node, "Addresses");
    if (addresses && addresses_ip6(addresses, ml->vpn_ip6)) {
        ml->has_vpn_ip6 = true;
    }
    const char *address = cJSON_GetStringValue(cJSON_GetArrayItem(addresses, 0));
    unsigned a, b, c, d;
    if (address && sscanf(address, "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
        uint32_t ip = (a << 24) | (b << 16) | (c << 8) | d;
        if (ip != ml->vpn_ip) {
            ml->vpn_ip = ip;
            ESP_LOGI(TAG, "VPN IP updated via long-poll");
        }
    }
}

typedef struct {
    microlink_t *ml;
    size_t count;
} derp_regions_context_t;

static bool c6_parse_derp_region(netmap_span_t field, void *arg)
{
    derp_regions_context_t *regions = arg;
    if (regions->count >= ML_MAX_DERP_REGIONS) {
        return true;
    }
    const char *end = NULL;
    cJSON *value = cJSON_ParseWithLengthOpts(field.data, field.size, &end, false);
    if (!value || end != field.data + field.size) {
        cJSON_Delete(value);
        return false;
    }
    parse_derp_region(&regions->ml->derp_regions[regions->count++], value);
    cJSON_Delete(value);
    return true;
}

static bool c6_apply_netmap(microlink_t *ml, const char *json, size_t length, bool initial)
{
    static const netmap_field_t identity[] = { NETMAP_NODE, NETMAP_HEALTH };
    static const netmap_field_t peers[] = {
        NETMAP_PEERS, NETMAP_PEERS_CHANGED, NETMAP_PEERS_REMOVED, NETMAP_PEERS_PATCH,
    };
    static const netmap_field_t policy[] = { NETMAP_FILTER, NETMAP_FILTERS };
    netmap_span_t fields[NETMAP_FIELD_COUNT];
    if (!netmap_json_index(json, length, fields)) {
        ESP_LOGE(TAG, "Malformed netmap JSON (%u bytes)", (unsigned)length);
        return false;
    }

    cJSON object = { .type = cJSON_Object };
    if (!c6_netmap_group(&object, fields, policy, sizeof(policy) / sizeof(*policy))) {
        goto fail;
    }
    ml_filter_update_from_map(&object);
    c6_netmap_clear_group(&object);

    if (!c6_netmap_group(&object, fields, identity, sizeof(identity) / sizeof(*identity))) {
        goto fail;
    }
    log_map_health(&object);
    if (initial) {
        parse_self_node_from_map(ml, &object);
    } else {
        c6_netmap_update_address(ml, &object);
    }
    c6_netmap_clear_group(&object);

    if (initial || ml->config.streaming_map_fetch) {
        derp_regions_context_t regions = { .ml = ml };
        bool present;
        if (!netmap_json_visit_derp_regions(fields[NETMAP_DERP], c6_parse_derp_region, &regions, &present)) {
            ESP_LOGE(TAG, "Could not decode DERP region %u", (unsigned)regions.count);
            goto fail;
        }
        if (present) {
            ml->derp_region_count = regions.count;
            ESP_LOGI(TAG, "DERPMap: parsed %d regions", ml->derp_region_count);
        }
    }

    if (!c6_netmap_group(&object, fields, peers, sizeof(peers) / sizeof(*peers))) {
        goto fail;
    }
    parse_peers_from_map_response(ml, &object);
    c6_netmap_clear_group(&object);
    ml_wg_mgr_wake(ml);
    return true;

fail:
    c6_netmap_clear_group(&object);
    return false;
}
