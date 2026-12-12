#include "p4_launcher.h"
#include "p4_agent_view.h"
#include "p4_drawing.h"
#include "p4_kana_keyboard.h"
#include "p4_key_repeat.h"
#include "p4_network_settings.h"
#include "p4_rss.h"
#include "p4_settings.h"
#include "p4_standby.h"
#include "p4_video_hud.h"
#ifdef GUITION_PROBE_SFTP
#include "p4_probe.h"
#endif

#include <stdatomic.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

enum { BUTTON_SIZE = 48, BUTTON_MARGIN = 12, TILE_WIDTH = 214, TILE_HEIGHT = 180 };
enum { HOME_COLUMNS = 3, HOME_LEFT = 48, HOME_TOP = 66, TILE_GAP_X = 31, TILE_GAP_Y = 20 };
enum {
#ifndef GUITION_NO_C6
    HOME_CAMERA,
#endif
    HOME_SETTINGS,
#ifndef GUITION_NO_C6
    HOME_RSS,
#endif
    HOME_AGENT,
    HOME_DRAWING,
#ifdef GUITION_PROBE_SFTP
    HOME_PROBE,
#endif
};
#define APP_TILE(slot) { \
    .x1 = HOME_LEFT + ((slot) % HOME_COLUMNS) * (TILE_WIDTH + TILE_GAP_X), \
    .y1 = HOME_TOP + ((slot) / HOME_COLUMNS) * (TILE_HEIGHT + TILE_GAP_Y), \
    .x2 = HOME_LEFT + ((slot) % HOME_COLUMNS) * (TILE_WIDTH + TILE_GAP_X) + TILE_WIDTH - 1, \
    .y2 = HOME_TOP + ((slot) / HOME_COLUMNS) * (TILE_HEIGHT + TILE_GAP_Y) + TILE_HEIGHT - 1, \
}

#ifndef GUITION_NO_C6
static const mu_area_t camera_tile = APP_TILE(HOME_CAMERA);
static const mu_area_t rss_tile = APP_TILE(HOME_RSS);
#endif
static const mu_area_t settings_tile = APP_TILE(HOME_SETTINGS);
static const mu_area_t agent_tile = APP_TILE(HOME_AGENT);
static const mu_area_t drawing_tile = APP_TILE(HOME_DRAWING);
#ifdef GUITION_PROBE_SFTP
static const mu_area_t probe_tile = APP_TILE(HOME_PROBE);
static const mu_area_t probe_back = { 48, 27, 95, 74 };
typedef enum { PROBE_CLOSED, PROBE_STARTING, PROBE_OPEN, PROBE_LEAVING } probe_view_t;
static _Atomic probe_view_t probe_view;
#endif
#undef APP_TILE
static _Atomic bool settings_open;
static _Atomic bool rss_open;
static _Atomic bool agent_open;
static _Atomic bool drawing_open;
static const mu_area_t lock_button = { 667, 8, 751, 55 };
static mu_font_t font;
static _Atomic unsigned epoch;
static _Atomic bool enabled;
static portMUX_TYPE button_lock = portMUX_INITIALIZER_UNLOCKED;
static mu_area_t live_button;

static mu_area_t home_button(unsigned width, unsigned height)
{
    return mu_rect((int)width - BUTTON_SIZE - BUTTON_MARGIN,
                   (int)height - BUTTON_SIZE - BUTTON_MARGIN, BUTTON_SIZE, BUTTON_SIZE);
}

static mu_dc_t screen_context(uint16_t *pixels)
{
    const mu_area_t area = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    return (mu_dc_t){ .buf = pixels, .buf_area = area, .clip = area };
}

static void center_text(const mu_dc_t *dc, int y, const char *label, mu_color_t color)
{
    mu_draw_text(dc, (P4_UI_WIDTH - mu_text_width(font, label)) / 2, y, font, color, label);
}

static void draw_app_tile(const mu_dc_t *dc, const mu_area_t *tile, const char *label)
{
    const mu_area_t shadow = mu_rect(tile->x1, tile->y1 + 5, mu_w(tile), mu_h(tile));
    mu_rrect(dc, &shadow, 22, 0x7786b2, 0x5d6c9d);
    mu_rrect(dc, tile, 22, 0xf0f2fa, 0xcdd3e8);
    mu_rrect_border(dc, tile, 22, 1, MU_RGB(0xf7f8fc));
    mu_draw_text(dc, tile->x1 + (TILE_WIDTH - mu_text_width(font, label)) / 2,
                 tile->y1 + 102, font, MU_RGB(0x22223a), label);
}

static void draw_home(uint16_t *pixels)
{
    const mu_dc_t dc = screen_context(pixels);
    mu_fill_vgrad(&dc, &dc.clip, 0xadb8d8, 0x55669e);
#ifndef GUITION_NO_C6
    draw_app_tile(&dc, &camera_tile, "Camera");
    const mu_area_t icon = mu_rect(camera_tile.x1 + 79, camera_tile.y1 + 44, 51, 36);
    const mu_area_t lens = mu_rect(icon.x1 + 17, icon.y1 + 8, 20, 20);
    mu_triangle(&dc, icon.x1 + 48, icon.y1 + 12, icon.x1 + 60, icon.y1 + 5,
                 icon.x1 + 60, icon.y1 + 31, MU_RGB(0x83ddc6));
    mu_rrect(&dc, &icon, 8, 0x9ce8d5, 0x70cbb6);
    mu_rrect(&dc, &lens, 10, 0x243950, 0x243950);
#endif
    draw_app_tile(&dc, &settings_tile, "Settings");
    const mu_area_t control = mu_rect(settings_tile.x1 + 81, settings_tile.y1 + 42, 52, 40);
    mu_rrect(&dc, &control, 8, 0xd4d5eb, 0xaaaac8);
    for (int row = 0; row < 3; ++row) {
        const int y = control.y1 + 10 + 10 * row;
        mu_hline(&dc, control.x1 + 10, control.x1 + 42, y, MU_RGB(0x37415a));
        const mu_area_t knob = mu_rect(control.x1 + (row == 1 ? 31 : 18), y - 3, 6, 7);
        mu_fill(&dc, &knob, MU_RGB(0x37415a));
    }
#ifndef GUITION_NO_C6
    draw_app_tile(&dc, &rss_tile, "Zero Wire");
    const mu_area_t paper = mu_rect(rss_tile.x1 + 85, rss_tile.y1 + 38, 44, 46);
    mu_rrect(&dc, &paper, 6, 0xf6c799, 0xcb8e62);
    for (int y = paper.y1 + 13; y <= paper.y1 + 36; y += 8) {
        mu_hline(&dc, paper.x1 + 9, paper.x1 + 35, y, MU_RGB(0x704b3f));
    }
#endif
    draw_app_tile(&dc, &agent_tile, "Agent");
    const mu_area_t terminal = mu_rect(agent_tile.x1 + 81, agent_tile.y1 + 42, 52, 40);
    mu_rrect(&dc, &terminal, 8, 0xb2d5f4, 0x82b1dc);
    mu_draw_text(&dc, terminal.x1 + mu_w(&terminal) / 2 - mu_text_width(font, ">_") / 2,
                 terminal.y1 + (mu_h(&terminal) - mu_font_line_h(font)) / 2,
                 font, MU_RGB(0x243950), ">_");
    draw_app_tile(&dc, &drawing_tile, "Drawing");
    const mu_area_t board = mu_rect(drawing_tile.x1 + 81, drawing_tile.y1 + 42, 52, 40);
    const mu_area_t sun = mu_rect(board.x1 + 33, board.y1 + 7, 11, 11);
    mu_rrect(&dc, &board, 8, 0xf7f2dc, 0xe3d7a8);
    mu_rrect(&dc, &sun, 5, 0xe08a4a, 0xe08a4a);
    mu_triangle(&dc, board.x1 + 20, board.y1 + 10, board.x1 + 7, board.y1 + 32,
                 board.x1 + 35, board.y1 + 32, MU_RGB(0x4f8a6b));
#ifdef GUITION_PROBE_SFTP
    draw_app_tile(&dc, &probe_tile, "Probe");
    const mu_area_t trace = mu_rect(probe_tile.x1 + 81, probe_tile.y1 + 42, 52, 40);
    mu_rrect(&dc, &trace, 8, 0xe1d2f4, 0xbda7dc);
    const int high = trace.y1 + 12, low = trace.y1 + 27;
    const mu_color_t ink = MU_RGB(0x37415a);
    mu_hline(&dc, trace.x1 + 9, trace.x1 + 19, low, ink);
    mu_vline(&dc, trace.x1 + 19, high, low, ink);
    mu_hline(&dc, trace.x1 + 19, trace.x1 + 33, high, ink);
    mu_vline(&dc, trace.x1 + 33, high, low, ink);
    mu_hline(&dc, trace.x1 + 33, trace.x1 + 43, low, ink);
#endif
    mu_rrect(&dc, &lock_button, 11, 0xffffff, 0xe1e3ed);
    mu_rrect_border(&dc, &lock_button, 11, 1, MU_RGB(0xa3a8bc));
    mu_draw_text(&dc, 709 - mu_text_width(font, "Lock") / 2,
                 lock_button.y1 + (mu_h(&lock_button) - mu_font_line_h(font)) / 2,
                 font, MU_RGB(0x22223a), "Lock");
}

void p4_launcher_draw_back(const mu_dc_t *dc, mu_area_t box)
{
    mu_rrect(dc, &box, 11, 0x203047, 0x1b283a);
    const int x = box.x1 + BUTTON_SIZE / 2, y = box.y1 + BUTTON_SIZE / 2;
    const mu_area_t house = mu_rect(x - 9, y, 19, 11);
    const mu_area_t door = mu_rect(x - 2, y + 3, 5, 8);
    mu_triangle(dc, x, y - 11, x - 12, y, x + 12, y, MU_RGB(0xf4f7fc));
    mu_fill(dc, &house, MU_RGB(0xf4f7fc));
    mu_fill(dc, &door, MU_RGB(0x1b283a));
}

static void draw_connecting(uint16_t *pixels)
{
    const mu_dc_t dc = screen_context(pixels);
    mu_fill(&dc, &dc.clip, MU_RGB(0x101a2a));
    center_text(&dc, 186, "Camera", MU_RGB(0xf4f7fc));
    center_text(&dc, 238, "Connecting...", MU_RGB(0xa9c0d9));
    p4_launcher_draw_back(&dc, home_button(P4_UI_WIDTH, P4_UI_HEIGHT));
}

static mu_area_t to_panel(mu_area_t area, const panel_video_view_t *view)
{
    if (view->rotate_ccw) {
        area = mu_rect(area.y1, (int)view->width - 1 - area.x2, mu_h(&area), mu_w(&area));
    }
    const int scale = view->scale_sixteenths;
    return (mu_area_t){
        .x1 = view->panel_x + area.x1 * scale / 16,
        .y1 = view->panel_y + area.y1 * scale / 16,
        .x2 = view->panel_x + (area.x2 + 1) * scale / 16 - 1,
        .y2 = view->panel_y + (area.y2 + 1) * scale / 16 - 1,
    };
}

static void show_page(unsigned next)
{
    const bool camera = (next & 1) != 0;
    p4_standby_note_activity();
    panel_video_enable(false);
    atomic_store_explicit(&epoch, next, memory_order_release);

    if (camera) {
        p4_video_hud_set_visible(p4_settings_camera_hud());
        const panel_video_view_t screen = { .width = P4_UI_WIDTH, .height = P4_UI_HEIGHT,
                                           .scale_sixteenths = 16, .rotate_ccw = true };
        portENTER_CRITICAL(&button_lock);
        live_button = to_panel(home_button(P4_UI_WIDTH, P4_UI_HEIGHT), &screen);
        portEXIT_CRITICAL(&button_lock);
    }
    panel_ui_show(camera ? draw_connecting : draw_home);
    if (camera) {
        panel_video_enable(true);
    }
    ESP_LOGI("launcher", "%s", camera ? "Camera opened" : "Home shown");
}

void p4_launcher_start(mu_font_t face)
{
    font = face;
    p4_settings_init(face);
#ifndef GUITION_NO_C6
    p4_network_settings_init();
#endif
    p4_agent_init(face);
    show_page(0);
    atomic_store_explicit(&enabled, true, memory_order_release);
#ifdef GUITION_SIGNAGE_BENCH
    drawing_open = true;
    p4_drawing_open(font);
#endif
}

#ifdef GUITION_PROBE_SFTP
static void draw_probe(uint16_t *pixels)
{
    static const char *const labels[] = {
        [P4_PROBE_OFF] = "Starting...",
        [P4_PROBE_UNCONFIGURED] = "Set up the Probe relay with the PC wizard.",
        [P4_PROBE_CONNECTING] = "Connecting to the tailnet relay...",
        [P4_PROBE_WAITING] = "Relay connected. Waiting for SSH.",
        [P4_PROBE_SFTP] = "SFTP session active.",
        [P4_PROBE_TOOLS] = "SSH tool session active.",
        [P4_PROBE_STOPPING] = "Closing the relay connection...",
        [P4_PROBE_START_FAILED] = "Could not start the Probe task.",
        [P4_PROBE_LINK_UNAVAILABLE] = "C6 unavailable. Use Check in Wi-Fi settings to retry.",
    };
    const mu_dc_t dc = screen_context(pixels);
    mu_fill(&dc, &dc.clip, MU_RGB(0x101a2a));
    p4_launcher_draw_back(&dc, probe_back);
    mu_draw_text(&dc, 117, 36, font, MU_RGB(0xf4f7fc), "Probe");
    const probe_view_t view = atomic_load(&probe_view);
    const p4_probe_state_t state = view == PROBE_LEAVING ?
                                  P4_PROBE_STOPPING : p4_probe_state();
    const char *label = view == PROBE_STARTING && p4_agent_turn_pending() ?
                        "Waiting for the Agent to finish..." : labels[state];
    center_text(&dc, 194, label, MU_RGB(0xdfeaf7));
}
#endif

void p4_launcher_show_probe(void)
{
#ifdef GUITION_PROBE_SFTP
    atomic_store(&probe_view, PROBE_STARTING);
    panel_ui_show(draw_probe);
#endif
}

bool p4_launcher_probe_service(void)
{
#ifdef GUITION_PROBE_SFTP
    static int last_state = -1;
    const probe_view_t view = atomic_load(&probe_view);
    if (view == PROBE_CLOSED) {
        return false;
    }
    if (view == PROBE_LEAVING) {
        p4_probe_stop();
        if (!p4_probe_running()) {
            last_state = -1;
            atomic_store(&probe_view, PROBE_CLOSED);
            show_page(p4_launcher_epoch() + 2);
        }
        return true;
    }
    if (view == PROBE_STARTING) {
        if (p4_agent_turn_pending()) {
            return true;
        }
        probe_view_t expected = PROBE_STARTING;
        if (atomic_compare_exchange_strong(&probe_view, &expected, PROBE_OPEN)) {
            p4_probe_start();
        }
    }
    const int state = p4_probe_state();
    if (state != last_state) {
        last_state = state;
        panel_ui_show(draw_probe);
    }
    return true;
#else
    return false;
#endif
}

void p4_launcher_redraw(void)
{
#ifdef GUITION_PROBE_SFTP
    if (atomic_load(&probe_view) != PROBE_CLOSED) {
        panel_ui_show(draw_probe);
        return;
    }
#endif
    panel_ui_show(atomic_load(&agent_open) ? p4_agent_draw :
                  atomic_load(&drawing_open) ? p4_drawing_draw :
                  atomic_load(&settings_open) ? p4_settings_draw : draw_home);
}

unsigned p4_launcher_epoch(void)
{
    return atomic_load_explicit(&epoch, memory_order_acquire);
}

void p4_launcher_agent_redraw(void)
{
    if (atomic_load(&agent_open)) panel_ui_show(p4_agent_draw);
}

bool p4_launcher_can_auto_lock(void)
{
#ifdef GUITION_PROBE_SFTP
    if (atomic_load(&probe_view) != PROBE_CLOSED) {
        return false;
    }
#endif
    return atomic_load(&enabled) && !(p4_launcher_epoch() & 1) &&
           !atomic_load(&settings_open) && !atomic_load(&rss_open) && !atomic_load(&agent_open) &&
           !atomic_load(&drawing_open);
}

bool p4_launcher_touch(p4_touch_sample_t sample)
{
    if (!atomic_load_explicit(&enabled, memory_order_acquire)) {
        return false;
    }
    p4_standby_note_activity();
    const unsigned page = p4_launcher_epoch();
    const bool camera = (page & 1) != 0;
    mu_area_t hitbox = {0};
    int x = P4_UI_WIDTH - 1 - sample.y, y = sample.x;
    if (camera) {
        portENTER_CRITICAL(&button_lock);
        hitbox = live_button;
        portEXIT_CRITICAL(&button_lock);
        x = sample.x;
        y = sample.y;
    }

#ifdef GUITION_PROBE_SFTP
    static bool probe_down, hit_probe_back;
    if (!camera && atomic_load(&probe_view) != PROBE_CLOSED) {
        if (sample.pressed) {
            const bool inside = mu_has_point(&probe_back, x, y);
            hit_probe_back = !probe_down ? inside : hit_probe_back && inside;
        } else if (probe_down && hit_probe_back) {
            atomic_store(&probe_view, PROBE_LEAVING);
            panel_ui_show(draw_probe);
        }
        probe_down = sample.pressed;
        return true;
    }
    probe_down = false;
#endif
    if (!camera && atomic_load(&rss_open)) {
        if (p4_rss_touch(x, y, sample.pressed)) {
            rss_open = false;
            p4_rss_close();
            show_page(page + 2);
        }
        return true;
    }
    if (!camera && atomic_load(&drawing_open)) {
        if (p4_drawing_touch(x, y, sample.pressed)) {
            drawing_open = false;
            p4_drawing_close();
            show_page(page + 2);
        }
        return true;
    }
    if (!camera && atomic_load(&agent_open)) {
        if (p4_agent_touch(x, y, sample.pressed)) {
            agent_open = false;
            show_page(page + 2);
        }
        return true;
    }

    static bool down, captured;
    static int start_x, start_y;
    static bool moved;
#ifndef GUITION_NO_C6
    static bool kana_captured, backspace_captured;
    static p4_key_repeat_t backspace;
    if (kana_captured || (!down && sample.pressed && !camera && settings_open &&
                          p4_kana_keyboard_hit(x, y) && p4_network_kana_open())) {
        kana_captured = sample.pressed;
        if (p4_network_kana_touch(x, y, sample.pressed)) {
            panel_ui_show(p4_settings_draw);
        }
        return true;
    }
    if (!backspace_captured && !down && sample.pressed && !camera && settings_open &&
        p4_network_backspace_hit(x, y)) {
        backspace_captured = true;
        start_x = x;
        start_y = y;
        p4_key_repeat_start(&backspace, esp_timer_get_time());
    }
    if (backspace_captured) {
        const bool erase = sample.pressed ?
            p4_key_repeat_tick(&backspace, p4_network_backspace_hit(x, y), esp_timer_get_time()) :
            p4_key_repeat_release(&backspace);
        if (erase && settings_open && p4_settings_click(start_x, start_y)) {
            panel_ui_show(p4_settings_draw);
        }
        backspace_captured = sample.pressed;
        return true;
    }
#endif
    if (sample.pressed && !down) {
        captured = !camera || mu_has_point(&hitbox, x, y);
        start_x = x;
        start_y = y;
        moved = false;
    } else if (sample.pressed && abs(x - start_x) + abs(y - start_y) >= 12) {
        moved = true;
    }
    const bool consumed = captured;
    if (!sample.pressed && down) {
        if (captured && !moved) {
            if (camera) {
                if (mu_has_point(&hitbox, start_x, start_y)) {
                    show_page(page + 1);
                }
            } else if (settings_open) {
                if (p4_settings_close_hit(start_x, start_y)) {
                    settings_open = false;
                    show_page(page + 2);
                } else if (p4_settings_click(start_x, start_y)) {
                    panel_ui_show(p4_settings_draw);
                }
            } else if (mu_has_point(&lock_button, start_x, start_y)) {
                p4_standby_request();
            } else if (mu_has_point(&agent_tile, start_x, start_y)) {
                agent_open = true;
                p4_agent_open();
            } else if (mu_has_point(&drawing_tile, start_x, start_y)) {
                drawing_open = true;
                p4_drawing_open(font);
                ESP_LOGI("launcher", "Drawing opened");
#ifdef GUITION_PROBE_SFTP
            } else if (mu_has_point(&probe_tile, start_x, start_y)) {
                p4_launcher_show_probe();
#endif
#ifndef GUITION_NO_C6
            } else if (mu_has_point(&rss_tile, start_x, start_y)) {
                rss_open = true;
                p4_rss_open();
                ESP_LOGI("launcher", "Zero Wire opened");
#endif
            } else if (mu_has_point(&settings_tile, start_x, start_y)) {
                settings_open = true;
                panel_ui_show(p4_settings_draw);
                ESP_LOGI("launcher", "Settings opened");
#ifndef GUITION_NO_C6
            } else if (mu_has_point(&camera_tile, start_x, start_y)) {
                show_page(page + 1);
#endif
            }
        }
        captured = false;
    }
    down = sample.pressed;
    return consumed || !camera;
}

void p4_launcher_draw_navigation(uint16_t *pixels, const panel_video_view_t *view)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed) || !(p4_launcher_epoch() & 1) ||
        view->width < BUTTON_SIZE + BUTTON_MARGIN || view->height < BUTTON_SIZE + BUTTON_MARGIN) {
        return;
    }
    const mu_area_t box = home_button(view->width, view->height);
    const mu_dc_t dc = { .buf = pixels, .buf_area = mu_rect(0, 0, view->stride, view->height),
                         .clip = box };
    p4_launcher_draw_back(&dc, box);
    portENTER_CRITICAL(&button_lock);
    live_button = to_panel(box, view);
    portEXIT_CRITICAL(&button_lock);
}
