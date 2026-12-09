#include "p4_rss.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "p4_panel.h"
#include "p4_socket_transport.h"

enum { ITEM_COUNT = 12, FEED_CAPACITY = 512 * 1024 };
static const char feed_url[] = "https://radar.cloudflare.com/zero-wire/feed";
static const mu_area_t previous_box = { 55, 378, 190, 432 };
static const mu_area_t next_box = { 201, 378, 336, 432 };
static const mu_area_t refresh_box = { 610, 378, 742, 432 };
static const mu_area_t close_box = { 48, 35, 83, 68 };

typedef struct {
    char title[220];
    char summary[650];
} article_t;

static article_t articles[ITEM_COUNT];
static article_t fetched[ITEM_COUNT];
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static _Atomic unsigned page;
static _Atomic bool pending_fetch, dirty;
static unsigned count, selected;
static bool loading, failed;
static mu_font_t font;

static void plain_text(char *out, size_t capacity, const char *p, const char *end)
{
    static const struct { const char *entity; char ch; } entities[] = {
        {"&amp;", '&'}, {"&quot;", '"'}, {"&apos;", '\''}, {"&lt;", '<'}, {"&gt;", '>'},
        {"&nbsp;", ' '}, {"&#39;", '\''}, {"&#8217;", '\''}, {"&#8211;", '-'}, {"&#8212;", '-'},
    };
    size_t used = 0;
    const char *cdata_end = NULL;
    while (p < end && used + 1 < capacity) {
        unsigned char ch = *p;
        if (*p == '<' && end - p >= 9 && !memcmp(p, "<![CDATA[", 9)) {
            p += 9;
            cdata_end = strstr(p, "]]>");
            continue;
        }
        if (p == cdata_end) {
            p += 3;
            cdata_end = NULL;
            continue;
        }
        if (*p == '<') {
            const char *close = memchr(p, '>', end - p);
            if (close) {
                p = close;
                ch = ' ';
            }
        } else if (*p == '&') {
            for (unsigned i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
                size_t len = strlen(entities[i].entity);
                if ((size_t)(end - p) >= len && !memcmp(p, entities[i].entity, len)) {
                    p += len - 1;
                    ch = entities[i].ch;
                    break;
                }
            }
        } else if ((unsigned char)*p >= 128) {
            if (end - p >= 3 && (unsigned char)p[0] == 0xe2 && (unsigned char)p[1] == 0x80) {
                const unsigned char cp = p[2];
                ch = cp == 0x99 || cp == 0x98 ? '\'' : cp == 0x9c || cp == 0x9d ? '"' : '-';
                p += 2;
            } else {
                ++p;
                while (p < end && ((unsigned char)*p & 0xc0) == 0x80) {
                    ++p;
                }
                continue;
            }
        }
        if (isspace(ch)) {
            if (used && out[used - 1] != ' ') {
                out[used++] = ' ';
            }
        } else if (ch >= 32 && ch < 127) {
            out[used++] = ch;
        }
        ++p;
    }
    if (used && out[used - 1] == ' ') {
        --used;
    }
    out[used] = 0;
}

static void extract(char *out, size_t capacity, const char *item, const char *end,
                    const char *start, const char *close)
{
    const char *begin = strstr(item, start);
    if (begin && begin < end) {
        begin += strlen(start);
        const char *finish = strstr(begin, close);
        if (finish && finish <= end) {
            plain_text(out, capacity, begin, finish);
            return;
        }
    }
    out[0] = 0;
}

static unsigned parse_feed(const char *xml)
{
    unsigned n = 0;
    const char *item = xml;
    while (n < ITEM_COUNT && (item = strstr(item, "<item>"))) {
        const char *end = strstr(item, "</item>");
        if (!end) {
            break;
        }
        article_t *article = &fetched[n];
        extract(article->title, sizeof(article->title), item, end, "<title>", "</title>");
        extract(article->summary, sizeof(article->summary), item, end, "<description>", "</description>");
        if (article->title[0]) {
            ++n;
        }
        item = end + sizeof("</item>") - 1;
    }
    return n;
}

static unsigned fetch(unsigned request)
{
    unsigned result = 0;
    esp_transport_handle_t transport = p4_socket_transport_init(true);
    if (!transport) {
        return 0;
    }
    const esp_http_client_config_t config = {
        .url = feed_url, .transport = transport, .timeout_ms = 9000,
        .buffer_size = 4096, .disable_auto_redirect = true, .user_agent = "GUITION-Zero-Wire/1.0",
    };
    esp_http_client_handle_t http = esp_http_client_init(&config);
    if (http) {
        esp_http_client_set_header(http, "Accept", "application/rss+xml");
        esp_http_client_set_header(http, "Accept-Encoding", "identity");
        if (esp_http_client_open(http, 0) == ESP_OK && esp_http_client_fetch_headers(http) >= 0 &&
            esp_http_client_get_status_code(http) == 200) {
            char *xml = heap_caps_malloc(FEED_CAPACITY + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (xml) {
                size_t used = 0;
                const int64_t end = esp_timer_get_time() + 20000000;
                while (used < FEED_CAPACITY && request == atomic_load(&page) && esp_timer_get_time() < end) {
                    size_t room = FEED_CAPACITY - used;
                    int size = esp_http_client_read(http, xml + used, room > 4096 ? 4096 : room);
                    if (size <= 0) {
                        break;
                    }
                    used += size;
                }
                xml[used] = 0;
                result = parse_feed(xml);
                free(xml);
            }
        }
        esp_http_client_cleanup(http);
    }
    esp_transport_destroy(transport);
    return result;
}

static void label(const mu_dc_t *dc, int x, int y, const char *text)
{
    mu_draw_text(dc, x, y, font, MU_RGB(0x252638), text);
}

static void block_text(const mu_dc_t *dc, int y, const char *text, unsigned lines)
{
    while (*text && lines--) {
        char line[88];
        unsigned length = 0, space = 0;
        while (text[length] && length + 1 < sizeof(line)) {
            if (text[length] == ' ') {
                space = length;
            }
            line[length] = text[length];
            line[length + 1] = 0;
            if (mu_text_width(font, line) > 658) {
                break;
            }
            ++length;
        }
        if (text[length] && space) {
            length = space;
        }
        if (!length) {
            break;
        }
        line[length] = 0;
        label(dc, 65, y, line);
        y += 35;
        text += length;
        while (*text == ' ') {
            ++text;
        }
    }
}

static void button(const mu_dc_t *dc, const mu_area_t *area, const char *text)
{
    mu_fill_vgrad(dc, area, 0xf7f7fa, 0xb3b5c3);
    mu_border(dc, area, 1, MU_RGB(0x555669), MU_SIDE_ALL);
    label(dc, area->x1 + (mu_w(area) - mu_text_width(font, text)) / 2,
          area->y1 + (mu_h(area) - mu_font_line_h(font)) / 2, text);
}

static void draw(uint16_t *pixels)
{
    article_t article = {0};
    portENTER_CRITICAL(&lock);
    const unsigned total = count, index = selected;
    const bool busy = loading, error = failed;
    if (total) {
        article = articles[index];
    }
    portEXIT_CRITICAL(&lock);

    const mu_area_t full = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    const mu_dc_t dc = { .buf = pixels, .buf_area = full, .clip = full };
    mu_fill_vgrad(&dc, &full, 0x545871, 0x393c53);
    const mu_area_t frame = mu_rect(36, 26, 728, 428);
    const mu_area_t content = mu_rect(52, 85, 696, 283);
    const mu_area_t mark = mu_rect(59, 45, 14, 14);
    mu_fill_vgrad(&dc, &frame, 0xe4e4ea, 0xbfc1ca);
    mu_border(&dc, &frame, 1, MU_RGB(0x57586a), MU_SIDE_ALL);
    button(&dc, &close_box, "");
    mu_border(&dc, &mark, 1, MU_RGB(0x474958), MU_SIDE_ALL);
    const char *title = "Cloudflare Zero Wire";
    label(&dc, (800 - mu_text_width(font, title)) / 2, 34, title);
    mu_fill(&dc, &content, MU_RGB(0xf8f8fb));
    mu_border(&dc, &content, 1, MU_RGB(0x898b9c), MU_SIDE_ALL);
    if (total) {
        block_text(&dc, 95, article.title, 2);
        mu_hline(&dc, 65, 731, 171, MU_RGB(0xbbbccc));
        block_text(&dc, 179, article.summary, 5);
        button(&dc, &previous_box, "Previous");
        button(&dc, &next_box, "Next");
        char info[32];
        snprintf(info, sizeof(info), "%u / %u%s", index + 1, total, error ? " (saved)" : "");
        label(&dc, 385, 385, info);
    } else {
        label(&dc, 65, 118, busy ? "Loading articles..." : "Feed unavailable. Tap Refresh.");
    }
    button(&dc, &refresh_box, busy ? "Loading" : "Refresh");
}

void p4_rss_open(mu_font_t face)
{
    font = face;
    portENTER_CRITICAL(&lock);
    loading = true;
    failed = false;
    portEXIT_CRITICAL(&lock);
    atomic_fetch_add(&page, 1);
    atomic_store(&pending_fetch, true);
    panel_ui_show(draw);
}

void p4_rss_close(void)
{
    atomic_fetch_add(&page, 1);
    atomic_store(&pending_fetch, false);
}

bool p4_rss_click(int x, int y)
{
    if (mu_has_point(&close_box, x, y)) {
        return true;
    }
    portENTER_CRITICAL(&lock);
    if (mu_has_point(&refresh_box, x, y) && !loading) {
        loading = true;
        failed = false;
        atomic_store(&pending_fetch, true);
    } else if (mu_has_point(&previous_box, x, y) && selected > 0) {
        --selected;
    } else if (mu_has_point(&next_box, x, y) && selected + 1 < count) {
        ++selected;
    } else {
        portEXIT_CRITICAL(&lock);
        return false;
    }
    portEXIT_CRITICAL(&lock);
    panel_ui_show(draw);
    return false;
}

void p4_rss_refresh_ui(void)
{
    if ((atomic_load(&page) & 1) && atomic_exchange(&dirty, false)) {
        panel_ui_show(draw);
    }
}

void p4_rss_service(void)
{
    const unsigned request = atomic_load(&page);
    if (!(request & 1) || !atomic_exchange(&pending_fetch, false)) {
        return;
    }
    const unsigned n = fetch(request);
    ESP_LOGI("zero_wire", "%s, articles=%u", n ? "Feed loaded" : "Feed unavailable", n);
    if (request != atomic_load(&page)) {
        return;
    }
    portENTER_CRITICAL(&lock);
    if (n) {
        memcpy(articles, fetched, n * sizeof(*articles));
        count = n;
        selected = 0;
    }
    failed = !n;
    loading = false;
    portEXIT_CRITICAL(&lock);
    atomic_store(&dirty, true);
}
