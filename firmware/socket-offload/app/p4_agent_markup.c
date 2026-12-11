#include "p4_agent_markup.h"

#include <ctype.h>
#include <string.h>

typedef enum { NORMAL, STRONG, EMPHASIS, CODE } style_t;
typedef struct { const char *start, *end; } text_t;
typedef struct {
    p4_agent_flow_t *flow;
    mu_font_t font;
    mu_color_t ink;
    int left, x, step;
} paragraph_t;

static const char *line_end(const char *s)
{
    const char *end = strchr(s, '\n');
    return end ? end : s + strlen(s);
}

static const char *next_line(const char *end)
{
    return *end ? end + 1 : end;
}

static size_t glyph_bytes(const char *s, const char *end)
{
    if (s >= end) return 0;
    size_t bytes = 1;
    while (s + bytes < end && bytes < 4 && ((unsigned char)s[bytes] & 0xc0) == 0x80) ++bytes;
    return bytes;
}

static int draw_span(const mu_dc_t *dc, int x, int y, mu_font_t font, mu_color_t color,
                     const char *s, size_t size, style_t style)
{
    int width = 0;
    char piece[192];
    while (size) {
        size_t bytes = size < sizeof(piece) ? size : sizeof(piece) - 1;
        while (bytes < size && ((unsigned char)s[bytes] & 0xc0) == 0x80) --bytes;
        if (!bytes) bytes = glyph_bytes(s, s + size);
        memcpy(piece, s, bytes);
        piece[bytes] = 0;
        const int w = mu_text_width(font, piece);
        if (dc && y <= dc->clip.y2 && y + mu_font_line_h(font) > dc->clip.y1) {
            if (style == EMPHASIS) {
                const int step = (mu_font_line_h(font) + 2) / 3;
                for (int row = 0; row < 3; ++row) {
                    const mu_area_t band = mu_rect(dc->clip.x1, y + row * step, mu_w(&dc->clip), step);
                    mu_dc_t skewed = *dc;
                    if (mu_intersect(&skewed.clip, &band, &dc->clip)) {
                        mu_draw_text(&skewed, x + width + 2 - row, y, font, color, piece);
                    }
                }
            } else {
                mu_draw_text(dc, x + width, y, font, color, piece);
                if (style == STRONG) mu_draw_text(dc, x + width + 1, y, font, color, piece);
            }
        }
        width += w;
        s += bytes;
        size -= bytes;
    }
    return width;
}

static void wrap_line(paragraph_t *p)
{
    p->flow->y += p->step;
    p->x = p->left;
}

static bool breaking_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static bool closing_punctuation(const char *s, const char *end)
{
    static const char close[] = "、。！？）」』】〉》";
    if (end - s < 3) return false;
    for (size_t i = 0; i < sizeof(close) - 1; i += 3) {
        if (!memcmp(s, close + i, 3)) return true;
    }
    return false;
}

static int mono_cells(mu_font_t font, const char *s, size_t bytes, int col)
{
    if (*s == '\t') return 4 - col % 4;
    if (bytes == 1) return 1;
    uint32_t code = (unsigned char)s[0] & (0x7f >> bytes);
    for (size_t i = 1; i < bytes; ++i) code = (code << 6) | ((unsigned char)s[i] & 0x3f);
    return mu_font_has(font, code) ? 1 : 2;
}

static void inline_code(paragraph_t *p, const char *s, size_t bytes)
{
    const int right = p->flow->x + p->flow->width;
    const mu_font_t mono = p->flow->mono;
    const int cell = mu_text_width(mono, "0");
    if (cell <= 0) return;
    if (p->x > p->left && p4_agent_mono_width(mono, s, bytes) > right - p->x) wrap_line(p);
    while (bytes) {
        size_t fit = 0;
        int col = 0;
        while (fit < bytes) {
            const size_t n = glyph_bytes(s + fit, s + bytes);
            const int next = col + mono_cells(mono, s + fit, n, col);
            if (fit && next * cell > right - p->x) break;
            fit += n;
            col = next;
        }
        if (p->flow->dc && p->flow->y <= p->flow->dc->clip.y2 &&
            p->flow->y + mu_font_line_h(p->font) > p->flow->dc->clip.y1) {
            const mu_area_t bg = mu_rect(p->x, p->flow->y, col * cell, mu_font_line_h(p->font));
            mu_fill(p->flow->dc, &bg, MU_RGB(0xdce4f4));
            const int y = p->flow->y + mu_font_baseline(p->font) - mu_font_baseline(mono);
            p4_agent_mono(p->flow->dc, mono, p->font, p->x, y, MU_RGB(0x193b62), s, fit);
        }
        p->x += col * cell;
        s += fit;
        bytes -= fit;
        if (bytes) wrap_line(p);
    }
}

static void token(paragraph_t *p, const char *s, size_t bytes, style_t style)
{
    const int right = p->flow->x + p->flow->width;
    const mu_color_t color = style == EMPHASIS || style == CODE ? MU_RGB(0x314e99) : p->ink;
    const int width = draw_span(NULL, 0, 0, p->font, color, s, bytes, NORMAL);
    if (p->x > p->left && width > right - p->x) wrap_line(p);
    if (breaking_space(*s) && p->x == p->left && style != CODE) return;
    while (bytes) {
        size_t fit = mu_text_fit(p->font, s, bytes, right - p->x);
        if (!fit) fit = glyph_bytes(s, s + bytes);
        p->x += draw_span(p->flow->dc, p->x, p->flow->y, p->font, color, s, fit, style);
        s += fit;
        bytes -= fit;
        if (bytes) wrap_line(p);
    }
}

static void words(paragraph_t *p, const char *s, const char *end, style_t style)
{
    if (style == CODE && s < end) {
        inline_code(p, s, end - s);
        return;
    }
    while (s < end) {
        const char *last = s + glyph_bytes(s, end);
        if (breaking_space(*s)) {
            while (last < end && breaking_space(*last)) ++last;
        } else if ((unsigned char)*s < 0x80) {
            while (last < end && (unsigned char)*last < 0x80 && !breaking_space(*last)) ++last;
        } else {
            while (closing_punctuation(last, end)) last += 3;
        }
        token(p, s, last - s, style);
        s = last;
    }
}

static void inline_text(paragraph_t *p, const char *s, const char *end)
{
    const char *plain = s;
    while (s < end) {
        if (*s != '`' && *s != '*') {
            ++s;
            continue;
        }
        const int marks = *s == '*' && s + 1 < end && s[1] == '*' ? 2 : 1;
        const char *close = s + marks;
        while (end - close >= marks && memcmp(close, s, marks)) ++close;
        if (end - close < marks || close == s + marks) {
            s += marks;
            continue;
        }
        words(p, plain, s, NORMAL);
        words(p, s + marks, close, *s == '`' ? CODE : marks == 2 ? STRONG : EMPHASIS);
        plain = s = close + marks;
    }
    words(p, plain, end, NORMAL);
}

static void paragraph(p4_agent_flow_t *flow, const char *text, const char *end,
                      mu_font_t font, mu_color_t ink, int indent, bool markup)
{
    const int x = flow->x + indent;
    paragraph_t p = { flow, font, ink, x, x, mu_font_line_h(font) + 3 };
    if (markup) inline_text(&p, text, end);
    else words(&p, text, end, NORMAL);
    wrap_line(&p);
}

void p4_agent_plain(p4_agent_flow_t *flow, const char *text, mu_font_t font, mu_color_t ink, int indent)
{
    const char *end;
    do {
        end = line_end(text);
        paragraph(flow, text, end, font, ink, indent, false);
        text = next_line(end);
    } while (*end);
}

int p4_agent_mono_width(mu_font_t font, const char *text, size_t bytes)
{
    int columns = 0;
    const char *end = text + bytes;
    while (text < end) {
        const size_t n = glyph_bytes(text, end);
        if (*text != '\r') columns += mono_cells(font, text, n, columns);
        text += n;
    }
    return columns * mu_text_width(font, "0");
}

void p4_agent_mono(const mu_dc_t *dc, mu_font_t font, mu_font_t fallback, int x, int y,
                   mu_color_t ink, const char *text, size_t bytes)
{
    if (!dc || y > dc->clip.y2 || y + mu_font_line_h(font) <= dc->clip.y1) return;
    const int cell = mu_text_width(font, "0");
    const char *end = text + bytes;
    int col = 0;
    while (text < end && x + col * cell <= dc->clip.x2) {
        const size_t n = glyph_bytes(text, end);
        const int at = x + col * cell;
        if (*text != '\r') {
            const int cells = mono_cells(font, text, n, col);
            if (*text != '\t' && at + cell * 2 > dc->clip.x1) {
                char glyph[5] = {0};
                memcpy(glyph, text, n);
                const mu_font_t face = cells == 1 ? font : fallback;
                const int top = y + mu_font_baseline(font) - mu_font_baseline(face);
                mu_draw_text(dc, at, top, face, ink, glyph);
            }
            col += cells;
        }
        text += n;
    }
}

static int fence_size(const char *s, const char *end)
{
    if (s == end || (*s != '`' && *s != '~')) return 0;
    const char *at = s;
    while (at < end && *at == *s) ++at;
    return at - s >= 3 ? (int)(at - s) : 0;
}

static bool clipped_block(p4_agent_flow_t *flow, int height, int content, unsigned start,
                          mu_dc_t *dc, int *offset)
{
    if (!flow->dc || flow->y > flow->dc->clip.y2 || flow->y + height <= flow->dc->clip.y1) return false;
    // Long histories can begin well above the visible viewport.
    const int top = flow->y < flow->dc->clip.y1 ? flow->dc->clip.y1 : flow->y;
    const int bottom = flow->y + height > flow->dc->clip.y2 + 1 ? flow->dc->clip.y2 + 1 : flow->y + height;
    const mu_area_t box = mu_rect(flow->x, top, flow->width, bottom - top);
    const int overflow = content > flow->width ? content - flow->width : 0;
    *dc = *flow->dc;
    *offset = overflow && flow->wide ? flow->wide(flow->context, flow->turn_id + start, &box, overflow) : 0;
    if (!mu_intersect(&dc->clip, &box, &flow->dc->clip)) return false;
    mu_rrect(dc, &box, 5, 0xdce4f4, 0xdce4f4);
    return true;
}

static void more_edge(const mu_dc_t *dc, int right)
{
    const mu_area_t edge = mu_rect(right - 10, dc->clip.y1, 10, mu_h(&dc->clip));
    mu_fill_hgrad(dc, &edge, 0xdce4f4, 0xa2afc9);
}

static void code_block(p4_agent_flow_t *flow, const char *text, const char *end, unsigned id)
{
    int lines = 0, widest = 0;
    const int step = mu_font_line_h(flow->small) + 3;
    for (const char *s = text; s < end;) {
        const char *last = line_end(s);
        const int width = p4_agent_mono_width(flow->mono_small, s, last - s);
        if (width > widest) widest = width;
        ++lines;
        s = next_line(last);
    }
    const int height = (lines ? lines : 1) * step + 9;
    mu_dc_t dc;
    int offset;
    if (clipped_block(flow, height, widest + 18, id, &dc, &offset)) {
        int y = flow->y + 4;
        for (const char *s = text; s < end && y <= dc.clip.y2;) {
            const char *last = line_end(s);
            p4_agent_mono(&dc, flow->mono_small, flow->small, flow->x + 9 - offset,
                          y, MU_RGB(0x193b62), s, last - s);
            y += step;
            s = next_line(last);
        }
        if (offset + flow->width < widest + 18) more_edge(&dc, flow->x + flow->width);
    }
    flow->y += height + 4;
}

enum { TABLE_COLS = 12 };
static int cells(const char *s, const char *end, text_t *row)
{
    while (s < end && breaking_space(*s)) ++s;
    while (end > s && breaking_space(end[-1])) --end;
    if (s == end || !memchr(s, '|', end - s)) return 0;
    if (*s == '|') ++s;
    if (end > s && end[-1] == '|') --end;
    int count = 0;
    while (s <= end && count < TABLE_COLS) {
        const char *separator = memchr(s, '|', end - s);
        const char *last = separator ? separator : end;
        while (s < last && breaking_space(*s)) ++s;
        while (last > s && breaking_space(last[-1])) --last;
        row[count++] = (text_t){s, last};
        if (!separator) return count;
        s = separator + 1;
    }
    return 0;
}

static bool rules(const text_t *row, int count)
{
    for (int i = 0; i < count; ++i) {
        const char *s = row[i].start, *end = row[i].end;
        if (s < end && *s == ':') ++s;
        if (s < end && end[-1] == ':') --end;
        if (end - s < 3) return false;
        while (s < end) if (*s++ != '-') return false;
    }
    return true;
}

static const char *table(p4_agent_flow_t *flow, const char *text, const char *end, unsigned id)
{
    text_t header[TABLE_COLS], row[TABLE_COLS];
    const int cols = cells(text, end, header);
    if (cols < 2 || !*end) return text;
    const char *rule = end + 1, *rule_end = line_end(rule);
    if (cells(rule, rule_end, row) != cols || !rules(row, cols)) return text;
    int w[TABLE_COLS], lines = 1, content = 0;
    for (int i = 0; i < cols; ++i) {
        w[i] = 20 + draw_span(NULL, 0, 0, flow->small, 0, header[i].start, header[i].end - header[i].start, NORMAL);
    }
    const char *body = next_line(rule_end), *s = body;
    while (*s && cells(s, line_end(s), row) == cols) {
        for (int i = 0; i < cols; ++i) {
            const int width = 20 + draw_span(NULL, 0, 0, flow->small, 0, row[i].start, row[i].end - row[i].start, NORMAL);
            if (width > w[i]) w[i] = width;
        }
        ++lines;
        s = next_line(line_end(s));
    }
    for (int i = 0; i < cols; ++i) content += w[i];
    const int step = mu_font_line_h(flow->small) + 8, height = lines * step;
    mu_dc_t dc;
    int offset;
    if (clipped_block(flow, height, content, id, &dc, &offset)) {
        memcpy(row, header, cols * sizeof(*header));
        const char *at = body;
        for (int r = 0, y = flow->y; r < lines && y <= dc.clip.y2; ++r, y += step) {
            if (r) {
                const char *last = line_end(at);
                cells(at, last, row);
                at = next_line(last);
            }
            for (int i = 0, x = flow->x - offset; i < cols && x <= dc.clip.x2; x += w[i++]) {
                if (x + w[i] <= dc.clip.x1 || y + step <= dc.clip.y1) continue;
                const int left = x < dc.clip.x1 ? dc.clip.x1 : x;
                const int right = x + w[i] > dc.clip.x2 + 1 ? dc.clip.x2 + 1 : x + w[i];
                const mu_area_t rect = mu_rect(left, y, right - left, step);
                mu_fill(&dc, &rect, r ? MU_RGB(0xf7f8fd) : MU_RGB(0xe4e9f6));
                mu_border(&dc, &rect, 1, MU_RGB(0xc2cbe1), MU_SIDE_BOTTOM | MU_SIDE_RIGHT);
                draw_span(&dc, x + 10, y + 4, flow->small, MU_RGB(0x22223a),
                          row[i].start, row[i].end - row[i].start, r ? NORMAL : STRONG);
            }
        }
        if (offset + flow->width < content) more_edge(&dc, flow->x + flow->width);
    }
    flow->y += height + 5;
    return s;
}

void p4_agent_markdown(p4_agent_flow_t *flow, const char *text)
{
    const mu_color_t ink = MU_RGB(0x22223a), blue = MU_RGB(0x314e99);
    for (const char *s = text; *s;) {
        const char *end = line_end(s);
        int indent = 0;
        const char *body = s;
        while (body < end && (*body == ' ' || *body == '\t')) {
            indent += *body == ' ' ? 1 : 4;
            ++body;
        }
        const int fence = fence_size(body, end);
        if (fence) {
            const char *start = next_line(end), *close = start;
            while (*close) {
                const char *last = line_end(close), *mark = close;
                while (mark < last && *mark == ' ') ++mark;
                if (fence_size(mark, last) >= fence && *mark == *body) break;
                close = next_line(last);
            }
            code_block(flow, start, close, (unsigned)(s - text));
            s = next_line(line_end(close));
            continue;
        }
        const char *after_table = table(flow, s, end, (unsigned)(s - text));
        if (after_table != s) {
            s = after_table;
            continue;
        }
        const char *head = body;
        while (head < end && *head == '#') ++head;
        const bool heading = head > body && head - body <= 6 && head < end && *head == ' ';
        const bool quote = body < end && *body == '>';
        const char *marker = body;
        while (marker < end && isdigit((unsigned char)*marker)) ++marker;
        const bool numbered = marker > body && marker + 1 < end && (*marker == '.' || *marker == ')') && marker[1] == ' ';
        const bool bullet = body + 1 < end && strchr("-*+", *body) && body[1] == ' ';
        const int inset = indent < 8 ? (indent / 2) * 16 : 64;
        int content_indent = 0;
        if (numbered || bullet) {
            if (numbered) draw_span(flow->dc, flow->x + inset, flow->y, flow->body, blue,
                                    body, marker - body + 1, NORMAL);
            else if (flow->dc) mu_draw_text(flow->dc, flow->x + inset, flow->y, flow->body, blue, "•");
            body = numbered ? marker + 2 : body + 2;
            content_indent = inset + (numbered ? 42 : 26);
        } else if (heading) {
            body = head + 1;
        } else if (quote) {
            ++body;
            content_indent = 16;
        }
        const int top = flow->y;
        paragraph(flow, body, end, heading ? flow->heading : flow->body, heading || quote ? blue : ink,
                  content_indent, true);
        if (quote && flow->dc && top <= flow->dc->clip.y2 && flow->y > flow->dc->clip.y1) {
            mu_vline(flow->dc, flow->x + 3, top + 2, flow->y - 3, blue);
        }
        s = next_line(end);
    }
}
