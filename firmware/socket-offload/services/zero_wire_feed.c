/* RSS and HTML parsing adapted from dj-oyu/esp32s31-rss-signage
 * at 1237b62, under the MIT license in firmware/components/mu_render/LICENSE.
 */
#include "zero_wire_feed.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "p4_socket_transport.h"

/* ---------- text helpers ---------- */

static int utf8_put(char *d, uint32_t cp)
{
    if (cp < 0x80) { d[0] = cp; return 1; }
    if (cp < 0x800) { d[0] = 0xC0 | (cp >> 6); d[1] = 0x80 | (cp & 0x3F); return 2; }
    if (cp < 0x10000) {
        d[0] = 0xE0 | (cp >> 12); d[1] = 0x80 | ((cp >> 6) & 0x3F); d[2] = 0x80 | (cp & 0x3F);
        return 3;
    }
    d[0] = 0xF0 | (cp >> 18); d[1] = 0x80 | ((cp >> 12) & 0x3F);
    d[2] = 0x80 | ((cp >> 6) & 0x3F); d[3] = 0x80 | (cp & 0x3F);
    return 4;
}

// Copy src[0..len) into dst (size n): unwrap CDATA, drop tags, decode
// entities, collapse white space. Never cuts a UTF-8 character in half.
static void clean_text(char *dst, size_t n, const char *src, size_t len)
{
    const char *end = src + len;
    if (len >= 12 && strncmp(src, "<![CDATA[", 9) == 0) {
        src += 9;
        const char *e = strstr(src, "]]>");
        if (e && e < end) end = e;
    }
    size_t o = 0;
    bool space = false;
    while (src < end && o + 5 < n) {
        char c = *src;
        if (c == '<') {  // tag inside the text (HTML in CDATA)
            const char *e = memchr(src, '>', end - src);
            src = e ? e + 1 : end;
            space = true;
            continue;
        }
        if (isspace((unsigned char)c)) {
            space = true;
            src++;
            continue;
        }
        if (space && o > 0) dst[o++] = ' ';
        space = false;
        if (c == '&') {
            const char *semi = memchr(src, ';', end - src < 10 ? end - src : 10);
            if (semi) {
                size_t el = semi - src - 1;
                const char *e = src + 1;
                uint32_t cp = 0;
                if (el == 3 && !strncmp(e, "amp", 3)) cp = '&';
                else if (el == 2 && !strncmp(e, "lt", 2)) cp = '<';
                else if (el == 2 && !strncmp(e, "gt", 2)) cp = '>';
                else if (el == 4 && !strncmp(e, "quot", 4)) cp = '"';
                else if (el == 4 && !strncmp(e, "apos", 4)) cp = '\'';
                else if (el == 4 && !strncmp(e, "nbsp", 4)) cp = ' ';
                else if (el > 1 && e[0] == '#') {
                    cp = (e[1] == 'x' || e[1] == 'X') ? strtoul(e + 2, NULL, 16) : strtoul(e + 1, NULL, 10);
                }
                if (cp) {
                    o += utf8_put(dst + o, cp);
                    src = semi + 1;
                    continue;
                }
            }
        }
        // Copy one whole UTF-8 character
        int cl = 1;
        unsigned char u = (unsigned char)c;
        if (u >= 0xF0) cl = 4; else if (u >= 0xE0) cl = 3; else if (u >= 0xC0) cl = 2;
        if (src + cl > end || o + cl + 1 >= n) break;
        memcpy(dst + o, src, cl);
        o += cl;
        src += cl;
    }
    dst[o] = '\0';
}

// Find <tag>...</tag> inside [p, end); returns value start and sets *len.
static const char *find_tag(const char *p, const char *end, const char *tag, size_t *len)
{
    char open[40], close[40];
    snprintf(open, sizeof(open), "<%s", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    size_t ol = strlen(open);
    for (const char *s = p; s && s < end; s++) {
        s = memchr(s, '<', end - s);
        if (!s) return NULL;
        if ((size_t)(end - s) > ol && !strncmp(s, open, ol) && (s[ol] == '>' || s[ol] == ' ')) {
            const char *v = memchr(s, '>', end - s);
            if (!v) return NULL;
            v++;
            const char *e = strstr(v, close);
            if (!e || e > end) return NULL;
            *len = e - v;
            return v;
        }
    }
    return NULL;
}

static void tag_text(char *dst, size_t n, const char *p, const char *end, const char *tag)
{
    size_t len;
    const char *v = find_tag(p, end, tag, &len);
    if (v) {
        clean_text(dst, n, v, len);
    } else {
        dst[0] = '\0';
    }
}

/* ---------- article body: HTML -> blocks ---------- */

typedef struct {
    char *buf;
    size_t len, cap;
    bool in_block;   // a block is open
    bool space;      // pending space inside the block
    bool fresh;      // nothing written to the open block yet
    char kind;
} body_t;

static void body_put(body_t *b, const char *s, size_t n)
{
    if (b->len + n + 2 >= b->cap) return;  // full: drop the rest
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

static void body_end(body_t *b)
{
    if (b->in_block) {
        // drop empty blocks
        if (b->len > 0 && b->buf[b->len - 1] == b->kind && (b->len == 1 || b->buf[b->len - 2] == '\n')) {
            b->len--;
            b->buf[b->len] = '\0';
        } else {
            body_put(b, "\n", 1);
        }
    }
    b->in_block = false;
    b->space = false;
}

static void body_begin(body_t *b, char kind)
{
    body_end(b);
    b->kind = kind;
    b->in_block = true;
    b->fresh = true;
    body_put(b, &kind, 1);
}

// Convert the HTML of <content:encoded> to blocks (see feed.h).
static char *html_to_body(const char *src, size_t len)
{
    const char *end = src + len;
    if (len >= 12 && strncmp(src, "<![CDATA[", 9) == 0) {
        src += 9;
        const char *e = strstr(src, "]]>");
        if (e && e < end) end = e;
    }
    body_t b = {.cap = ZERO_WIRE_BODY_CAPACITY};
    b.buf = heap_caps_malloc(b.cap, MALLOC_CAP_SPIRAM);
    if (!b.buf) return NULL;
    b.buf[0] = '\0';
    bool pre = false;

    while (src < end) {
        if (*src == '<') {
            const char *e = memchr(src, '>', end - src);
            if (!e) break;
            bool close = src[1] == '/';
            const char *n = src + (close ? 2 : 1);
            size_t nl = 0;
            while (n + nl < e && isalnum((unsigned char)n[nl])) nl++;
            char name[12] = {0};
            if (nl < sizeof(name)) memcpy(name, n, nl);
            src = e + 1;

            if (!strcmp(name, "p") || !strcmp(name, "li") || !strcmp(name, "h2") || !strcmp(name, "h3") ||
                !strcmp(name, "figcaption")) {
                if (close) {
                    body_end(&b);
                } else {
                    char k = name[0] == 'l' ? 'L' : !strcmp(name, "h2") ? 'H' : !strcmp(name, "h3") ? 'h' : 'P';
                    body_begin(&b, k);
                }
            } else if (!strcmp(name, "pre")) {
                pre = !close;
                if (pre) body_begin(&b, 'C'); else body_end(&b);
            } else if (!strcmp(name, "br")) {
                if (b.in_block) body_begin(&b, b.kind);
            }  // other tags (a, strong, time, img, ul, ol, figure) only wrap text
            continue;
        }
        if (!b.in_block) {  // text outside any block
            if (isspace((unsigned char)*src)) { src++; continue; }
            body_begin(&b, 'P');
        }
        if (pre && *src == '\n') {
            body_begin(&b, 'C');
            src++;
            continue;
        }
        if (isspace((unsigned char)*src)) {
            if (pre) { body_put(&b, " ", 1); b.fresh = false; } else b.space = true;
            src++;
            continue;
        }
        // one run of text up to the next tag / space
        const char *r = src;
        while (r < end && *r != '<' && !isspace((unsigned char)*r)) r++;
        char tmp[256];
        size_t rl = r - src < (int)sizeof(tmp) - 8 ? r - src : sizeof(tmp) - 8;
        clean_text(tmp, sizeof(tmp), src, rl);
        if (b.space && !b.fresh) body_put(&b, " ", 1);
        b.space = false;
        b.fresh = false;
        body_put(&b, tmp, strlen(tmp));
        src = r;
    }
    body_end(&b);

    // drop the trailing "View details" link paragraph
    const char *vd = "PView details\n";
    size_t vl = strlen(vd);
    if (b.len >= vl && !strcmp(b.buf + b.len - vl, vd)) {
        b.len -= vl;
        b.buf[b.len] = '\0';
    }
    char *out = heap_caps_realloc(b.buf, b.len + 1, MALLOC_CAP_SPIRAM);
    return out ? out : b.buf;
}

static void parse_date(zero_wire_article_t *it, const char *s)
{
    // RFC 822: "Tue, 08 Dec 2026 00:00:00 GMT"
    static const char *mon = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char m[4] = {0};
    int d = 0, y = 0;
    const char *c = strchr(s, ',');
    if (sscanf(c ? c + 1 : s, "%d %3s %d", &d, m, &y) == 3) {
        const char *f = strstr(mon, m);
        if (f) {
            it->day = d;
            it->month = (f - mon) / 3 + 1;
            it->year = y;
        }
    }
}

static unsigned parse_feed(const char *body, size_t len, zero_wire_article_t *items, unsigned max)
{
    const char *end = body + len;
    unsigned n = 0;
    const char *p = body;
    while (n < max) {
        size_t il;
        const char *v = find_tag(p, end, "item", &il);
        if (!v) break;
        const char *ie = v + il;
        zero_wire_article_t *it = &items[n];
        memset(it, 0, sizeof(*it));
        tag_text(it->title, sizeof(it->title), v, ie, "title");
        tag_text(it->link, sizeof(it->link), v, ie, "link");
        tag_text(it->creator, sizeof(it->creator), v, ie, "dc:creator");
        char date[48];
        tag_text(date, sizeof(date), v, ie, "pubDate");
        parse_date(it, date);

        char desc[sizeof(it->summary) + 64];
        tag_text(desc, sizeof(desc), v, ie, "description");
        // "Prioritize patching. Microsoft published..." -> action + summary
        const char *dot = strstr(desc, ". ");
        if (dot && dot - desc < (int)sizeof(it->action) - 1 && dot - desc < 40) {
            memcpy(it->action, desc, dot - desc);
            it->action[dot - desc] = '\0';
            strlcpy(it->summary, dot + 2, sizeof(it->summary));
        } else {
            strlcpy(it->summary, desc, sizeof(it->summary));
        }
        if (it->title[0]) {
            size_t body_size;
            const char *html = find_tag(v, ie, "content:encoded", &body_size);
            it->body = html ? html_to_body(html, body_size) : NULL;
            ++n;
        }
        p = ie;
    }
    return n;
}

static const char feed_url[] = "https://radar.cloudflare.com/zero-wire/feed";
enum { FEED_CAPACITY = 512 * 1024 };

void zero_wire_feed_free(zero_wire_feed_t *feed)
{
    if (feed) {
        for (unsigned i = 0; i < feed->count; ++i) {
            free(feed->items[i].body);
        }
        free(feed);
    }
}

zero_wire_feed_t *zero_wire_fetch(const _Atomic unsigned *generation, unsigned request)
{
    esp_transport_handle_t transport = p4_socket_transport_init(true);
    if (!transport) {
        return NULL;
    }
    const esp_http_client_config_t config = {
        .url = feed_url, .transport = transport, .timeout_ms = 9000,
        .buffer_size = 4096, .disable_auto_redirect = true, .user_agent = "GUITION-Zero-Wire/2.0",
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    zero_wire_feed_t *feed = NULL;
    if (http) {
        esp_http_client_set_header(http, "Accept", "application/rss+xml");
        esp_http_client_set_header(http, "Accept-Encoding", "identity");
        if (esp_http_client_open(http, 0) == ESP_OK && esp_http_client_fetch_headers(http) >= 0 &&
            esp_http_client_get_status_code(http) == 200) {
            char *xml = heap_caps_malloc(FEED_CAPACITY + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (xml) {
                size_t used = 0;
                const int64_t deadline = esp_timer_get_time() + 20000000;
                while (used < FEED_CAPACITY && request == atomic_load(generation) &&
                       esp_timer_get_time() < deadline) {
                    const size_t room = FEED_CAPACITY - used;
                    const int received = esp_http_client_read(http, xml + used, room > 4096 ? 4096 : room);
                    if (received <= 0) {
                        break;
                    }
                    used += received;
                }
                xml[used] = 0;
                if (used && request == atomic_load(generation) &&
                    (esp_http_client_is_complete_data_received(http) || strstr(xml, "</rss>"))) {
                    feed = heap_caps_calloc(1, sizeof(*feed), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                    if (feed) {
                        feed->count = parse_feed(xml, used, feed->items, ZERO_WIRE_ITEMS);
                        if (!feed->count) {
                            zero_wire_feed_free(feed);
                            feed = NULL;
                        }
                    }
                }
                free(xml);
            }
        }
        esp_http_client_cleanup(http);
    }
    esp_transport_destroy(transport);
    return feed;
}
