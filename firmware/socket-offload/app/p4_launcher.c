#include "p4_launcher.h"
#include "p4_rss.h"
#include "p4_settings.h"
#include "p4_standby.h"
#include "p4_video_hud.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"

enum { BUTTON_SIZE = 48, BUTTON_MARGIN = 12 };

static const mu_area_t camera_tile = { 48, 150, 261, 329 };
static const mu_area_t settings_tile = { 293, 150, 506, 329 };
static const mu_area_t rss_tile = { 538, 150, 751, 329 };
static _Atomic bool settings_open;
static _Atomic bool rss_open;
static const mu_area_t lock_button = { 667, 375, 751, 427 };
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

static void draw_home(uint16_t *pixels)
{
    const mu_dc_t dc = screen_context(pixels);
    mu_fill(&dc, &dc.clip, MU_RGB(0x101a2a));
    mu_rrect(&dc, &camera_tile, 22, 0x22354d, 0x19283b);
    mu_rrect_border(&dc, &camera_tile, 22, 1, MU_RGB(0x527497));
    const mu_area_t icon = mu_rect(127, 194, 51, 36);
    const mu_area_t lens = mu_rect(144, 202, 20, 20);
    mu_triangle(&dc, 175, 206, 187, 199, 187, 225, MU_RGB(0x83ddc6));
    mu_rrect(&dc, &icon, 8, 0x9ce8d5, 0x70cbb6);
    mu_rrect(&dc, &lens, 10, 0x243950, 0x243950);
    mu_draw_text(&dc, 155 - mu_text_width(font, "Camera") / 2, 252, font, MU_RGB(0xf4f7fc), "Camera");
    mu_rrect(&dc, &settings_tile, 22, 0x22354d, 0x19283b);
    mu_rrect_border(&dc, &settings_tile, 22, 1, MU_RGB(0x527497));
    const mu_area_t control = mu_rect(374, 192, 52, 40);
    mu_rrect(&dc, &control, 8, 0xd4d5eb, 0xaaaac8);
    for (int row = 0; row < 3; ++row) {
        const int y = 202 + 10 * row;
        mu_hline(&dc, 384, 416, y, MU_RGB(0x37415a));
        const mu_area_t knob = mu_rect(row == 1 ? 405 : 392, y - 3, 6, 7);
        mu_fill(&dc, &knob, MU_RGB(0x37415a));
    }
    mu_draw_text(&dc, 400 - mu_text_width(font, "Settings") / 2, 252, font, MU_RGB(0xf4f7fc), "Settings");
    mu_rrect(&dc, &rss_tile, 22, 0x22354d, 0x19283b);
    mu_rrect_border(&dc, &rss_tile, 22, 1, MU_RGB(0x527497));
    const mu_area_t paper = mu_rect(623, 188, 44, 46);
    mu_rrect(&dc, &paper, 6, 0xf6c799, 0xcb8e62);
    for (int y = 201; y <= 224; y += 8) {
        mu_hline(&dc, 632, 658, y, MU_RGB(0x704b3f));
    }
    mu_draw_text(&dc, 645 - mu_text_width(font, "Zero Wire") / 2, 252, font, MU_RGB(0xf4f7fc), "Zero Wire");
    mu_rrect(&dc, &lock_button, 11, 0x23364f, 0x1a293e);
    mu_draw_text(&dc, 709 - mu_text_width(font, "Lock") / 2,
                 401 - mu_font_line_h(font) / 2, font, MU_RGB(0xf4f7fc), "Lock");
}

static void draw_back(const mu_dc_t *dc, mu_area_t box)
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
    draw_back(&dc, home_button(P4_UI_WIDTH, P4_UI_HEIGHT));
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
    show_page(0);
    atomic_store_explicit(&enabled, true, memory_order_release);
}

void p4_launcher_redraw(void)
{
    panel_ui_show(atomic_load(&settings_open) ? p4_settings_draw : draw_home);
}

unsigned p4_launcher_epoch(void)
{
    return atomic_load_explicit(&epoch, memory_order_acquire);
}

bool p4_launcher_can_auto_lock(void)
{
    return atomic_load(&enabled) && !(p4_launcher_epoch() & 1) &&
           !atomic_load(&settings_open) && !atomic_load(&rss_open);
}

bool p4_launcher_touch(p4_touch_sample_t sample)
{
    if (!atomic_load_explicit(&enabled, memory_order_acquire)) {
        return false;
    }
    p4_standby_note_activity();
    const unsigned page = p4_launcher_epoch();
    const bool camera = (page & 1) != 0;
    mu_area_t hitbox = camera_tile;
    int x = P4_UI_WIDTH - 1 - sample.y, y = sample.x;
    if (camera) {
        portENTER_CRITICAL(&button_lock);
        hitbox = live_button;
        portEXIT_CRITICAL(&button_lock);
        x = sample.x;
        y = sample.y;
    }

    static bool down, captured;
    static int start_x, start_y;
    static bool moved;
    const bool inside = mu_has_point(&hitbox, x, y);
    if (sample.pressed && !down) {
        captured = !camera || inside;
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
            } else if (rss_open) {
                if (p4_rss_click(start_x, start_y)) {
                    rss_open = false;
                    p4_rss_close();
                    show_page(page + 2);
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
            } else if (mu_has_point(&rss_tile, start_x, start_y)) {
                rss_open = true;
                p4_rss_open(font);
                ESP_LOGI("launcher", "Zero Wire opened");
            } else if (mu_has_point(&settings_tile, start_x, start_y)) {
                settings_open = true;
                panel_ui_show(p4_settings_draw);
                ESP_LOGI("launcher", "Settings opened");
            } else if (mu_has_point(&hitbox, start_x, start_y)) {
                show_page(page + 1);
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
    draw_back(&dc, box);
    portENTER_CRITICAL(&button_lock);
    live_button = to_panel(box, view);
    portEXIT_CRITICAL(&button_lock);
}
