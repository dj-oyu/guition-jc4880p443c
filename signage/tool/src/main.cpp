// 道具の引数（JSON）を、実機と同じコードで変換して描く。wasm（WASI）にして、Node の draw.mjs から呼ぶ
//   render <字> <引数.json> <出す先.raw> <種類 draw|slides|doc> <幅> <高さ> <時刻ms,時刻ms,…> [画面に入れる形を出す先]
// 標準出力に JSON を 1 行。raw は、ページごと・時刻ごとの RGB565 が順に並ぶ
#include "document.h"
#include "renderer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static svg_anim_timeline_t tl;   // 今のページの動き
static Deck deck; static DocWork doc; static Drawing work; static svg_renderer_ctx_t rend;
static uint8_t ir[kIrMaxDeck + sizeof(svg_anim_timeline_t)], slot[2][IR_MAX_BUFFER_BYTES], pkt[IR_MAX_BUFFER_BYTES + 256], q[256];
static char text[kSvgMax]; static uint16_t fb[1280 * 800];
static uint8_t blurred[4 << 20];   // ぼかした絵の置き場所。画面の側と同じ大きさ
static bool sink(const uint8_t *p, size_t n, void *) { return svg_renderer_apply_packet(&rend, p, n); }
static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return nullptr;
    fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f);
    char *b = (char *)calloc(1, *n + 64);
    if (fread(b, 1, *n, f) != *n) *n = 0;
    return fclose(f), b;
}
static void quote(const char *s) { putchar('"'); for (; *s; s++) if (*s == '"' || *s == '\\') printf("\\%c", *s); else if (*s == '\n') printf("\\n"); else putchar(*s); putchar('"'); }
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
// 1 ページを、画面の側がそのまま読める形で書く。wasm32 と ESP32-P4 は、構造体の並びが同じ（大きさは pack.mjs が頭に書き、画面の側が確かめる）
static size_t keep(FILE *f, const DrawPage &g) {
    static const uint8_t zero[4] = {};
    const uint32_t n[4] = {(uint32_t)g.ir_len, (uint32_t)tl.node_count, (uint32_t)tl.track_count, (uint32_t)tl.motion_path_count};
    const size_t pad = -g.ir_len & 3, at = ftell(f);
    fwrite(n, 4, 4, f), fwrite(g.ir, 1, g.ir_len, f), fwrite(zero, 1, pad, f);
    fwrite(tl.nodes, sizeof *tl.nodes, n[1], f), fwrite(tl.tracks, sizeof *tl.tracks, n[2], f), fwrite(tl.motion_paths, sizeof *tl.motion_paths, n[3], f);
    return ftell(f) - at;
}
int main(int c, char **v) {
    if (c < 8) return 2;
    size_t nf, nj;
    char *fd = slurp(v[1], &nf), *js = slurp(v[2], &nj);
    svg_ttf_font_t font;
    if (!fd || !js || !svg_ttf_open(&font, (uint8_t *)fd, nf)) return puts("{\"ok\":false,\"why\":\"ファイルを読めない\"}"), 1;
    const int w = atoi(v[5]), h = atoi(v[6]);
    const js_val in = js_parse(js, nj);
    char why[256] = "";
    bool ok = js_type(in) == JS_OBJ;
    if (!ok) snprintf(why, sizeof why, "引数の JSON を読めない。");
    else if (!strcmp(v[4], "doc")) ok = doc_read(deck, doc, in, w, h, work, &font, ir, sizeof ir, text, why, sizeof why);
    else if (!strcmp(v[4], "slides")) ok = deck_read(deck, '1', in, work, &font, ir, sizeof ir, text, why, sizeof why);
    else if ((ok = drawing_read(work, in, &font, ir, IR_MAX_BUFFER_BYTES, text, why, sizeof why))) ok = drawing_page(work, sizeof ir, &deck.page[0]), deck.pages = 1;
    printf("{\"ok\":%s,\"why\":", ok ? "true" : "false"); quote(why);
    printf(",\"pages\":[");
    FILE *out = ok ? fopen(v[3], "wb") : nullptr, *blob = ok && c > 8 ? fopen(v[8], "wb") : nullptr;
    for (int p = 0; ok && p < deck.pages; p++) {
        DrawPage &g = deck.page[p];
        drawing_motion(g, tl);
        const unsigned dropped = deck.pages == 1 ? (unsigned)(work.motion.dropped_nodes + work.motion.dropped_tracks + work.motion.dropped_keys) : 0;
        svg_renderer_init(&rend, fb, w, h);
        svg_renderer_set_antialias(&rend, true);
        svg_renderer_set_dither(&rend, true);
        svg_renderer_set_filter_memory(&rend, blurred, sizeof blurred, nullptr);
        svg_renderer_attach_ir_buffers(&rend, slot[0], slot[1], IR_MAX_BUFFER_BYTES);
        size_t k = svg_interpreter_build_scene_packet(pkt, sizeof pkt, g.ir, g.ir_len);
        bool good = k && svg_renderer_apply_packet(&rend, pkt, k);
        k = svg_interpreter_build_frame_commit_packet(pkt, sizeof pkt);
        good = good && svg_renderer_apply_packet(&rend, pkt, k);
        double ms = 0; int shots = 0;
        for (const char *t = v[7]; good && *t; shots++) {
            char *e; const float at = strtof(t, &e);
            if (tl.track_count) svg_anim_step(&tl, at, shots == 0, true, q, sizeof q, sink, nullptr);
            const double a = now();
            svg_renderer_render_active(&rend, 0);
            ms += now() - a;
            if (out) fwrite(fb, 2, (size_t)w * h, out);
            t = *e ? e + 1 : e;
        }
        const size_t kept = blob ? keep(blob, g) : 0;   // 描いたあとの表には前に送った値が残るが、画面の側は初めに全部を送り直す
        printf("%s{\"kept\":%u,\"ir\":%u,\"nodes\":%u,\"tracks\":%u,\"dropped\":%u,\"ok\":%s,\"ms\":%.2f}", p ? "," : "", (unsigned)kept, (unsigned)g.ir_len, (unsigned)tl.node_count, (unsigned)tl.track_count,
               dropped, good ? "true" : "false", shots ? ms / shots : 0);
    }
    if (out) fclose(out);
    if (blob) fclose(blob);
    printf("],\"sizes\":[%u,%u,%u,%u]}\n", (unsigned)IR_PROTOCOL_VERSION, (unsigned)sizeof(svg_anim_node_t), (unsigned)sizeof(svg_anim_track_t), (unsigned)sizeof(svg_anim_motion_path_t));
    return 0;
}
