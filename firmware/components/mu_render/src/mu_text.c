// mu font registry, glyph cache, and single-line rendering.

#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "mu_debug.h"
#include "mu_ttf.h"

static const char *TAG = "mu_text";

#define CACHE_BUDGET (64 * 1024)
#define BUCKET_BITS 6
#define BUCKETS (1u << BUCKET_BITS)

struct mu_glyph {
    mu_glyph_t *next;
    uint32_t key;  // font << 24 | codepoint
    uint8_t w, h, adv;
    int8_t ox, top;
    uint8_t a8[];
};

#define MAX_FACES 4  // different TrueType files

typedef struct {
    const mu_ttf_t *ttf;
    uint8_t px;
    int line_h, base;  // line height; baseline from the line top
} font_t;

static font_t s_fonts[MU_MAX_FONTS];
static int s_nfonts;
static mu_ttf_t s_faces[MAX_FACES];
static int s_nfaces;
static const mu_icon_t *s_icons;
static mu_glyph_t **s_buckets;
static uint32_t s_glyphs, s_bytes, s_misses;

/* ---------- fonts ---------- */

static void cache_clear(void);

static void *glyph_alloc(size_t size)
{
    void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}


esp_err_t mu_font_add(const uint8_t *ttf, size_t size, int px, mu_font_t *out)
{
    if (s_nfonts == MU_MAX_FONTS || px < 4 || px > 120) return ESP_ERR_INVALID_ARG;
    if (!s_buckets) {
        s_buckets = glyph_alloc(BUCKETS * sizeof(*s_buckets));
        if (!s_buckets) return ESP_ERR_NO_MEM;
        memset(s_buckets, 0, BUCKETS * sizeof(*s_buckets));
    }
    const mu_ttf_t *face = NULL;
    for (int i = 0; i < s_nfaces; i++) {
        if (s_faces[i].data == ttf) face = &s_faces[i];
    }
    if (!face) {
        if (s_nfaces == MAX_FACES) return ESP_ERR_NO_MEM;
        if (!mu_ttf_open(&s_faces[s_nfaces], ttf, size)) {
            ESP_LOGE(TAG, "not a TrueType font I can read");
            return ESP_ERR_INVALID_ARG;
        }
        face = &s_faces[s_nfaces++];
    }
    font_t *f = &s_fonts[s_nfonts];
    f->ttf = face;
    f->px = px;
    mu_ttf_line_metrics(face, px, &f->line_h, &f->base);
    *out = (mu_font_t)s_nfonts++;
    return ESP_OK;
}

void mu_font_set_icons(const mu_icon_t *icons)
{
    s_icons = icons;
    cache_clear();
}

int mu_font_line_h(mu_font_t f)
{
    return s_fonts[f].line_h;
}

int mu_font_baseline(mu_font_t f)
{
    return s_fonts[f].base;
}

bool mu_font_has(mu_font_t f, uint32_t codepoint)
{
    return f < s_nfonts && mu_ttf_has(s_fonts[f].ttf, codepoint);
}

/* ---------- glyph cache ---------- */

static void cache_clear(void)
{
    for (unsigned i = 0; s_buckets && i < BUCKETS; i++) {
        mu_glyph_t *g = s_buckets[i];
        while (g) {
            mu_glyph_t *n = g->next;
            heap_caps_free(g);
            g = n;
        }
        s_buckets[i] = NULL;
    }
    s_glyphs = s_bytes = 0;
}

static mu_glyph_t *make_glyph(uint32_t key, int w, int h)
{
    mu_glyph_t *g = glyph_alloc(sizeof(*g) + (size_t)w * h);
    if (!g) return NULL;
    memset(g, 0, sizeof(*g));
    g->key = key;
    g->w = w;
    g->h = h;
    return g;
}

static const mu_icon_t *find_icon(uint32_t cp, int px)
{
    const mu_icon_t *best = NULL;
    for (const mu_icon_t *i = s_icons; i && i->cp; i++) {
        if (i->cp != cp) continue;
        if (!best || abs(i->size - px) < abs(best->size - px)) best = i;
    }
    return best;
}

static mu_glyph_t *render_glyph(mu_font_t fi, uint32_t cp, uint32_t key)
{
    s_misses++;
    font_t *f = &s_fonts[fi];
    mu_glyph_t *g = NULL;
    const mu_icon_t *icon = s_icons ? find_icon(cp, f->px) : NULL;
    if (icon) {
        g = make_glyph(key, icon->w, icon->h);
        if (!g) return NULL;
        memcpy(g->a8, icon->a8, (size_t)icon->w * icon->h);
        g->adv = icon->adv;
        g->ox = icon->ox;
        g->top = icon->top;
        return g;
    }
    mu_ttf_glyph_t tg;
    const mu_ttf_t *tf = f->ttf;
    if (!mu_ttf_find(tf, cp, f->px, &tg) || tg.w > 255 || tg.h > 255) return make_glyph(key, 0, 0);
    g = make_glyph(key, tg.w, tg.h);
    if (!g) return NULL;
    if (!mu_ttf_render(tf, &tg, g->a8, tg.w)) g->w = g->h = 0;
    g->adv = (uint8_t)tg.adv;
    g->ox = (int8_t)tg.left;
    g->top = (int8_t)tg.top;
    return g;
}

static MU_HOT mu_glyph_t *glyph(mu_font_t f, uint32_t cp)
{
    uint32_t key = ((uint32_t)f << 24) | (cp & 0xFFFFFF);
    uint32_t b = (key * 2654435761u) >> (32 - BUCKET_BITS);
    for (mu_glyph_t *g = s_buckets[b]; g; g = g->next) {
        if (g->key == key) return g;
    }
    if (s_bytes > CACHE_BUDGET) cache_clear();
    mu_glyph_t *g = render_glyph(f, cp, key);
    if (!g) return NULL;
    g->next = s_buckets[b];
    s_buckets[b] = g;
    s_glyphs++;
    s_bytes += sizeof(*g) + g->w * g->h;
    return g;
}

void mu_font_stats(uint32_t *glyphs, uint32_t *bytes, uint32_t *misses)
{
    *glyphs = s_glyphs;
    *bytes = s_bytes;
    *misses = s_misses;
}

/* ---------- UTF-8 and line breaking ---------- */

static MU_HOT uint32_t utf8_next(const char **p)
{
    const uint8_t *s = (const uint8_t *)*p;
    uint32_t c = s[0];
    int n = 1;
    if (c >= 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        c = ((c & 7) << 18) | ((s[1] & 63) << 12) | ((s[2] & 63) << 6) | (s[3] & 63);
        n = 4;
    } else if (c >= 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        c = ((c & 15) << 12) | ((s[1] & 63) << 6) | (s[2] & 63);
        n = 3;
    } else if (c >= 0xC0 && (s[1] & 0xC0) == 0x80) {
        c = ((c & 31) << 6) | (s[1] & 63);
        n = 2;
    } else if (c >= 0x80) {
        c = 0xFFFD;
    }
    *p += n;
    return c;
}

static int text_width_n(mu_font_t f, const char *s, const char *end)
{
    int w = 0;
    while (s < end && *s) {
        const mu_glyph_t *g = glyph(f, utf8_next(&s));
        if (!g) return 0;
        w += g->adv;
    }
    return w;
}

int mu_text_width(mu_font_t f, const char *s)
{
    return text_width_n(f, s, s + strlen(s));
}

size_t mu_text_fit(mu_font_t f, const char *s, size_t bytes, int width)
{
    const char *p = s, *end = s + bytes;
    while (p < end && *p) {
        const char *next = p;
        const mu_glyph_t *g = glyph(f, utf8_next(&next));
        if (next > end || !g || g->adv > width) {
            break;
        }
        width -= g->adv;
        p = next;
    }
    return p - s;
}

MU_HOT void mu_draw_text(const mu_dc_t *dc, int x, int y, mu_font_t f, mu_color_t c, const char *s)
{
    int base = y + s_fonts[f].base;
    if (y > dc->clip.y2 || y + s_fonts[f].line_h + 8 < dc->clip.y1) return;
    while (*s) {
        const mu_glyph_t *g = glyph(f, utf8_next(&s));
        if (!g || x > dc->clip.x2) return;
        if (g->w) mu_mask(dc, x + g->ox, base - g->top, g->w, g->h, g->w, g->a8, c);
        x += g->adv;
    }
}
