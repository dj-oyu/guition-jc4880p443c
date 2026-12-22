#include "p4_video.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_h264_dec_sw.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_panel.h"
#include "p4_video_rgb.h"

/* A clip is kept whole in PSRAM, like a song, so it can be repeated without sending it again. The demo
 * is a clip in the flash, shown while idle if there are no signage pictures. A live stream goes through the same
 * memory as a ring, each picture is shown when it comes, and the stream goes on from its newest
 * keyframe when the P4 is behind.
 * A task decodes it (the P4 has no hardware for that) and keeps a copy of the last picture. The
 * panel task, on the other core, turns that into RGB in the middle of the screen, enlarged by a
 * whole number, while the next one is decoded. */
enum {
    CLIP_SIZE = 4 * 1024 * 1024, /* a power of two; the rest of a longer clip is dropped */
    CLIP_AHEAD = 16 * 1024,      /* play from here on */
    HEAD = 4,                    /* pictures per second and times to play */
    UNIT_MAX = 128 * 1024,       /* bytes in a picture */
    STACK = 16 * 1024,
    PRIORITY = 3,                /* below the receiver and drawing */
    CORE = 0,                    /* the panel task is on the other one */
    LINK_MS = 50,                /* between reports while bytes arrive: the sender waits for them */
    BEAT_MS = 1000,              /* between reports otherwise */
    GIVE_UP_MS = 10000,          /* without data in the middle of a clip */
    LIVE_HEAD = 8,               /* before a live picture: 'V', flags (1: keyframe), its number, its length */
    LIVE_BEHIND = 3,             /* pictures waiting: more than that is too late */
    LIVE_GIVE_UP_MS = 2000,
    LOG_US = 5000000,
    REST_US = 1000000, REST_MS = 2, /* a decoder that is too slow never waits: let the idle task run */
};

typedef enum { WAITING, PLAYING, OVER } state_t;

static const uint32_t DEMO = UINT32_MAX; /* the number of the demo, told to nobody */

static const char *const tag = "video";

static struct {
    uint32_t id; /* 0: none */
    size_t received, read;
    bool ended;  /* all of it has come */
    state_t state;
    unsigned fps, times, round;
    uint32_t shown; /* pictures */
    bool gap;        /* a part was lost: p4_video_report says so at once */
    bool told;       /* p4_video_report has said that it is over */
    bool live;
    bool intact;     /* live: the decoder has what the next picture builds on */
    uint16_t number; /* live: of the last picture */
} clip;                  /* under lock, like the bytes */
static uint8_t *bytes;   /* HEAD, then the pictures, each after its length; a ring when live */
static const uint8_t *demo; /* the same, in the flash */
static size_t demo_size;
static uint8_t *unit;    /* video task: the picture to decode */
static SemaphoreHandle_t lock;
static TaskHandle_t player;
static void (*on_change)(void);
static _Atomic bool showing;

static struct {
    uint8_t *i420;
    unsigned width, height, number;
} picture;               /* under picture_lock */
static SemaphoreHandle_t picture_lock;
static p4_video_colors_t *colors;
static uint16_t *lines;  /* panel task: two rows before they are enlarged */
static _Atomic unsigned drawn, draw_us;

/* The decoder asks for its memory here, and nothing else in this firmware does (see CMakeLists.txt). It
 * wants internal RAM first. That runs out, and then the heap gives it RTC RAM, where the decoder's vector
 * instructions fault; it would also leave none for screenshots. So it all comes from PSRAM. */
void *__wrap_heap_caps_malloc_prefer(size_t size, size_t count, ...)
{
    (void)count;
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

void *__wrap_heap_caps_calloc_prefer(size_t n, size_t size, size_t count, ...)
{
    (void)count;
    return heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM);
}

static uint32_t little(const uint8_t *from, unsigned count)
{
    uint32_t value = 0;
    while (count--) {
        value = value << 8 | from[count];
    }
    return value;
}

static void from_ring(uint8_t *to, uint32_t at, size_t size)
{
    at %= CLIP_SIZE;
    const size_t first = size < CLIP_SIZE - at ? size : CLIP_SIZE - at;
    memcpy(to, bytes + at, first);
    memcpy(to + first, bytes, size - first);
}

/* Copies the next picture of the live stream that can be decoded. Returns its size, or 0. */
static size_t next_live(void)
{
    for (;;) {
        unsigned waiting = 0;
        size_t size = 0, newest = clip.read; /* newest: the last keyframe that is here */
        uint8_t first[LIVE_HEAD] = { 0 }, head[LIVE_HEAD];
        for (size_t at = clip.read; clip.received - at >= LIVE_HEAD;) {
            from_ring(head, at, LIVE_HEAD);
            const size_t next = little(head + 4, 4);
            if (head[0] != 'V' || !next || next > UNIT_MAX) {
                ESP_LOGW(tag, "No picture at byte %u", (unsigned)at);
                clip.state = OVER;
                return 0;
            }
            if (clip.received - at - LIVE_HEAD < next) {
                break;
            }
            if (!waiting++) {
                memcpy(first, head, LIVE_HEAD);
                size = next;
            }
            if (head[1] & 1) {
                newest = at;
            }
            at += LIVE_HEAD + next;
        }
        if (!waiting) {
            clip.state = clip.ended ? OVER : WAITING;
            return 0;
        }
        if (waiting > LIVE_BEHIND && newest != clip.read) {
            clip.read = newest;
            continue;
        }
        const uint16_t number = (uint16_t)little(first + 2, 2);
        clip.intact = (first[1] & 1) || (clip.intact && number == (uint16_t)(clip.number + 1));
        clip.number = number;
        if (clip.intact) {
            from_ring(unit, clip.read + LIVE_HEAD, size);
        }
        clip.read += LIVE_HEAD + size;
        if (clip.intact) {
            clip.state = PLAYING;
            return size;
        }
    }
}

/* Copies the next coded picture. Returns its size, or 0 when there is none now. */
static size_t next_unit(uint32_t *id, state_t *state, unsigned *fps, bool *live)
{
    size_t size = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    const uint8_t *const data = clip.id == DEMO ? demo : bytes;
    if (clip.live) {
        size = clip.state == OVER ? 0 : next_live();
    } else if (clip.state == WAITING && clip.id && (clip.ended || clip.received - clip.read >= CLIP_AHEAD)) {
        clip.state = PLAYING;
        if (!clip.read && clip.received > HEAD) {
            clip.fps = little(data, 2);
            clip.times = little(data + 2, 2);
            clip.read = HEAD;
        }
        if (!clip.fps) {
            ESP_LOGW(tag, "Not a clip");
            clip.state = OVER;
        }
    }
    if (!clip.live && clip.state == PLAYING) {
        if (clip.ended && clip.read == clip.received) {
            ++clip.round;
            if (clip.times && clip.round >= clip.times) {
                clip.state = OVER;
            } else {
                clip.read = HEAD;
            }
        }
        const size_t left = clip.received - clip.read;
        const size_t next = left >= 4 ? little(data + clip.read, 4) : 0;
        if (clip.state == OVER) {
        } else if (left >= 4 && (!next || next > UNIT_MAX)) {
            ESP_LOGW(tag, "No picture at byte %u", (unsigned)clip.read);
            clip.state = OVER;
        } else if (left >= 4 && left - 4 >= next) {
            memcpy(unit, data + clip.read + 4, next);
            clip.read += 4 + next;
            size = next;
        } else {
            clip.state = clip.ended ? OVER : WAITING;
        }
    }
    *id = clip.id;
    *state = clip.state;
    *fps = clip.fps;
    *live = clip.live;
    xSemaphoreGive(lock);
    return size;
}

static void end_clip(uint32_t id)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (clip.id == id) {
        clip.state = OVER;
    }
    xSemaphoreGive(lock);
}

/* The live pictures up to the next keyframe are of no use. */
static void lose_picture(uint32_t id)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (clip.id == id) {
        clip.intact = false;
    }
    xSemaphoreGive(lock);
}

/* Returns the decoded picture (I420, valid until the next call), or NULL. */
static const uint8_t *decode(esp_h264_dec_handle_t decoder, size_t size, esp_h264_resolution_t *resolution)
{
    esp_h264_dec_in_frame_t in = { .raw_data = { .buffer = unit, .len = size } };
    const uint8_t *found = NULL;
    unsigned stuck = 0;
    while (in.raw_data.len) { /* a part of the unit each time */
        esp_h264_dec_out_frame_t out = { 0 };
        in.consume = 0;
        if (esp_h264_dec_process(decoder, &in, &out) != ESP_H264_ERR_OK || (!in.consume && ++stuck > 4)) {
            return NULL;
        }
        if (out.out_size) {
            found = out.outbuf;
        }
        in.raw_data.buffer += in.consume;
        in.raw_data.len -= in.consume;
    }
    esp_h264_dec_param_sw_handle_t parameters;
    if (!found || esp_h264_dec_sw_get_param_hd(decoder, &parameters) != ESP_H264_ERR_OK ||
        esp_h264_dec_get_resolution(parameters, resolution) != ESP_H264_ERR_OK) {
        return NULL;
    }
    return found;
}

/* Returns false when the picture does not fit the screen or the memory. */
static bool publish(uint32_t id, const uint8_t *i420, esp_h264_resolution_t size)
{
    bool ok = size.width && size.height && size.width <= P4_UI_WIDTH && size.height <= P4_UI_HEIGHT;
    xSemaphoreTake(picture_lock, portMAX_DELAY);
    if (ok && (size.width != picture.width || size.height != picture.height)) {
        heap_caps_free(picture.i420);
        picture.i420 = heap_caps_malloc(size.width * size.height * 3 / 2, MALLOC_CAP_SPIRAM);
        picture.width = picture.i420 ? size.width : 0;
        picture.height = picture.i420 ? size.height : 0;
        ok = picture.i420;
    }
    if (ok) {
        memcpy(picture.i420, i420, size.width * size.height * 3 / 2);
        ++picture.number;
    }
    xSemaphoreGive(picture_lock);
    if (!ok) {
        ESP_LOGE(tag, "No room for %ux%u", size.width, size.height);
        return false;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    if (clip.id == id && clip.state == PLAYING) { /* else it was stopped meanwhile */
        ++clip.shown;
        atomic_store(&showing, true);
    }
    xSemaphoreGive(lock);
    on_change();
    return true;
}

static void play(void *context)
{
    (void)context;
    esp_h264_dec_handle_t decoder = NULL;
    uint32_t current = 0;
    unsigned frames = 0, waits = 0, bad = 0, slowest = 0;
    int64_t decoding = 0, copying = 0, due = 0, logged = 0, rested = 0;
    for (;;) {
        uint32_t id;
        state_t state;
        unsigned fps;
        bool live;
        const size_t size = next_unit(&id, &state, &fps, &live);
        const bool last = id != current || (state == OVER && decoder);
        const int64_t at = esp_timer_get_time();
        if (frames && (last || at - logged >= LOG_US)) {
            const unsigned draws = atomic_exchange(&drawn, 0), drawing = atomic_exchange(&draw_us, 0);
            ESP_LOGI(tag, "clip %" PRIu32 ": %u pictures in %u ms, decode %u us (most %u), copy %u us, "
                     "%u drawn in %u us each, %u waits for data, %u bad, %u bytes of stack and %u of internal memory left",
                     current, frames,
                     (unsigned)((at - logged) / 1000), (unsigned)(decoding / frames), slowest, (unsigned)(copying / frames),
                     draws, draws ? drawing / draws : 0, waits, bad, (unsigned)uxTaskGetStackHighWaterMark(NULL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
            frames = waits = bad = slowest = 0;
            decoding = copying = 0;
            logged = at;
        }
        if (last) {
            if (decoder) {
                esp_h264_dec_close(decoder);
                esp_h264_dec_del(decoder);
                decoder = NULL;
            }
            current = id;
            due = 0;
        }
        if (!size) {
            if (state == OVER || !id) {
                while (due && state == OVER && atomic_load(&showing) && esp_timer_get_time() < due) {
                    vTaskDelay(1); /* the last picture has its time too */
                }
                xSemaphoreTake(lock, portMAX_DELAY);
                const bool hide = clip.state == OVER || !clip.id; /* else the next clip takes over without a gap */
                if (hide) {
                    atomic_store(&showing, false);
                }
                xSemaphoreGive(lock);
                if (hide) {
                    on_change();
                }
            } else if (due) {
                waits += !live; /* ran dry in the middle */
                due = 0;
            }
            if (!ulTaskNotifyTake(pdTRUE, state == WAITING && id ? pdMS_TO_TICKS(live ? LIVE_GIVE_UP_MS : GIVE_UP_MS) : portMAX_DELAY)) {
                ESP_LOGW(tag, "No more data comes");
                end_clip(id);
            }
            continue;
        }
        if (!decoder) {
            const esp_h264_dec_cfg_sw_t config = { .pic_type = ESP_H264_RAW_FMT_I420 };
            if (esp_h264_dec_sw_new(&config, &decoder) != ESP_H264_ERR_OK || esp_h264_dec_open(decoder) != ESP_H264_ERR_OK) {
                ESP_LOGE(tag, "Not enough memory for the decoder");
                end_clip(id);
                continue;
            }
            logged = esp_timer_get_time();
        }
        esp_h264_resolution_t resolution;
        const int64_t start = esp_timer_get_time();
        const uint8_t *const i420 = decode(decoder, size, &resolution);
        const unsigned spent = (unsigned)(esp_timer_get_time() - start);
        if (!i420) {
            ++bad;
            lose_picture(id);
            vTaskDelay(1);
            continue;
        }
        ++frames;
        decoding += spent;
        slowest = spent > slowest ? spent : slowest;
        /* Every picture of a clip is shown. A decoder that is too slow makes it slow, not jerky.
         * Those of a live stream are shown at once. */
        const int64_t period = live ? 0 : 1000000 / fps;
        while (esp_timer_get_time() < due) {
            vTaskDelay(1);
        }
        const int64_t now = esp_timer_get_time();
        due = now - due > period ? now + period : due + period;
        if (!publish(id, i420, resolution)) {
            end_clip(id);
        }
        copying += esp_timer_get_time() - now;
        if (now - rested >= REST_US) {
            vTaskDelay(pdMS_TO_TICKS(REST_MS));
            rested = now;
        }
    }
}

void p4_video_open(void (*changed)(void))
{
    on_change = changed;
}

static bool prepare(void)
{
    if (player) {
        return true;
    }
    if (!lock) {
        lock = xSemaphoreCreateMutex();
    }
    if (!picture_lock) {
        picture_lock = xSemaphoreCreateMutex();
    }
    if (!bytes) {
        bytes = heap_caps_malloc(CLIP_SIZE, MALLOC_CAP_SPIRAM);
    }
    if (!unit) {
        unit = heap_caps_malloc(UNIT_MAX, MALLOC_CAP_SPIRAM);
    }
    if (!lines) {
        lines = heap_caps_malloc(2 * P4_UI_WIDTH * sizeof(*lines), MALLOC_CAP_SPIRAM);
    }
    if (!colors) {
        colors = heap_caps_malloc(sizeof(*colors), MALLOC_CAP_SPIRAM);
        if (colors) {
            p4_video_colors_init(colors);
        }
    }
    if (!lock || !picture_lock || !bytes || !unit || !lines || !colors ||
        xTaskCreatePinnedToCoreWithCaps(play, "video", STACK, NULL, PRIORITY, &player, CORE, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(tag, "Not enough memory");
        player = NULL;
        return false;
    }
    return true;
}

static void begin(uint32_t id, bool live)
{
    memset(&clip, 0, sizeof(clip));
    clip.id = id;
    clip.live = live;
}

void p4_video_take(const uint8_t *payload, size_t size, bool live)
{
    uint32_t head[2]; /* clip, offset */
    if (size < sizeof(head)) {
        return;
    }
    memcpy(head, payload, sizeof(head));
    payload += sizeof(head);
    size -= sizeof(head);
    if (!head[0]) {
        p4_video_stop();
        return;
    }
    if (!prepare()) {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    if ((head[0] != clip.id || live != clip.live) && !head[1] && head[0] != DEMO) {
        begin(head[0], live);
    }
    const size_t room = CLIP_SIZE - (clip.received - (live ? clip.read : 0));
    if (head[0] == clip.id && live == clip.live && head[1] == clip.received && !clip.ended && clip.state != OVER &&
        (!live || size <= room)) { /* else the sender goes back */
        if (size > room) {
            ESP_LOGW(tag, "The clip is too long");
            size = 0;
        }
        const size_t at = clip.received % CLIP_SIZE, first = size < CLIP_SIZE - at ? size : CLIP_SIZE - at;
        memcpy(bytes + at, payload, first);
        memcpy(bytes, payload + first, size - first);
        clip.received += size;
        clip.ended = !size;
    } else if (head[0] == clip.id && head[1] - clip.received < CLIP_SIZE && clip.state != OVER) {
        clip.gap = true;
    }
    xSemaphoreGive(lock);
    xTaskNotifyGive(player);
}

void p4_video_stop(void)
{
    if (!player) {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    clip.state = OVER;
    atomic_store(&showing, false);
    xSemaphoreGive(lock);
    xTaskNotifyGive(player);
    on_change();
}

/* Finds the demo, once. The partition ends with erased flash, which is no length of a picture. */
static bool find_demo(void)
{
    static bool looked;
    if (looked) {
        return demo;
    }
    looked = true;
    const esp_partition_t *const part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "demo");
    const void *data;
    esp_partition_mmap_handle_t map;
    if (!part || esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &data, &map) != ESP_OK) {
        return false;
    }
    const uint8_t *const from = data;
    const unsigned fps = little(from, 2);
    size_t at = HEAD;
    while (fps && fps != UINT16_MAX && part->size - at >= 4) {
        const size_t next = little(from + at, 4);
        if (!next || next > UNIT_MAX || next > part->size - at - 4) {
            break;
        }
        at += 4 + next;
    }
    if (at == HEAD) {
        ESP_LOGI(tag, "No demo in the flash");
        esp_partition_munmap(map);
        return false;
    }
    demo = from;
    demo_size = at;
    return true;
}

bool p4_video_demo(bool on)
{
    if (on ? !find_demo() || !prepare() : !player) {
        return false;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool is_on = clip.id == DEMO && clip.state != OVER;
    if (on && (!clip.id || clip.state == OVER)) {
        begin(DEMO, false);
        clip.received = demo_size;
        clip.ended = true;
    }
    xSemaphoreGive(lock);
    if (!on && is_on) {
        p4_video_stop();
    }
    xTaskNotifyGive(player);
    return true;
}

bool p4_video_busy(void)
{
    if (!player) {
        return false;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool busy = clip.id && clip.id != DEMO && !clip.told;
    xSemaphoreGive(lock);
    return busy;
}

bool p4_video_showing(void)
{
    return atomic_load(&showing);
}

/* One row to scale rows of the screen. */
static void enlarge(uint16_t *out, const uint16_t *row, unsigned width, unsigned scale)
{
    uint16_t *to = out;
    for (unsigned i = 0; i < width; ++i) {
        for (unsigned copy = 0; copy < scale; ++copy) {
            *to++ = row[i];
        }
    }
    for (unsigned copy = 1; copy < scale; ++copy) {
        memcpy(out + copy * P4_UI_WIDTH, out, width * scale * sizeof(*out));
    }
}

bool p4_video_draw(uint16_t *pixels, bool fresh, svg_rect_t *changed)
{
    static unsigned width, height, number; /* of the picture in pixels */
    if (!atomic_load(&showing)) {
        return false;
    }
    const int64_t start = esp_timer_get_time();
    xSemaphoreTake(picture_lock, portMAX_DELAY);
    const unsigned w = picture.width, h = picture.height;
    if (!w || (!fresh && number == picture.number)) {
        xSemaphoreGive(picture_lock);
        *changed = (svg_rect_t){ 0 };
        return w;
    }
    const unsigned across = P4_UI_WIDTH / w, down = P4_UI_HEIGHT / h, scale = across < down ? across : down;
    const unsigned x = (P4_UI_WIDTH - w * scale) / 2, y = (P4_UI_HEIGHT - h * scale) / 2;
    if (fresh || w != width || h != height) {
        panel_ui_wait_rows(0, P4_UI_HEIGHT);
        memset(pixels, 0, P4_UI_WIDTH * P4_UI_HEIGHT * sizeof(*pixels));
        *changed = (svg_rect_t){ 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
    } else {
        panel_ui_wait_rows(y, h * scale);
        *changed = (svg_rect_t){ (uint16_t)x, (uint16_t)y, (uint16_t)(w * scale), (uint16_t)(h * scale) };
    }
    const uint8_t *from = picture.i420, *u = from + w * h, *v = u + w * h / 4;
    uint16_t *out = pixels + y * P4_UI_WIDTH + x;
    for (unsigned row = 0; row < h; row += 2, from += 2 * w, u += w / 2, v += w / 2) {
        uint16_t *const line = scale > 1 ? lines : out, *const below = scale > 1 ? lines + w : out + P4_UI_WIDTH;
        p4_video_rows(colors, line, below, from, from + w, u, v, w);
        for (unsigned i = 0; i < 2; ++i, out += scale * P4_UI_WIDTH) {
            if (scale > 1) {
                enlarge(out, i ? below : line, w, scale);
            }
        }
    }
    width = w;
    height = h;
    number = picture.number;
    xSemaphoreGive(picture_lock);
    atomic_fetch_add(&drawn, 1);
    atomic_fetch_add(&draw_us, (unsigned)(esp_timer_get_time() - start));
    return true;
}

int p4_video_report(char line[P4_VIDEO_LINE])
{
    static uint32_t told_id;
    static size_t told;
    static state_t told_state;
    static int64_t told_at;
    static size_t gap_at; /* told once for each place: the parts on the way do not fit either */
    if (!player) {
        return 0;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const uint32_t id = clip.id, shown = clip.shown;
    const size_t received = clip.received;
    const bool live = clip.live, missing = clip.gap && (received != gap_at || id != told_id);
    const bool gap = missing && received == told && id == told_id; /* else first how much came before it */
    clip.gap = missing && !gap;
    const state_t state = clip.state;
    xSemaphoreGive(lock);
    const int64_t now = esp_timer_get_time();
    /* A live stream waits after each picture: no news, and the sender would take it for a missing part. */
    const bool news = id != told_id || missing || (state != told_state && (!live || state == OVER));
    if (!id || id == DEMO || (!news && now - told_at < (received != told ? LINK_MS : BEAT_MS) * 1000)) {
        return 0;
    }
    if (gap) {
        gap_at = received;
    }
    told_id = id;
    told = received;
    told_state = state;
    told_at = now;
    if (state == OVER) {
        xSemaphoreTake(lock, portMAX_DELAY);
        clip.told |= clip.id == id;
        xSemaphoreGive(lock);
    }
    return snprintf(line, P4_VIDEO_LINE, "\n%s %" PRIu32 " %u %d %" PRIu32 "\n",
                    live ? "svgstream" : "svgvideo", id, (unsigned)received, state, shown);
}
