#include "netmap_json.h"

#include <string.h>
#include <strings.h>

const char *const netmap_names[NETMAP_FIELD_COUNT] = {
    [NETMAP_NODE] = "Node",
    [NETMAP_PEERS] = "Peers",
    [NETMAP_PEERS_CHANGED] = "PeersChanged",
    [NETMAP_PEERS_REMOVED] = "PeersRemoved",
    [NETMAP_PEERS_PATCH] = "PeersChangedPatch",
    [NETMAP_FILTER] = "PacketFilter",
    [NETMAP_FILTERS] = "PacketFilters",
    [NETMAP_DERP] = "DERPMap",
    [NETMAP_HEALTH] = "Health",
};

typedef struct {
    const char *next;
    const char *end;
} json_reader_t;

static void whitespace(json_reader_t *r)
{
    while (r->next < r->end && (*r->next == ' ' || *r->next == '\t' ||
                                 *r->next == '\r' || *r->next == '\n')) {
        ++r->next;
    }
}

static bool take(json_reader_t *r, char c)
{
    if (r->next == r->end || *r->next != c) {
        return false;
    }
    ++r->next;
    return true;
}

static int hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

/* Field names are ASCII. Record escapes too so escaped names cannot evade
 * indexing of fields such as PacketFilter. Non-ASCII keys remain unmatched. */
static bool string(json_reader_t *r, char *key, size_t capacity)
{
    size_t used = 0;
    bool matchable = true;
    if (!take(r, '"')) {
        return false;
    }
    while (r->next < r->end) {
        unsigned int c = (unsigned char)*r->next++;
        if (c == '"') {
            if (key) {
                key[matchable ? used : 0] = '\0';
            }
            return true;
        }
        if (c < 0x20) {
            return false;
        }
        if (c == '\\') {
            if (r->next == r->end) {
                return false;
            }
            c = (unsigned char)*r->next++;
            if (c == 'u') {
                c = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    if (r->next == r->end) {
                        return false;
                    }
                    int nibble = hex_digit(*r->next++);
                    if (nibble < 0) {
                        return false;
                    }
                    c = (c << 4) | (unsigned)nibble;
                }
            } else if (!strchr("\"\\/bfnrt", c) || c == '\0') {
                return false;
            } else {
                /* No recognized field name contains one of these escapes. */
                matchable = false;
            }
        }
        if (key && matchable) {
            if (!c) {
                return false;
            }
            if (c > 0x7f || used + 1 >= capacity) {
                matchable = false;
            } else {
                key[used++] = (char)c;
            }
        }
    }
    return false;
}

static bool digits(json_reader_t *r)
{
    const char *start = r->next;
    while (r->next < r->end && *r->next >= '0' && *r->next <= '9') {
        ++r->next;
    }
    return r->next != start;
}

static bool number(json_reader_t *r)
{
    take(r, '-');
    if (!take(r, '0') && !digits(r)) {
        return false;
    }
    if (take(r, '.') && !digits(r)) {
        return false;
    }
    if (take(r, 'e') || take(r, 'E')) {
        if (!take(r, '+')) {
            take(r, '-');
        }
        return digits(r);
    }
    return true;
}

static bool literal(json_reader_t *r, const char *text, size_t length)
{
    if ((size_t)(r->end - r->next) < length || memcmp(r->next, text, length)) {
        return false;
    }
    r->next += length;
    return true;
}

static bool value(json_reader_t *r, unsigned depth)
{
    whitespace(r);
    if (r->next == r->end || depth >= 48) {
        return false;
    }
    switch (*r->next) {
    case '"':
        return string(r, NULL, 0);
    case 't':
        return literal(r, "true", 4);
    case 'f':
        return literal(r, "false", 5);
    case 'n':
        return literal(r, "null", 4);
    case '{':
    case '[': {
        bool object = *r->next++ == '{';
        char closing = object ? '}' : ']';
        whitespace(r);
        if (take(r, closing)) {
            return true;
        }
        do {
            whitespace(r);
            if (object) {
                if (!string(r, NULL, 0)) {
                    return false;
                }
                whitespace(r);
                if (!take(r, ':')) {
                    return false;
                }
            }
            if (!value(r, depth + 1)) {
                return false;
            }
            whitespace(r);
        } while (take(r, ','));
        return take(r, closing);
    }
    default:
        return number(r);
    }
}

bool netmap_json_index(const char *json, size_t size, netmap_span_t fields[NETMAP_FIELD_COUNT])
{
    memset(fields, 0, sizeof(*fields) * NETMAP_FIELD_COUNT);
    json_reader_t r = { json, json + size };
    whitespace(&r);
    if (!take(&r, '{')) {
        return false;
    }
    whitespace(&r);
    if (take(&r, '}')) {
        whitespace(&r);
        return r.next == r.end;
    }
    do {
        char key[24];
        whitespace(&r);
        if (!string(&r, key, sizeof(key))) {
            return false;
        }
        whitespace(&r);
        if (!take(&r, ':')) {
            return false;
        }
        whitespace(&r);
        const char *start = r.next;
        if (!value(&r, 1)) {
            return false;
        }
        for (unsigned i = 0; i < NETMAP_FIELD_COUNT; ++i) {
            bool policy = i == NETMAP_FILTER || i == NETMAP_FILTERS;
            if (!(policy ? strcmp(key, netmap_names[i]) : strcasecmp(key, netmap_names[i]))) {
                if (fields[i].data) {
                    return false;
                }
                fields[i] = (netmap_span_t){ start, (size_t)(r.next - start) };
                break;
            }
        }
        whitespace(&r);
    } while (take(&r, ','));
    if (!take(&r, '}')) {
        return false;
    }
    whitespace(&r);
    return r.next == r.end;
}

bool netmap_json_visit_derp_regions(netmap_span_t map, netmap_value_visitor_t visit,
                                    void *context, bool *found)
{
    *found = false;
    if (!map.data) {
        return true;
    }
    json_reader_t reader = { map.data, map.data + map.size };
    if (!take(&reader, '{')) {
        return true;
    }
    whitespace(&reader);
    if (take(&reader, '}')) {
        return true;
    }
    do {
        char key[24];
        whitespace(&reader);
        if (!string(&reader, key, sizeof(key))) {
            return false;
        }
        whitespace(&reader);
        if (!take(&reader, ':')) {
            return false;
        }
        whitespace(&reader);
        if (strcasecmp(key, "Regions") != 0) {
            if (!value(&reader, 1)) {
                return false;
            }
            whitespace(&reader);
            continue;
        }
        *found = true;
        bool object = take(&reader, '{');
        if (!object && !take(&reader, '[')) {
            return value(&reader, 1);
        }
        char closing = object ? '}' : ']';
        whitespace(&reader);
        if (take(&reader, closing)) {
            return true;
        }
        do {
            whitespace(&reader);
            if (object) {
                if (!string(&reader, NULL, 0)) {
                    return false;
                }
                whitespace(&reader);
                if (!take(&reader, ':')) {
                    return false;
                }
                whitespace(&reader);
            }
            const char *start = reader.next;
            if (!value(&reader, 1) ||
                !visit((netmap_span_t){ start, (size_t)(reader.next - start) }, context)) {
                return false;
            }
            whitespace(&reader);
        } while (take(&reader, ','));
        return take(&reader, closing);
    } while (take(&reader, ','));
    return take(&reader, '}');
}
