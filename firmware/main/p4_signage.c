#include "p4_signage.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "ir_framing.h"
#include "p4_panel.h"
#include "p4_profile.h"
#include "p4_svg_draw.h"
#include "svg_anim.h"

/* The file: head_t, page_t for each page, then for each page part_t, the scene
 * (padded to 4 bytes), and the nodes, tracks and motion paths of its animation
 * as the library's structs. */
typedef struct {
    char magic[4];
    uint32_t pages, size, protocol, node_size, track_size, path_size;
} head_t;
typedef struct {
    uint32_t offset, size, show_ms, piece;
} page_t;
typedef struct {
    uint32_t scene, nodes, tracks, paths;
} part_t;

typedef struct {
    svg_renderer_ctx_t renderer;
    uint8_t slots[2][IR_MAX_BUFFER_BYTES];
    uint8_t packet[IR_MAX_BUFFER_BYTES + sizeof(ir_packet_header_t)];
    svg_anim_timeline_t timeline;
} signage_t;

static const char *const tag = "signage";
static const head_t *head; /* mapped flash */
static signage_t *signage;
static uint32_t page;
static int64_t page_at; /* 0: not drawn yet */

#ifdef GUITION_SIGNAGE_BENCH
#include "esp_cpu.h"
#include "esp_rom_crc.h"

/* The vector code against the C code of the library, and what each costs. */
static void check_mix(void)
{
    enum { BLOCKS = 64, PIXELS = BLOCKS * 8 };
    static uint16_t __attribute__((aligned(16))) a[PIXELS], b[PIXELS], from[PIXELS];
    static svg_mix_t colors[BLOCKS + 1];
    static const uint16_t *ends[BLOCKS + 1];
    uint32_t seed = 1, bad[3] = {0}, cycles[3][2] = {0};
    enum { ROUNDS = 400 };
    for (int round = 0; round < ROUNDS; ++round) {
        for (int i = 0; i < PIXELS; ++i) {
            seed = seed * 1103515245u + 12345u;
            from[i] = seed >> 16;
        }
        for (int i = 0; i <= BLOCKS; ++i) {
            seed = seed * 1103515245u + 12345u;
            const uint32_t w = (seed >> 24) & 1 ? (seed >> 8) % 129 : ((seed >> 25) & 1 ? 128 : 0);
            colors[i][0] = 128 - w;
            colors[i][1] = ((seed >> 3) % 32) * w * 16;
            colors[i][2] = ((seed >> 11) % 64) * w / 4;
            colors[i][3] = ((seed >> 17) % 32) * w;
            ends[i] = colors[i];
        }
        svg_mix_flat_t flat;
        svg_pie_mix_flat_set(&flat, colors[0], round, round & 1);
        for (int kind = 0; kind < 3; ++kind) {
            memcpy(a, from, sizeof(a));
            memcpy(b, from, sizeof(b));
            uint32_t t = esp_cpu_get_cycle_count();
            kind == 2 ? svg_pie_mix_flat(a, 0, PIXELS, &flat) : svg_pie_mix_line(a, BLOCKS, ends, round, kind);
            cycles[kind][0] += esp_cpu_get_cycle_count() - t;
            t = esp_cpu_get_cycle_count();
            kind == 2 ? svg_pie_mix_flat_c(b, BLOCKS, &flat) : svg_pie_mix_line_c(b, BLOCKS, ends, round, kind);
            cycles[kind][1] += esp_cpu_get_cycle_count() - t;
            for (int i = 0; i < PIXELS; ++i) {
                if (a[i] != b[i] && !bad[kind]++) {
                    ESP_LOGE(tag, "MIX kind %d round %d at %d: %04x, C %04x", kind, round, i, a[i], b[i]);
                }
            }
        }
    }
    for (int kind = 0; kind < 3; ++kind) {
        ESP_LOGW(tag, "MIX kind %d: %u wrong, %u.%02u cycles per pixel, C %u", kind, (unsigned)bad[kind],
                 (unsigned)(cycles[kind][0] / (ROUNDS * PIXELS)),
                 (unsigned)(cycles[kind][0] / (ROUNDS * PIXELS / 100) % 100),
                 (unsigned)(cycles[kind][1] / (ROUNDS * PIXELS)));
    }
}
#endif

#ifdef GUITION_SIGNAGE_BENCH
/* What one instruction costs when the next one waits for its result: the gradients are set up in floating point. */
#define COST(name, body) do { \
        float x = 1.37f; const float k = 1.0001f, c = 0.001f; int32_t i = 1234567, n = 4096; \
        const uint32_t t = esp_cpu_get_cycle_count(); \
        __asm__ volatile("1:\n" body "\naddi %[n], %[n], -1\nbnez %[n], 1b" \
                         : [x] "+f"(x), [i] "+r"(i), [n] "+r"(n) : [k] "f"(k), [c] "f"(c)); \
        const uint32_t spent = esp_cpu_get_cycle_count() - t; \
        ESP_LOGW(tag, "COST %s: %u.%02u cycles", name, (unsigned)(spent / 4096), (unsigned)(spent / 41 % 100)); \
    } while (0)

/* The luminance of every colour, at each place in a block of 8, against the plain formula. */
static void check_lum(void)
{
    enum { PIXELS = 512 };
    static uint16_t __attribute__((aligned(16))) from[PIXELS];
    static uint8_t __attribute__((aligned(16))) to[PIXELS];
    uint32_t bad = 0, cycles = 0, done = 0;
    for (uint32_t first = 0; first < 65536; first += PIXELS - 3) {
        for (uint32_t i = 0; i < PIXELS; ++i) {
            from[i] = (uint16_t)(first + i);
        }
        memset(to, 0x5A, sizeof(to));
        const uint32_t t = esp_cpu_get_cycle_count();
        done += svg_pie_lum(to, from, PIXELS);
        cycles += esp_cpu_get_cycle_count() - t;
        for (uint32_t i = 0; i < PIXELS; ++i) {
            const uint32_t p = from[i], r = p >> 11, g = (p >> 5) & 63, b = p & 31;
            const uint32_t want = (54 * ((r << 3) | (r >> 2)) + 183 * ((g << 2) | (g >> 4)) + 19 * ((b << 3) | (b >> 2)) + 128) >> 8;
            if (to[i] != want && !bad++) {
                ESP_LOGE(tag, "LUM of %04x: %u, should be %u", (unsigned)p, to[i], (unsigned)want);
            }
        }
    }
    ESP_LOGW(tag, "LUM: %u wrong of %u, %u.%02u cycles per pixel", (unsigned)bad, (unsigned)done,
             (unsigned)(cycles / (done ? done : 1)), (unsigned)(cycles * 100 / (done ? done : 1) % 100));
}

static void check_cost(void)
{
    COST("empty loop", "nop");
    COST("add", "add %[i], %[i], %[i]");
    COST("mul", "mul %[i], %[i], %[i]");
    COST("div", "ori %[i], %[i], 1024\ndiv %[i], %[i], %[n]");
    COST("fadd", "fadd.s %[x], %[x], %[c]");
    COST("fmul", "fmul.s %[x], %[x], %[k]");
    COST("fmadd", "fmadd.s %[x], %[x], %[k], %[c]");
    COST("2 fmadd", "fmadd.s %[x], %[x], %[k], %[c]\nfmadd.s %[x], %[x], %[k], %[c]");
    COST("fsqrt", "fsqrt.s %[x], %[x]");
    COST("fsqrt of a value that is not 1, then fmul", "fsqrt.s %[x], %[x]\nfmul.s %[x], %[x], %[k]");
    COST("fdiv", "fdiv.s %[x], %[x], %[k]");
    COST("fcvt both ways", "fcvt.w.s %[i], %[x], rtz\nfcvt.s.w %[x], %[i]");
    COST("fle", "fle.s %[i], %[x], %[k]\nadd %[i], %[i], %[i]");
    COST("flw", "fsw %[x], -4(sp)\nflw %[x], -4(sp)");
}

#include "renderer_fx.h"

/* One color blended with a coverage per pixel, against the exact formula. */
static void check_cover(void)
{
    enum { PIXELS = 512, ROUNDS = 400 };
    static uint16_t __attribute__((aligned(16))) a[PIXELS + 16], from[PIXELS + 16];
    static uint8_t __attribute__((aligned(16))) cover[PIXELS + 16];
    uint32_t seed = 3, bad = 0, cycles[2] = {0}, count = 0;
    for (int round = 0; round < ROUNDS; ++round) {
        for (int i = 0; i < PIXELS + 16; ++i) {
            seed = seed * 1103515245u + 12345u;
            from[i] = round == 0 ? 0xFFFF : seed >> 16;
            seed = seed * 1103515245u + 12345u;
            cover[i] = (seed >> 28) == 0 ? 0 : (seed >> 28) == 1 ? 255 : seed >> 16;
        }
        seed = seed * 1103515245u + 12345u;
        const uint32_t rgb = round == 1 ? 0xFFFFFF00u : round == 2 ? 0 : seed & 0xFFFFFF00u;
        /* the vector code starts where both rows are on a boundary: with off 8 it does, with others it may not */
        const size_t off = round % 3 == 0 ? 0 : (seed & 15), shift = round % 5 == 4 ? 1 : 0;
        const size_t n = round % 7 == 6 ? 8 + (seed >> 4 & 31) : PIXELS - (seed >> 4 & 31); /* short runs too */
        const uint32_t scale = round % 2 ? 255 : round == 4 ? 0 : (seed >> 9) % 255; /* the coverage as it is, or scaled first */
        memcpy(a, from, sizeof(a));
        uint32_t t = esp_cpu_get_cycle_count();
        svg_pie_blend_cover_rgb565(a + off, cover + off + shift, n, rgb, scale, false);
        cycles[shift] += esp_cpu_get_cycle_count() - t;
        if (!shift) {
            count += n;
        }
        for (size_t i = 0; i < PIXELS + 16; ++i) {
            const bool in = i >= off && i < off + n;
            const uint8_t c = !in ? 0 : scale == 255 ? cover[i + shift] : (cover[i + shift] * scale + 127) / 255;
            const uint16_t want = c == 0 ? from[i] : svg_pie_blend_pixel_exact_math(from[i], rgb >> 24, rgb >> 16, rgb >> 8, c);
            if (a[i] != want && !bad++) {
                ESP_LOGE(tag, "COVER round %d at %u: %04x on %04x with %u, got %04x, C %04x", round, (unsigned)i,
                         (unsigned)(rgb >> 16), from[i], c, a[i], want);
            }
        }
    }
    ESP_LOGW(tag, "COVER: %u wrong, %.2f cycles per pixel", (unsigned)bad, (double)cycles[0] / count);
}

/* The same for what blur and group opacity use. */
static void check_fx(void)
{
    enum { ROOM = 8192, OUT = 1024, KINDS = 7, ROUNDS = 300 };
    static const char *const names[KINDS] = { "fir8", "fir8 any", "fir16", "fir16 any", "between", "mix", "fade" };
    static uint8_t __attribute__((aligned(16))) in[ROOM], a[OUT + 64], b[OUT + 64];
    uint32_t seed = 7, bad[KINDS] = {0}, cycles[KINDS][2] = {0}, count[KINDS] = {0};
    for (int round = 0; round < ROUNDS; ++round) {
        for (int i = 0; i < ROOM; ++i) {
            seed = seed * 1103515245u + 12345u;
            in[i] = round == 0 ? 255 : seed >> 16;
        }
        static uint16_t __attribute__((aligned(16))) planes[4][512];
        static const uint16_t full[4] = { 128, 63488, 2016, 3968 };
        for (int i = 0; i < 4 * 512; ++i) {
            planes[i / 512][i % 512] = ((uint16_t *)in)[i] % (full[i / 512] + 1u);
        }
        const uint32_t at = seed >> 8;
        svg_fx_kernel_t k;
        svg_fx_kernel(&k, .5f + (at % 97) / 10.f);
        for (int kind = 0; kind < KINDS; ++kind) {
            memcpy(a, in + 2048, sizeof(a));
            memcpy(b, in + 2048, sizeof(b));
            const size_t blocks = 1 + at % 8, off = (at >> 4) % 16;
            for (int c = 0; c < 2; ++c) {
                uint8_t *const o = c ? b : a;
                uint16_t *const o16 = (uint16_t *)o;
                const uint16_t *const i16 = (const uint16_t *)in;
                const bool even = round & 1, dither = round & 2;
                const uint32_t x0 = off, x1 = off + 1 + at % 200, w0 = (at >> 3) % 32769, t = esp_cpu_get_cycle_count();
                switch (kind) {
                case 0: (c ? svg_fx_fir_u8_c : svg_fx_fir_u8)(o, even ? 16 : 32, in, 16, blocks, &k); break;
                case 1: (c ? svg_fx_fir_u8_c : svg_fx_fir_u8)(o, even ? 16 : 32, in + off, even ? 1 : 4, blocks, &k); break;
                case 2: (c ? svg_fx_fir_u16_c : svg_fx_fir_u16)(o16, even ? 8 : 16, i16, 8, blocks, &k); break;
                case 3: (c ? svg_fx_fir_u16_c : svg_fx_fir_u16)(o16, even ? 8 : 16, i16 + off / 2, even ? 1 : 4, blocks, &k); break;
                case 4: (c ? svg_fx_between_c : svg_fx_between)(o16, planes[1], planes[1] + 256, blocks * 4, w0, 32768 - w0, 15 + at % 9); break;
                case 5: (c ? svg_fx_mix_c : svg_fx_mix)(o16, planes[0], 512, x0, x1, round, dither, false); break;
                default: (c ? svg_fx_lerp_c : svg_fx_lerp)(o16 + x0, i16 + x0, x1 - x0, at % 256, x0, round, dither, false); break;
                }
                cycles[kind][c] += esp_cpu_get_cycle_count() - t;
            }
            count[kind] += kind < 2 ? blocks * 16 * (2 * k.radius + 1) : kind < 4 ? blocks * 8 * (2 * k.radius + 1) :
                           kind == 4 ? blocks * 32 : 1 + at % 200;
            for (int i = 0; i < OUT; ++i) {
                if (a[i] != b[i] && !bad[kind]++) {
                    ESP_LOGE(tag, "FX %s round %d at %d: %02x, C %02x", names[kind], round, i, a[i], b[i]);
                }
            }
        }
    }
    for (int kind = 0; kind < KINDS; ++kind) {
        ESP_LOGW(tag, "FX %s: %u wrong, %.2f cycles each, C %.2f", names[kind], (unsigned)bad[kind],
                 (double)cycles[kind][0] / count[kind], (double)cycles[kind][1] / count[kind]);
    }
}
#endif

static const page_t *pages(void)
{
    return (const page_t *)(head + 1);
}

#ifdef GUITION_SIGNAGE_BENCH
/* The same moments of each page in every run, so runs can be compared. */
enum { BENCH_FIRST_MS = 1500, BENCH_STEP_MS = 120, BENCH_FRAMES = 25 };

/* Sums of the colors of each 40x40 tile, to compare with the same page drawn on a PC. */
static void print_tiles(const char *name, unsigned at, const uint16_t *pixels)
{
    enum { TILE = 40 };
    printf("%s %u %u", name, (unsigned)page, at);
    for (unsigned ty = 0; ty < P4_UI_HEIGHT; ty += TILE) {
        for (unsigned tx = 0; tx < P4_UI_WIDTH; tx += TILE) {
            unsigned sum = 0;
            for (unsigned y = ty; y < ty + TILE; ++y) {
                for (unsigned x = tx; x < tx + TILE; ++x) {
                    const unsigned c = pixels[y * P4_UI_WIDTH + x];
                    sum += (c >> 11) + (c >> 6 & 31) + (c & 31);
                }
            }
            printf(" %x", sum);
        }
    }
    printf("\n");
}
#endif

/* Mapping stops the cache for a moment, which a task whose stack is in PSRAM must not do: the main task calls this. */
void p4_signage_find(void)
{
    if (head) {
        return;
    }
    const esp_partition_t *const partition =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage");
    esp_partition_mmap_handle_t handle;
    const void *data;
    if (!partition ||
        esp_partition_mmap(partition, 0, partition->size, ESP_PARTITION_MMAP_DATA, &data, &handle) != ESP_OK) {
        return;
    }
    const head_t *const found = data;
    bool good = !memcmp(found->magic, "SVGS", 4) && found->protocol == IR_PROTOCOL_VERSION &&
                found->node_size == sizeof(svg_anim_node_t) && found->track_size == sizeof(svg_anim_track_t) &&
                found->path_size == sizeof(svg_anim_motion_path_t) && found->size <= partition->size &&
                found->pages && found->pages <= (found->size - sizeof(*found)) / sizeof(page_t);
    const page_t *const table = (const page_t *)(found + 1);
    for (uint32_t i = 0; good && i < found->pages; ++i) {
        good = table[i].offset <= found->size && table[i].size <= found->size - table[i].offset &&
               table[i].size >= sizeof(part_t);
    }
    if (!good) {
        esp_partition_munmap(handle);
        ESP_LOGW(tag, "No pictures for this firmware");
        return;
    }
    head = found;
    ESP_LOGI(tag, "%" PRIu32 " pages, %" PRIu32 " bytes", head->pages, head->size);
}

static bool apply(const uint8_t *packet, size_t size, void *context)
{
    (void)context;
    return svg_renderer_apply_packet(&signage->renderer, packet, size);
}

static bool load(const page_t *entry)
{
    const uint8_t *data = (const uint8_t *)head + entry->offset;
    part_t part;
    memcpy(&part, data, sizeof(part));
    const size_t scene = (part.scene + 3) & ~3u, nodes = part.nodes * sizeof(svg_anim_node_t),
                 tracks = part.tracks * sizeof(svg_anim_track_t), paths = part.paths * sizeof(svg_anim_motion_path_t);
    if (part.scene > IR_MAX_BUFFER_BYTES || part.nodes > SVG_ANIM_MAX_NODES || part.tracks > SVG_ANIM_MAX_TRACKS ||
        part.paths > SVG_ANIM_MAX_MOTION_PATHS || sizeof(part) + scene + nodes + tracks + paths != entry->size) {
        return false;
    }
    data += sizeof(part);
    const size_t size = ir_packet_pack(signage->packet, sizeof(signage->packet), IR_PKT_SCENE_FULL, 0, data, part.scene);
    if (!size || !apply(signage->packet, size, NULL)) {
        return false;
    }
    data += scene;
    svg_anim_timeline_t *const timeline = &signage->timeline;
    svg_anim_timeline_reset(timeline);
    memcpy(timeline->nodes, data, nodes);
    memcpy(timeline->tracks, data + nodes, tracks);
    memcpy(timeline->motion_paths, data + nodes + tracks, paths);
    timeline->node_count = part.nodes;
    timeline->track_count = part.tracks;
    timeline->motion_path_count = part.paths;
    const size_t commit = ir_packet_pack(signage->packet, sizeof(signage->packet), IR_PKT_FRAME_COMMIT, 0, NULL, 0);
    return commit && apply(signage->packet, commit, NULL);
}

bool p4_signage_start(void)
{
    if (!head) {
        return false;
    }
    if (!signage) {
#ifdef GUITION_SIGNAGE_BENCH
        check_mix();
        check_cover();
        check_fx();
        check_lum();
        check_cost();
#endif
        signage = heap_caps_calloc(1, sizeof(*signage), MALLOC_CAP_SPIRAM);
        if (!signage) {
            return false;
        }
        svg_renderer_init(&signage->renderer, NULL, P4_UI_WIDTH, P4_UI_HEIGHT);
        svg_renderer_attach_ir_buffers(&signage->renderer, signage->slots[0], signage->slots[1], IR_MAX_BUFFER_BYTES);
        svg_renderer_set_antialias(&signage->renderer, true);
        svg_renderer_set_dither(&signage->renderer, true);
        p4_svg_draw_prepare(&signage->renderer);
    }
    return true;
}

bool p4_signage_draw(uint16_t *pixels, bool fresh, svg_rect_t *changed)
{
#ifdef GUITION_SIGNAGE_BENCH
    int64_t now = esp_timer_get_time();
    static unsigned bench_frames, bench_us, bench_first, bench_area, bench_at, bench_move, bench_crc;
    static int64_t bench_start;
    const bool due = page_at && bench_frames == BENCH_FRAMES;
    if (due) {
        const unsigned n = BENCH_FRAMES - 1;
        const p4_svg_draw_bench_t t = p4_svg_draw_bench;
        ESP_LOGW(tag, "BENCH page %" PRIu32 " piece %" PRIu32 " first=%u each=%u move=%u begin=%u own=%u help=%u wait=%u "
                 "scanout=%u rotate=%u period=%u blocked=%u,%u us area=%u%% crc=%08x,%08x", page, pages()[page].piece, bench_first, bench_us / n,
                 bench_move / n, t.begin / n, t.own / n, t.help / n, t.wait / n, t.scanout / n, t.rotate / n,
                 (unsigned)(now - bench_start) / n, t.blocked[0] / n, t.blocked[1] / n,
                 (unsigned)(bench_area / n / (P4_UI_WIDTH * P4_UI_HEIGHT / 100)), bench_crc,
                 (unsigned)esp_rom_crc32_le(0, (const uint8_t *)pixels, P4_UI_WIDTH * P4_UI_HEIGHT * 2));
        extern unsigned p4_svg_draw_stack[2];
        ESP_LOGW(tag, "STACK never used: %u, %u", p4_svg_draw_stack[0], p4_svg_draw_stack[1]);
    }
    if (due) {
        /* the last frame: all the changes since the first one, drawn piece by piece */
        print_tiles("LATER", bench_at, pixels);
        bench_frames = bench_us = bench_area = bench_move = 0;
        p4_profile_report("page", page);
        now = esp_timer_get_time(); /* without what was printed */
    } else if (bench_frames == 1) {
        p4_profile_report("first", page);
        now = esp_timer_get_time();
        bench_start = now;
        p4_svg_draw_bench = (p4_svg_draw_bench_t){0}; /* the first frame is counted apart */
    }
#else
    const int64_t now = esp_timer_get_time();
    const bool due = page_at && now - page_at >= (int64_t)pages()[page].show_ms * 1000;
#endif
    if (!page_at || due) {
        for (uint32_t tries = 0;; ++tries) {
            if (tries == head->pages) {
                return false;
            }
            page = due || tries ? (page + 1) % head->pages : page;
            if (load(&pages()[page])) {
                break;
            }
            ESP_LOGW(tag, "Page %" PRIu32 " cannot be shown", page);
        }
        page_at = now;
        fresh = true;
        ESP_LOGI(tag, "Page %" PRIu32 ", piece %" PRIu32, page, pages()[page].piece);
    }
    float at = (float)(now - page_at) / 1000;
#ifdef GUITION_SIGNAGE_BENCH
    bench_at = BENCH_FIRST_MS + bench_frames * BENCH_STEP_MS;
    at = bench_at;
#endif
    if (signage->timeline.track_count) {
        uint8_t packet[64];
        svg_anim_step(&signage->timeline, at, page_at == now, true, packet, sizeof(packet),
                      apply, NULL);
    }
#ifdef GUITION_SIGNAGE_BENCH
    const unsigned moved = (unsigned)(esp_timer_get_time() - now);
#endif
    if (fresh) {
        svg_renderer_invalidate(&signage->renderer);
    }
    signage->renderer.framebuffer = pixels;
    const bool drawn = p4_svg_draw_changes(&signage->renderer, changed);
#ifdef GUITION_SIGNAGE_BENCH
    const unsigned spent = (unsigned)(esp_timer_get_time() - now);
    if (bench_frames++) {
        bench_us += spent;
        bench_move += moved;
        bench_area += changed->w * changed->h;
    } else {
        bench_first = spent;
        bench_crc = esp_rom_crc32_le(0, (const uint8_t *)pixels, P4_UI_WIDTH * P4_UI_HEIGHT * 2);
        print_tiles("TILES", bench_at, pixels);
    }
#endif
    return drawn;
}
