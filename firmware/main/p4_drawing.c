#include "p4_drawing.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/jpeg_encode.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "ir_framing.h"
#include "mbedtls/base64.h"
#include "p4_music.h"
#include "p4_panel.h"
#include "p4_signage.h"
#include "p4_speech.h"
#include "p4_svg_draw.h"
#include "p4_video.h"
#include "renderer.h"

/* StackChan is either wired to JP1 (2 Mbit/s, 3.3 V: pin 14 sends, pin 12 receives,
 * pin 16 is ground) or relayed by a PC over USB. Both are read; taps and pictures go
 * to the one that sent the last packet.
 * Both carry the same bytes: packets of ir_spec.h, each in COBS (ir_framing.h) between zero
 * bytes, so a damaged one is dropped and the next one starts clean. A packet of type
 * PACKET_COMMAND holds one of the texts in braces below; the others go to the renderer.
 * The P4 answers in lines of text. Once a second it sends
 * "svglink <id> <width> <height> music video stream speech" (what it can play besides scenes), where id is the CRC32 of the scene on screen
 * (0 for none) and the size is that of the screen in pixels. The sender repeats
 * the scene if the id differs.
 * A tap sends "svgpick <id> <node>...": the scene on screen and the nodes whose box holds
 * the finger (svg_renderer_pick, a little wider than drawn). The sender knows which of them
 * are links. A sideways swipe sends "svgflick <1 or -1>": 1 for the next page (finger to the left).
 * No coordinates are sent, so the sender does not depend on the size of this screen.
 * When the touched node was a link, the sender answers {"hit":<node>} before the next page:
 * the box of that node lights up for HIT_MS, and the next page waits until then.
 * A swipe shows an arrow on that side on top of the page for TURN_MS, without waiting for the sender.
 * {"shot":<offset>} asks for the picture on screen, as the base64 text of a JPEG.
 * Offset 0 takes a new one. {"shot":0,"at":[<ms>,<ms>,<ms>,<ms>]} makes one picture
 * of four moments, at those times after the scene appeared: each at half size, from
 * the top left. The answer is "svgshot <offset> <length> <crc32> <text>",
 * where length and crc32 are of the whole text (length 0: no picture), and the
 * sender asks again from where that part ends.
 * A packet of type PACKET_MUSIC holds a part of a song for the speaker (p4_music.c): the number of
 * the song and the offset of the part in it (two little-endian uint32), then the bytes. The song is
 * Opus, 48 kHz mono, each packet after its length (little-endian uint16). Another number at offset 0
 * replaces the song, 0 only ends it, and a part without bytes marks the end of the song. Every
 * second, and more often while parts arrive, the P4 sends "svgmusic <song> <bytes> <state> <ms>":
 * how much it has without a gap (the sender goes on from there when that stops growing), 0 waiting
 * for bytes, 1 playing, or 2 over, and how far it has played. {"volume":<0 to 100>} sets the volume;
 * it does not end a mute from Settings.
 * A packet of type PACKET_SPEECH holds a text to speak (p4_speech.c): its number (little-endian uint32),
 * the voice (0 yamato, 1 mio, 2 heart, 3 michael), the pitch in semitones (int8), the speed in percent
 * (0: 100), a zero, then up to 2000 bytes of UTF-8. It waits for the texts before it, up to 8, and a song
 * goes on quietly under it. The same number again changes nothing, and 0 ends all speech. When a text
 * is taken, when all is said, and every second the P4 sends "svgspeech <number> <state> <gaps>": the last
 * text it took, 1 speaking or 2 over, and how often the sound ran out since the start.
 * A packet of type PACKET_VIDEO holds a part of a clip in the same way, and "svgvideo <clip> <bytes>
 * <state> <pictures shown>" answers it (p4_video.c). The clip is two little-endian uint16, the pictures
 * per second and how often to play it (0: until a touch, another clip or the number 0), then each
 * picture after its length (little-endian uint32): an access unit of H.264 constrained baseline with
 * start codes, no larger than the screen, the first one an IDR picture with its parameter sets. The
 * clip covers the scene, which goes on changing under it. A touch ends the clip and does nothing else.
 * A packet of type PACKET_STREAM holds a part of live video in the same way, and "svgstream <stream>
 * <bytes> <state> <pictures shown>" answers it. Its bytes are the frames of Muse's VIDEO.md: 'V', flags
 * (1: keyframe), the number of the picture (little-endian uint16) and its length (little-endian uint32),
 * then the access unit; every keyframe comes with its parameter sets. Each picture is shown as it comes.
 * After a gap in the numbers the next keyframe is awaited. When a part is missing, the answer comes at
 * once, with the same <bytes> as the last one: the sender goes back there. A touch, {"stream":0}, a part without
 * bytes or 2 s without any end it; the sender starts again with another number.
 * After IDLE_US without a new scene or a touch, the pictures of p4_signage.c play, or without them the
 * demo of p4_video.c, until either comes. A clip or a stream covers the pictures, which go on when it
 * ends. Without a scene to go back to, they also begin when a clip or a stream ends without a touch. */
enum {
    PACKET_SIZE = IR_MAX_BUFFER_BYTES + sizeof(ir_packet_header_t),
    PACKET_COMMAND = 0x40, /* beside ir_packet_type_t; the same number is in StackChan's drawing.h */
    PACKET_MUSIC = 0x41,
    PACKET_VIDEO = 0x42,
    PACKET_STREAM = 0x43,
    PACKET_SPEECH = 0x44,
    COMMAND_SIZE = 64,     /* with its NUL */
    FRAME_SIZE = PACKET_SIZE + PACKET_SIZE / 254 + 1, /* COBS without the zero at its end */
    RX_SIZE = 16384, /* a fifth of a second of a busy scene */
    SHOT_SIZE = 64 * 1024, /* base64 with its NUL */
    SHOT_PART = 440,       /* StackChan reads lines of up to 511 bytes */
    READ_MS = 20,
    WIRE_UART = UART_NUM_1,
    WIRE_BAUD = 2000000,
    WIRE_TX = 29,
    WIRE_RX = 30,
    WIRE_RING = 8192,          /* 40 ms */
    WIRE_EARLY = 32,           /* of the 128-byte FIFO: leaves the interrupt 0.48 ms, the default 0.04 ms overflowed */
    WIRE_STORE = 128 * 1024,   /* the wire cannot wait while a heavy scene is drawn: a whole scene fits */
    LINK_US = 1000000,
    REPORT_US = 5000000,
    FLICK_PX = 60,   /* a swipe sideways at least this long turns the page; a shorter touch taps */
    PICK_MARGIN = 12, /* a finger is wider than a thin line */
    PICK_MAX = 16,
    HIT_MS = 180, /* long enough to see the link was taken, short enough not to slow the page */
    TURN_MS = 700,
    FLICK_ECHO_US = 300000, /* a touch that starts this soon after a swipe is the swipe lifting off */
#ifdef GUITION_SIGNAGE_BENCH
    IDLE_US = 1000000, /* tools/idf.ps1 -SignageBench: play each page for a few seconds and log its speed */
#else
    IDLE_US = 120000000,
#endif
};

typedef enum { PORT_USB, PORT_WIRE, PORTS } port_t;

typedef struct {
    size_t used;
    bool skipping;
    uint8_t frame[FRAME_SIZE];
} input_t;

typedef struct {
    svg_renderer_ctx_t renderer;
    uint8_t slots[2][IR_MAX_BUFFER_BYTES];
    uint8_t packet[PACKET_SIZE];
    input_t input[PORTS];
    char shot[SHOT_SIZE];
    uint16_t *sheet; /* four moments, allocated when first asked for */
} drawing_t;

static const char *const tag = "drawing";
static const mu_area_t settings = { 740, 420, 787, 467 };
static drawing_t *drawing;
static SemaphoreHandle_t lock;
static TaskHandle_t receiver;
static StreamBufferHandle_t wire; /* NULL: no UART */
static bool usb_ready;          /* receiver task */
static port_t peer;             /* receiver task: where the last packet came from */
static mu_font_t font;
static const char *notice;
static bool repaint;            /* panel task */
static _Atomic bool opened, dirty, queued, shot_wanted; /* shot belongs to the panel task while wanted */
static size_t shot_length;
static unsigned moments[4], moment, moment_count; /* ms; like shot */
static unsigned rejected;       /* receiver task */
static bool fresh_scene;        /* receiver task: a scene came, even if the same as before */
static int64_t shown_at;        /* receiver task, and the panel task while shot_wanted */
static uint32_t shot_crc;
static _Atomic unsigned frames, render_us;
static _Atomic bool playing;    /* p4_signage.c draws */
static _Atomic bool wake;       /* a touch, or a new scene */
static _Atomic int tapped = -1; /* y * width + x, or -1 */
static _Atomic int flicked;     /* 1: next page, -1: previous, 0: none */
static _Atomic int hit_node;    /* the link the sender took (0: none); lit until hit_until */
static _Atomic uint32_t hit_until; /* ms */
static _Atomic bool turn_on;    /* the page turn is shown on top until turn_until */
static _Atomic int turn_dir;
static _Atomic uint32_t turn_until; /* ms */

static bool before(uint32_t until) /* now is before until, in ms */
{
    return (uint32_t)(esp_timer_get_time() / 1000) - until >= 0x80000000u;
}

static void draw_settings_button(const mu_dc_t *dc)
{
    mu_rrect(dc, &settings, 11, 0x203047, 0x1b283a);
    for (int row = 0; row < 3; ++row) {
        const int y = settings.y1 + 14 + 10 * row;
        const mu_area_t knob = mu_rect(settings.x1 + (row == 1 ? 28 : 15), y - 3, 6, 7);
        mu_hline(dc, settings.x1 + 11, settings.x1 + 36, y, MU_RGB(0xf4f7fc));
        mu_fill(dc, &knob, MU_RGB(0xf4f7fc));
    }
}

/* An arrow on the side of the swipe: forward on the right, back on the left. */
static svg_rect_t draw_turn(mu_dc_t *dc)
{
    const int dir = atomic_load(&turn_dir), w = 120, h = 120, half = 36;
    const int x = dir > 0 ? P4_UI_WIDTH - w - 16 : 16, y = (P4_UI_HEIGHT - h) / 2, cy = y + h / 2;
    const mu_area_t box = mu_rect(x, y, w, h);
    dc->clip = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    mu_fill_opa(dc, &box, MU_RGB(0x000000), 170);
    const int ax = x + (w - half) / 2;
    for (int r = -half; r <= half; ++r) { /* a triangle pointing the way of the swipe */
        const int len = half - abs(r);
        const mu_area_t row = mu_rect(dir > 0 ? ax : ax + half - len, cy + r, len, 1);
        mu_fill(dc, &row, MU_RGB(0xffffff));
    }
    return (svg_rect_t){ (uint16_t)x, (uint16_t)y, (uint16_t)w, (uint16_t)h };
}

static void take_lock(void *arg)
{
    xSemaphoreTake(arg, portMAX_DELAY);
}

static void give_lock(void *arg)
{
    xSemaphoreGive(arg);
}

/* Draws what moved since the last call into pixels, which still hold that frame. */
static svg_rect_t draw_changes(uint16_t *pixels)
{
    const mu_area_t area = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    mu_dc_t dc = { .buf = pixels, .buf_area = area, .clip = area };
    svg_rect_t changed = { 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
    const int64_t start = esp_timer_get_time();
    static enum { SCENE, SIGNAGE, VIDEO } last; /* what is in pixels */
    if (p4_video_draw(pixels, last != VIDEO || repaint, &changed)) {
        last = VIDEO;
        repaint = false;
        return changed;
    }
    const bool play = atomic_load(&playing), fresh = last != (play ? SIGNAGE : SCENE);
    bool drawn = false;
    last = play ? SIGNAGE : SCENE;
    if (play && p4_signage_draw(pixels, fresh || repaint, &changed)) {
        repaint = false;
        atomic_fetch_add(&render_us, (unsigned)(esp_timer_get_time() - start));
        atomic_fetch_add(&frames, 1);
        return changed; /* without the button: a touch brings it back */
    }
    static int lit; /* the node lit in pixels */
    const int node = atomic_load(&hit_node);
    if (node && drawing && !play) {
        if (before(atomic_load(&hit_until))) { /* still lit */
            if (lit == node) {
                return (svg_rect_t){ 0 };
            }
            lit = node;
            const svg_node_bbox_t b = drawing->renderer.cur_node_bbox[node];
            if (!b.valid) {
                return (svg_rect_t){ 0 };
            }
            const int x = b.x0 - 6 < 0 ? 0 : b.x0 - 6, y = b.y0 - 6 < 0 ? 0 : b.y0 - 6;
            const int x1 = b.x1 + 6 > P4_UI_WIDTH ? P4_UI_WIDTH : b.x1 + 6, y1 = b.y1 + 6 > P4_UI_HEIGHT ? P4_UI_HEIGHT : b.y1 + 6;
            if (x1 <= x || y1 <= y) { /* off the screen */
                return (svg_rect_t){ 0 };
            }
            const mu_area_t box = mu_rect(x, y, x1 - x, y1 - y);
            panel_ui_wait_rows(y, y1 - y);
            mu_fill_opa(&dc, &box, MU_RGB(0xffffff), 90);
            const mu_area_t edges[4] = { mu_rect(x, y, x1 - x, 5), mu_rect(x, y1 - 5, x1 - x, 5), mu_rect(x, y, 5, y1 - y),
                                         mu_rect(x1 - 5, y, 5, y1 - y) };
            for (int i = 0; i < 4; ++i) {
                mu_fill(&dc, &edges[i], MU_RGB(0xffffff));
            }
            return (svg_rect_t){ (uint16_t)x, (uint16_t)y, (uint16_t)(x1 - x), (uint16_t)(y1 - y) };
        }
        atomic_compare_exchange_strong(&hit_node, &(int){ node }, 0);
        repaint = lit != 0; /* the light is in pixels */
        lit = 0;
    }
    static bool turn_shown; /* the page turn is in pixels */
    const bool turn = atomic_load(&turn_on) && !play && before(atomic_load(&turn_until));
    if (turn_shown && !turn) {
        atomic_store(&turn_on, false);
        repaint = true;
    }
    turn_shown = false;
    if (drawing && (fresh || repaint)) {
        svg_renderer_invalidate(&drawing->renderer); /* something else was in pixels */
    }
    repaint = false;
    if (drawing) {
        drawing->renderer.framebuffer = pixels;
        drawn = p4_svg_draw_changes(&drawing->renderer, &changed);
    }
    panel_ui_wait_rows(0, P4_UI_HEIGHT); /* the rest is drawn anywhere */
    if (drawn) {
        atomic_fetch_add(&render_us, (unsigned)(esp_timer_get_time() - start));
        atomic_fetch_add(&frames, 1);
        dc.clip = mu_rect(changed.x, changed.y, changed.w, changed.h); /* the rest of the button is still there */
    } else {
        changed = (svg_rect_t){ 0, 0, P4_UI_WIDTH, P4_UI_HEIGHT };
        const char *text = notice ? notice : "Waiting for a drawing from StackChan...";
        mu_fill(&dc, &area, MU_RGB(0x101a2a));
        mu_draw_text(&dc, (P4_UI_WIDTH - mu_text_width(font, text)) / 2, 220, font, MU_RGB(0xdfeaf7), text);
    }
    if (turn) {
        const svg_rect_t t = draw_turn(&dc);
        const int x0 = changed.w ? (changed.x < t.x ? changed.x : t.x) : t.x, y0 = changed.h ? (changed.y < t.y ? changed.y : t.y) : t.y;
        const int x1 = changed.w && changed.x + changed.w > t.x + t.w ? changed.x + changed.w : t.x + t.w;
        const int y1 = changed.h && changed.y + changed.h > t.y + t.h ? changed.y + changed.h : t.y + t.h;
        changed = (svg_rect_t){ (uint16_t)x0, (uint16_t)y0, (uint16_t)(x1 - x0), (uint16_t)(y1 - y0) };
        dc.clip = mu_rect(changed.x, changed.y, changed.w, changed.h);
        turn_shown = true;
    }
    if (changed.w && changed.h) {
        draw_settings_button(&dc);
    }
    return changed;
}

void p4_drawing_draw(uint16_t *pixels)
{
    repaint = true; /* another screen was in pixels */
    draw_changes(pixels);
}

/* Once, at the start: later the internal RAM that it needs may be gone. */
static jpeg_encoder_handle_t open_encoder(void)
{
    static jpeg_encoder_handle_t encoder;
    static const jpeg_encode_engine_cfg_t engine = { .timeout_ms = 300 };
    if (!encoder && jpeg_new_encoder_engine(&engine, &encoder) != ESP_OK) {
        encoder = NULL;
    }
    return encoder;
}

static void take_shot(const uint16_t *pixels)
{
    static const jpeg_encode_memory_alloc_cfg_t memory = { .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER };
    jpeg_encode_cfg_t config = {
        .width = P4_UI_WIDTH, .height = P4_UI_HEIGHT, .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
        .sub_sample = JPEG_DOWN_SAMPLING_YUV422,
    };
    const uint32_t bytes = P4_UI_WIDTH * P4_UI_HEIGHT * sizeof(*pixels);
    const int64_t start = esp_timer_get_time();
    const jpeg_encoder_handle_t encoder = open_encoder();
    size_t capacity = 0;
    uint32_t size = 0;
    uint8_t *const jpeg = jpeg_alloc_encoder_mem(bytes, &memory, &capacity);
    shot_length = 0;
    if (jpeg && encoder) {
        for (config.image_quality = 60; config.image_quality && !shot_length; config.image_quality -= 20) {
            if (jpeg_encoder_process(encoder, &config, (const uint8_t *)pixels, bytes, jpeg, capacity, &size) != ESP_OK ||
                mbedtls_base64_encode((unsigned char *)drawing->shot, SHOT_SIZE, &shot_length, jpeg, size)) {
                shot_length = 0; /* too large: try again with a lower quality */
            }
        }
    }
    free(jpeg);
    shot_crc = esp_rom_crc32_le(0, (const uint8_t *)drawing->shot, shot_length);
    ESP_LOGI(tag, "shot jpeg=%" PRIu32 " bytes, %lld ms", size, (esp_timer_get_time() - start) / 1000);
}

/* Averages 2x2 pixels into a quarter of the sheet. */
static void add_moment(const uint16_t *pixels, unsigned index)
{
    enum { W = P4_UI_WIDTH, H = P4_UI_HEIGHT };
    uint16_t *out = drawing->sheet + (index >> 1) * (H / 2) * W + (index & 1) * (W / 2);
    for (unsigned y = 0; y < H / 2; ++y, out += W) {
        const uint16_t *in = pixels + y * 2 * W;
        for (unsigned x = 0; x < W / 2; ++x, in += 2) {
            const uint16_t from[4] = { in[0], in[1], in[W], in[W + 1] };
            uint32_t sum = 2u << 21 | 2u << 11 | 2u; /* green, red and blue, two bits apart */
            for (unsigned i = 0; i < 4; ++i) {
                sum += (from[i] | (uint32_t)from[i] << 16) & 0x07e0f81f;
            }
            sum = sum >> 2 & 0x07e0f81f;
            out[x] = (uint16_t)(sum | sum >> 16);
        }
    }
}

/* Returns true when the picture is complete. */
static bool shoot(const uint16_t *pixels)
{
    if (!moment_count) {
        take_shot(pixels);
        return true;
    }
    if (esp_timer_get_time() - shown_at < (int64_t)moments[moment] * 1000) {
        return false;
    }
    add_moment(pixels, moment);
    if (++moment < moment_count) {
        return false;
    }
    take_shot(drawing->sheet);
    return true;
}

static bool update(uint16_t *pixels, panel_ui_rect_t *changed)
{
    atomic_store(&queued, false);
    if (!atomic_load(&opened)) {
        return false;
    }
    atomic_store(&dirty, false);
    const bool shot = atomic_load(&shot_wanted); /* before drawing, so that it has all that came before the request */
    const svg_rect_t area = draw_changes(pixels);
    if (shot && shoot(pixels)) {
        atomic_store(&shot_wanted, false);
    }
    *changed = (panel_ui_rect_t){ area.x, area.y, area.w, area.h };
    return area.w && area.h;
}

/* Any task: draws again soon. */
static void request_update(void)
{
    if (atomic_load(&opened) && !atomic_exchange(&queued, true)) {
        panel_ui_update(update);
    }
}

/* Empties the UART into PSRAM at once. */
static void drain_wire(void *context)
{
    (void)context;
    static uint8_t chunk[512];
    for (;;) {
        size_t waiting = 0;
        uart_get_buffered_data_len(WIRE_UART, &waiting);
        const size_t want = waiting < 1 ? 1 : waiting < sizeof(chunk) ? waiting : sizeof(chunk);
        const int count = uart_read_bytes(WIRE_UART, chunk, want, portMAX_DELAY);
        if (count > 0) {
            xStreamBufferSend(wire, chunk, count, 0); /* what does not fit is lost, and the sender repeats the scene */
        }
    }
}

static void open_wire(void)
{
    const uart_config_t config = {
        .baud_rate = WIRE_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .stop_bits = UART_STOP_BITS_1,
        .source_clk = UART_SCLK_DEFAULT,
    };
    wire = xStreamBufferCreateWithCaps(WIRE_STORE, 1, MALLOC_CAP_SPIRAM);
    if (!wire || uart_driver_install(WIRE_UART, WIRE_RING, 0, 0, NULL, 0) != ESP_OK ||
        uart_param_config(WIRE_UART, &config) != ESP_OK ||
        uart_set_pin(WIRE_UART, WIRE_TX, WIRE_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK ||
        uart_set_rx_full_threshold(WIRE_UART, WIRE_EARLY) != ESP_OK ||
        gpio_pullup_en(WIRE_RX) != ESP_OK || /* nothing may be plugged in */
        xTaskCreateWithCaps(drain_wire, "drawing_wire", 3072, NULL, 10, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(tag, "No UART; only the USB relay works");
        if (wire) {
            vStreamBufferDeleteWithCaps(wire);
            wire = NULL;
        }
    }
}

static int read_port(port_t port, uint8_t *chunk, size_t size, TickType_t wait)
{
    if (port == PORT_USB) {
        if (usb_ready) {
            return usb_serial_jtag_read_bytes(chunk, size, wait);
        }
        vTaskDelay(wait);
        return 0;
    }
    return wire ? (int)xStreamBufferReceive(wire, chunk, size, wait) : 0;
}

static void reply_to(port_t port, const char *reply, int size)
{
    if (port == PORT_WIRE) {
        if (wire) {
            uart_write_bytes(WIRE_UART, reply, size);
        }
    } else if (usb_ready && usb_serial_jtag_is_connected()) {
        usb_serial_jtag_write_bytes(reply, size, pdMS_TO_TICKS(READ_MS));
    }
}

static void send_shot(size_t offset)
{
    char reply[SHOT_PART + 64];
    const size_t left = offset < shot_length ? shot_length - offset : 0;
    const int size = snprintf(reply, sizeof(reply), "\nsvgshot %u %u %" PRIu32 " %.*s\n", (unsigned)offset,
                              (unsigned)shot_length, shot_crc, (int)(left < SHOT_PART ? left : SHOT_PART),
                              drawing->shot + (left ? offset : 0));
    reply_to(peer, reply, size);
}

/* Returns true when the sender waits for a new picture. */
static bool take_command(port_t port, const char *text)
{
    unsigned offset, at[4];
    int node;
    if (sscanf(text, "{\"hit\":%d}", &node) == 1) {
        if (node > 0 && node < IR_MAX_NODES) {
            atomic_store(&hit_until, (uint32_t)(esp_timer_get_time() / 1000) + HIT_MS);
            atomic_store(&hit_node, node);
            atomic_store(&dirty, true);
        }
        return false;
    }
    if (sscanf(text, "{\"volume\":%u}", &offset) == 1) {
        p4_music_set_volume(offset);
        return false;
    }
    if (strcmp(text, "{\"stream\":0}") == 0) {
        if (p4_video_busy()) {
            p4_video_stop();
        }
        return false;
    }
    const int fields = sscanf(text, "{\"shot\":%u,\"at\":[%u,%u,%u,%u]}", &offset, at, at + 1, at + 2, at + 3);
    if (fields < 1 || atomic_load(&shot_wanted)) {
        return false;
    }
    peer = port;
    if (offset) {
        send_shot(offset);
        return false;
    }
    moment = 0;
    moment_count = 0;
    if (fields == 5) {
        if (!drawing->sheet) {
            drawing->sheet = heap_caps_aligned_calloc(64, P4_UI_WIDTH * P4_UI_HEIGHT, sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        }
        if (drawing->sheet) {
            memcpy(moments, at, sizeof(moments));
            moment_count = 4;
        }
    }
    atomic_store(&shot_wanted, true);
    atomic_store(&dirty, true);
    return true;
}

/* Returns true when the sender waits for a new picture. */
static bool apply_frame(port_t port, uint32_t *next, uint32_t *shown)
{
    const input_t *const input = &drawing->input[port];
    const size_t size = ir_cobs_decode(input->frame, input->used, drawing->packet, PACKET_SIZE);
    ir_packet_header_t header = { 0 };
    const uint8_t *text;
    if (size >= sizeof(header)) {
        memcpy(&header, drawing->packet, sizeof(header));
    }
    if (header.pkt_type == PACKET_COMMAND && ir_packet_validate(drawing->packet, size, &header, &text) &&
        header.payload_len < COMMAND_SIZE) {
        char command[COMMAND_SIZE] = { 0 };
        memcpy(command, text, header.payload_len);
        return take_command(port, command);
    }
    if (header.pkt_type == PACKET_MUSIC && ir_packet_validate(drawing->packet, size, &header, &text)) {
        p4_music_take(text, header.payload_len);
        return false;
    }
    if (header.pkt_type == PACKET_SPEECH && ir_packet_validate(drawing->packet, size, &header, &text)) {
        p4_speech_take(text, header.payload_len);
        return false;
    }
    if ((header.pkt_type == PACKET_VIDEO || header.pkt_type == PACKET_STREAM) &&
        ir_packet_validate(drawing->packet, size, &header, &text)) {
        p4_video_take(text, header.payload_len, header.pkt_type == PACKET_STREAM);
        return false;
    }
    if (!svg_renderer_apply_packet(&drawing->renderer, drawing->packet, size)) {
        if (!rejected++) { /* one line per report: the log shares the port with the packets */
            ESP_LOGW(tag, "packet rejected: %u bytes, protocol %u, type %u, payload %u", (unsigned)size, header.version,
                     header.pkt_type, (unsigned)header.payload_len);
        }
        return false;
    }
    peer = port;
    if (header.pkt_type == IR_PKT_SCENE_FULL) {
        *next = header.crc32;
        fresh_scene = true;
        return false; /* shown after its commit */
    }
    if (header.pkt_type == IR_PKT_FRAME_COMMIT) {
        if (fresh_scene) {
            fresh_scene = false;
            shown_at = esp_timer_get_time();
            atomic_store(&wake, true);
        }
        *shown = *next;
    }
    atomic_store(&dirty, true);
    return false;
}

static void receive(void *context)
{
    (void)context;
    uint8_t chunk[256];
    uint32_t next = 0, shown = 0, told = 0;
    bool idle_next = false; /* without waiting for IDLE_US */
    open_wire();
    for (;;) {
        if (!atomic_load(&opened)) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        usb_serial_jtag_driver_config_t usb = { .tx_buffer_size = 1024, .rx_buffer_size = RX_SIZE };
        usb_ready = usb_serial_jtag_driver_install(&usb) == ESP_OK;
        if (usb_ready) {
            usb_serial_jtag_vfs_use_driver();
        } else {
            ESP_LOGE(tag, "No USB relay; only the UART works");
        }
        bool busy = false, shot_waiting = false;
        for (port_t port = 0; port < PORTS; ++port) {
            drawing->input[port].used = 0;
            drawing->input[port].skipping = false;
        }
        atomic_store(&playing, false);
        int64_t link_at = 0, report_at = esp_timer_get_time() + REPORT_US, active_at = esp_timer_get_time();
        while (atomic_load(&opened)) {
            const bool was_busy = busy;
            const port_t waited = peer; /* a packet may change it */
            busy = false;
            for (port_t port = 0; port < PORTS; ++port) {
                const int count = read_port(port, chunk, sizeof(chunk),
                                            port == waited && !was_busy ? pdMS_TO_TICKS(READ_MS) : 0);
                input_t *const input = &drawing->input[port];
                busy |= count > 0;
                for (int i = 0; i < count; ++i) {
                    if (!chunk[i]) {
                        if (!input->skipping && input->used) {
                            shot_waiting |= apply_frame(port, &next, &shown);
                        }
                        input->used = 0;
                        input->skipping = false;
                    } else if (input->used == FRAME_SIZE) {
                        input->skipping = true;
                    } else {
                        input->frame[input->used++] = chunk[i];
                    }
                }
            }
            const int64_t now = esp_timer_get_time();
            const bool woken = atomic_exchange(&wake, false), busy_video = p4_video_busy();
            if (woken) {
                active_at = now;
                idle_next = false;
                p4_video_demo(false);
                if (atomic_exchange(&playing, false)) {
                    atomic_store(&dirty, true);
                }
            } else if (busy_video) { /* covers the pictures, if they play */
                active_at = now;
                idle_next = !shown;
            } else if (!atomic_load(&playing) && (idle_next || now - active_at >= IDLE_US)) {
                const bool pictures = p4_signage_start();
                atomic_store(&playing, pictures);
                if (!pictures) {
                    p4_video_demo(true);
                }
                idle_next = false;
                active_at = now; /* without pictures, try again later */
            }
            if ((atomic_load(&hit_node) && !before(atomic_load(&hit_until))) ||
                (atomic_load(&turn_on) && !before(atomic_load(&turn_until)))) {
                atomic_store(&dirty, true); /* the light or the page turn is over: draw what is under it */
            }
            if (atomic_load(&dirty) || (atomic_load(&playing) && !p4_video_showing())) {
                request_update();
            }
            if (atomic_load(&shot_wanted)) {
                atomic_store(&dirty, true); /* the next moment may be due although nothing moved */
            }
            if (shot_waiting && !atomic_load(&shot_wanted)) {
                shot_waiting = false;
                send_shot(0);
            }
            if (now >= link_at || shown != told) {
                char reply[64];
                const int size = snprintf(reply, sizeof(reply), "\nsvglink %" PRIu32 " %d %d music video stream speech\n", shown,
                                          P4_UI_WIDTH, P4_UI_HEIGHT);
                reply_to(PORT_USB, reply, size);
                reply_to(PORT_WIRE, reply, size);
                link_at = now + LINK_US;
                told = shown;
            }
            char music[P4_MUSIC_LINE];
            const int music_size = p4_music_report(music);
            if (music_size) {
                reply_to(PORT_USB, music, music_size);
                reply_to(PORT_WIRE, music, music_size);
            }
            char speech[P4_SPEECH_LINE];
            const int speech_size = p4_speech_report(speech);
            if (speech_size) {
                reply_to(PORT_USB, speech, speech_size);
                reply_to(PORT_WIRE, speech, speech_size);
            }
            char video[P4_VIDEO_LINE];
            const int video_size = p4_video_report(video);
            if (video_size) {
                reply_to(PORT_USB, video, video_size);
                reply_to(PORT_WIRE, video, video_size);
            }
            const int tap = atomic_exchange(&tapped, -1), flick = atomic_exchange(&flicked, 0);
            if (tap >= 0 && shown) {
                uint16_t ids[PICK_MAX];
                take_lock(lock);
                size_t count = svg_renderer_pick(&drawing->renderer, tap % P4_UI_WIDTH, tap / P4_UI_WIDTH, PICK_MARGIN, ids, PICK_MAX);
                give_lock(lock);
                char reply[32 + PICK_MAX * 6];
                int size = snprintf(reply, sizeof(reply), "\nsvgpick %" PRIu32, shown);
                for (size_t i = 0; i < count && i < PICK_MAX; i++) {
                    size += snprintf(reply + size, sizeof(reply) - size, " %u", (unsigned)ids[i]);
                }
                size += snprintf(reply + size, sizeof(reply) - size, "\n");
                reply_to(peer, reply, size);
            }
            if (flick) {
                char reply[24];
                reply_to(peer, reply, snprintf(reply, sizeof(reply), "\nsvgflick %d\n", flick));
            }
            if (now >= report_at) {
                const unsigned count_frames = atomic_exchange(&frames, 0), spent = atomic_exchange(&render_us, 0);
                if (count_frames) {
                    ESP_LOGI(tag, "svg frames=%u in 5 s, render=%u us each", count_frames, spent / count_frames);
                }
                if (rejected) {
                    ESP_LOGW(tag, "%u packets rejected in 5 s", rejected);
                    rejected = 0;
                }
                report_at = now + REPORT_US;
            }
        }
        if (usb_ready) {
            usb_serial_jtag_vfs_use_nonblocking();
            usb_serial_jtag_driver_uninstall();
        }
    }
}

void p4_drawing_open(mu_font_t face)
{
    font = face;
    p4_video_open(request_update);
    if (!drawing) {
        p4_signage_find();
        open_encoder();
        lock = xSemaphoreCreateMutex();
        drawing = heap_caps_calloc(1, sizeof(*drawing), MALLOC_CAP_SPIRAM);
        if (drawing && lock) {
            svg_renderer_init(&drawing->renderer, NULL, P4_UI_WIDTH, P4_UI_HEIGHT);
            svg_renderer_attach_ir_buffers(&drawing->renderer, drawing->slots[0], drawing->slots[1],
                                           IR_MAX_BUFFER_BYTES);
            svg_renderer_set_antialias(&drawing->renderer, true);
            svg_renderer_set_dither(&drawing->renderer, true);
            p4_svg_draw_prepare(&drawing->renderer);
            svg_renderer_set_lock(&drawing->renderer, take_lock, give_lock, lock);
        }
        if (!drawing || !lock || xTaskCreateWithCaps(receive, "drawing_rx", 6144, NULL, 4, &receiver, MALLOC_CAP_SPIRAM) != pdPASS) {
            ESP_LOGE(tag, "Not enough memory");
            heap_caps_free(drawing);
            drawing = NULL;
            if (lock) {
                vSemaphoreDelete(lock);
                lock = NULL;
            }
            notice = "Not enough memory.";
        }
    }
    atomic_store(&opened, true);
    panel_ui_show(p4_drawing_draw);
    if (receiver) {
        xTaskNotifyGive(receiver);
    }
}

void p4_drawing_close(void)
{
    atomic_store(&opened, false);
    atomic_store(&playing, false);
}

bool p4_drawing_touch(int x, int y, bool pressed)
{
    static bool down, hit;
    static int at, x0, y0, x1, y1;
    static int64_t flicked_at; /* the panel reports a short touch where a swipe lifts off: not a tap */
    static bool echo;
    static int64_t pressed_at;
    static bool waking; /* this touch only ended the pictures or the clip */
    bool leave = false;
    if (pressed && !down) {
        waking = atomic_load(&playing) || p4_video_showing();
        if (p4_video_showing()) {
            p4_video_stop();
        }
    }
    if (pressed || down) {
        atomic_store(&wake, true);
    }
    if (waking) {
        down = pressed;
        hit = false;
        return false;
    }
    if (pressed) {
        if (!down) {
            at = y * P4_UI_WIDTH + x;
            x0 = x, y0 = y;
            echo = esp_timer_get_time() - flicked_at < FLICK_ECHO_US;
            pressed_at = esp_timer_get_time();
        }
        x1 = x, y1 = y;
        hit = (!down || hit) && mu_has_point(&settings, x, y);
    } else {
        leave = down && hit;
        const int dx = x1 - x0, dy = y1 - y0;
        const bool swipe = abs(dx) >= FLICK_PX && abs(dx) > 2 * abs(dy);
        const bool tap = !swipe && !echo && abs(dx) < FLICK_PX && abs(dy) < FLICK_PX;
        if (down) {
            ESP_LOGI(tag, "touch: moved %d,%d in %d ms: %s", dx, dy, (int)((esp_timer_get_time() - pressed_at) / 1000),
                     swipe ? "swipe" : tap ? "tap" : echo ? "after a swipe, ignored" : "ignored");
        }
        if (down && swipe) {
            atomic_store(&flicked, dx < 0 ? 1 : -1);
            flicked_at = esp_timer_get_time();
            atomic_store(&turn_dir, dx < 0 ? 1 : -1);
            atomic_store(&turn_until, (uint32_t)(flicked_at / 1000) + TURN_MS);
            atomic_store(&turn_on, true);
            atomic_store(&dirty, true);
        } else if (down && tap && !mu_has_point(&settings, at % P4_UI_WIDTH, at / P4_UI_WIDTH)) {
            atomic_store(&tapped, at);
        }
    }
    down = pressed;
    return leave;
}
