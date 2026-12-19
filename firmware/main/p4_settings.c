#include "p4_settings.h"
#include "p4_standby.h"

#include <stdatomic.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "p4_music.h"
#include "p4_panel.h"

enum { DEFAULT_BRIGHTNESS = 100, MIN_BRIGHTNESS = 10, MAX_LEVEL = 100, LEVEL_STEP = 10 };
enum {
    DISPLAY, SOUND,
    POWER, ABOUT, SETTINGS_PANES
};

static const mu_area_t window = { 36, 26, 763, 453 };
static const mu_area_t close_box = { 49, 35, 82, 68 };
static const mu_area_t minus_box = { 271, 241, 337, 296 };
static const mu_area_t plus_box = { 665, 241, 731, 296 };
static const mu_area_t toggle_box = { 637, 322, 731, 368 };
static const mu_area_t sleep_box = { 270, 170, 466, 218 };
static const mu_area_t sooner_box = { 483, 258, 537, 302 };
static const mu_area_t later_box = { 669, 258, 723, 302 };
enum { DEEP_STEP_S = 30, DEEP_INITIAL = 4, DEEP_LIMIT = 60 };
static _Atomic uint8_t deep_steps = DEEP_INITIAL; /* standby becomes deep sleep after this many steps */

unsigned p4_settings_deep_sleep_seconds(void)
{
    return atomic_load(&deep_steps) * DEEP_STEP_S;
}

static const char *const panes[] = {
    [DISPLAY] = "Display", [SOUND] = "Sound",
    [POWER] = "Power", [ABOUT] = "About",
};
static mu_font_t font;
static _Atomic unsigned pane = DISPLAY;
static _Atomic unsigned brightness = DEFAULT_BRIGHTNESS;
static _Atomic bool save_failed;

static mu_area_t tab(unsigned index)
{
    return mu_rect(57, 100 + 48 * index, 158, 42);
}

static void fill(const mu_dc_t *dc, int x, int y, int width, int height, uint32_t color)
{
    const mu_area_t rect = mu_rect(x, y, width, height);
    mu_fill(dc, &rect, MU_RGB(color));
}

static void bevel(const mu_dc_t *dc, const mu_area_t *rect, uint32_t top, uint32_t bottom)
{
    mu_fill_vgrad(dc, rect, top, bottom);
    mu_border(dc, rect, 1, MU_RGB(0x555663), MU_SIDE_ALL);
    const mu_area_t inset = mu_rect(rect->x1 + 1, rect->y1 + 1, mu_w(rect) - 2, mu_h(rect) - 2);
    mu_border(dc, &inset, 1, MU_RGB(0xffffff), MU_SIDE_TOP | MU_SIDE_LEFT);
    mu_border(dc, &inset, 1, MU_RGB(0x898b97), MU_SIDE_BOTTOM | MU_SIDE_RIGHT);
}

static void button(const mu_dc_t *dc, const mu_area_t *rect, const char *caption, bool active)
{
    bevel(dc, rect, active ? 0xe4e3ff : 0xf9f9fa, active ? 0xa4a1d3 : 0xc0c2ca);
    int x = rect->x1 + (mu_w(rect) - mu_text_width(font, caption)) / 2;
    int y = rect->y1 + (mu_h(rect) - mu_font_line_h(font)) / 2;
    mu_draw_text(dc, x, y, font, MU_RGB(0x24253c), caption);
}

static void label(const mu_dc_t *dc, int x, int y, const char *text)
{
    mu_draw_text(dc, x, y, font, MU_RGB(0x222436), text);
}

/* A value in percent with its bar and buttons, and a switch below. */
static void level_pane(const mu_dc_t *dc, const char *name, unsigned level, unsigned least, const char *option, bool on)
{
    char value[10];
    snprintf(value, sizeof(value), "%u%%", level);
    label(dc, 270, 175, name);
    label(dc, 728 - mu_text_width(font, value), 175, value);
    const mu_area_t track = mu_rect(358, 252, 286, 33);
    bevel(dc, &track, 0xafb0bd, 0xe4e4eb);
    fill(dc, 362, 256, 278 * level / MAX_LEVEL, 25, 0x8888c3);
    button(dc, &minus_box, "-", level > least);
    button(dc, &plus_box, "+", level < MAX_LEVEL);
    label(dc, 270, 331, option);
    button(dc, &toggle_box, on ? "On" : "Off", on);
}

/* Returns the level after a click at x, y. */
static unsigned click_level(int x, int y, unsigned level, unsigned least)
{
    if (mu_has_point(&minus_box, x, y)) {
        return level < least + LEVEL_STEP ? least : level - LEVEL_STEP;
    }
    if (mu_has_point(&plus_box, x, y)) {
        return level > MAX_LEVEL - LEVEL_STEP ? MAX_LEVEL : level + LEVEL_STEP;
    }
    return level;
}

static void save_u8(const char *key, uint8_t value)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("settings", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, key, value);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    atomic_store(&save_failed, err != ESP_OK);
    if (err != ESP_OK) {
        ESP_LOGW("settings", "Preference save failed: %s", esp_err_to_name(err));
    }
}

void p4_settings_init(mu_font_t face)
{
    font = face;
    nvs_handle_t handle;
    uint8_t level = DEFAULT_BRIGHTNESS, steps = DEEP_INITIAL, flip = 0, volume = p4_music_volume(), mute = 0;
    if (nvs_open("settings", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, "brightness", &level);
        nvs_get_u8(handle, "lock_deep", &steps);
        nvs_get_u8(handle, "flip", &flip);
        nvs_get_u8(handle, "volume", &volume);
        nvs_get_u8(handle, "mute", &mute);
        nvs_close(handle);
    }
    if (level < MIN_BRIGHTNESS || level > DEFAULT_BRIGHTNESS) {
        level = DEFAULT_BRIGHTNESS;
    }
    atomic_store(&brightness, level);
    atomic_store(&deep_steps, steps && steps <= DEEP_LIMIT ? steps : DEEP_INITIAL);
    panel_set_brightness(level);
    panel_set_flipped(flip);
    p4_music_set_volume(volume);
    p4_music_mute(mute);
}

void p4_settings_draw(uint16_t *pixels)
{
    const mu_area_t full = mu_rect(0, 0, P4_UI_WIDTH, P4_UI_HEIGHT);
    const mu_dc_t dc = { .buf = pixels, .buf_area = full, .clip = full };
    mu_fill_vgrad(&dc, &full, 0x545871, 0x393c53);
    fill(&dc, 43, 34, 728, 428, 0x292b3a);
    bevel(&dc, &window, 0xe5e5e9, 0xc4c6cf);
    const mu_area_t title = mu_rect(38, 28, 724, 49);
    mu_fill_vgrad(&dc, &title, 0xececf0, 0xb8bac5);
    const char *caption = "Settings";
    int title_x = (P4_UI_WIDTH - mu_text_width(font, caption)) / 2;
    int title_right = P4_UI_WIDTH - title_x;
    for (int y = 39; y <= 64; y += 4) {
        mu_hline(&dc, 91, title_x - 15, y, MU_RGB(0x9698a6));
        mu_hline(&dc, title_right + 15, 747, y, MU_RGB(0x9698a6));
        mu_hline(&dc, 91, title_x - 15, y + 1, MU_RGB(0xf7f7f9));
        mu_hline(&dc, title_right + 15, 747, y + 1, MU_RGB(0xf7f7f9));
    }
    label(&dc, title_x, 33, caption);
    bevel(&dc, &close_box, 0xf5f5f6, 0xb8bac7);
    const mu_area_t close_mark = mu_rect(59, 45, 14, 14);
    mu_border(&dc, &close_mark, 1, MU_RGB(0x474958), MU_SIDE_ALL);

    const mu_area_t content = mu_rect(234, 96, 515, 340);
    bevel(&dc, &content, 0xfdfdfe, 0xf0f0f4);
    const unsigned selected = atomic_load(&pane);
    for (unsigned i = 0; i < SETTINGS_PANES; ++i) {
        const mu_area_t item = tab(i);
        button(&dc, &item, panes[i], i == selected);
    }

    if (selected == DISPLAY) {
        label(&dc, 270, 116, "Display");
        level_pane(&dc, "Brightness", atomic_load(&brightness), MIN_BRIGHTNESS, "Upside down", panel_flipped());
    } else if (selected == SOUND) {
        label(&dc, 270, 116, "Sound");
        level_pane(&dc, "Volume", p4_music_volume(), 0, "Mute", p4_music_muted());
    } else if (selected == POWER) {
        const unsigned seconds = p4_settings_deep_sleep_seconds(), steps = seconds / DEEP_STEP_S;
        char value[16];
        snprintf(value, sizeof(value), "%u:%02u", seconds / 60, seconds % 60);
        label(&dc, 270, 116, "Power");
        button(&dc, &sleep_box, "Sleep now", true);
        label(&dc, 270, 264, "Deep sleep after");
        label(&dc, 604 - mu_text_width(font, value) / 2, 264, value);
        button(&dc, &sooner_box, "-", steps > 1);
        button(&dc, &later_box, "+", steps < DEEP_LIMIT);
        const char *result = p4_standby_status();
        if (result) {
            label(&dc, 270, 321, result);
        }
    } else {
        char version[48];
        snprintf(version, sizeof(version), "ESP-IDF %.28s", esp_get_idf_version());
        label(&dc, 270, 116, "GUITION JC4880P443C");
        label(&dc, 270, 179, "ESP32-P4");
        label(&dc, 270, 231, "Display 800 x 480");
        label(&dc, 270, 283, version);
    }
    if (atomic_load(&save_failed)) {
        mu_draw_text(&dc, 270, 381, font, MU_RGB(0x8e3737), "Settings could not be saved");
    }
}

bool p4_settings_close_hit(int x, int y)
{
    const mu_area_t hit = mu_rect(39, 27, 54, 50);
    return mu_has_point(&hit, x, y);
}

bool p4_settings_click(int x, int y)
{
    const unsigned selected = atomic_load(&pane);
    for (unsigned i = 0; i < SETTINGS_PANES; ++i) {
        const mu_area_t item = tab(i);
        if (mu_has_point(&item, x, y)) {
            return atomic_exchange(&pane, i) != i;
        }
    }
    if (selected == POWER) {
        uint8_t steps = atomic_load(&deep_steps);
        if (mu_has_point(&sleep_box, x, y)) {
            p4_standby_request();
            return false;
        }
        if (mu_has_point(&sooner_box, x, y) && steps > 1) {
            --steps;
        } else if (mu_has_point(&later_box, x, y) && steps < DEEP_LIMIT) {
            ++steps;
        } else {
            return false;
        }
        atomic_store(&deep_steps, steps);
        save_u8("lock_deep", steps);
        return true;
    }
    const bool toggled = mu_has_point(&toggle_box, x, y);
    if (selected == DISPLAY) {
        if (toggled) {
            panel_set_flipped(!panel_flipped());
            save_u8("flip", panel_flipped());
            return true;
        }
        const unsigned before = atomic_load(&brightness), level = click_level(x, y, before, MIN_BRIGHTNESS);
        if (level == before) {
            return false;
        }
        panel_set_brightness(level);
        atomic_store(&brightness, level);
        save_u8("brightness", level);
        return true;
    }
    if (selected == SOUND) {
        if (toggled) {
            p4_music_mute(!p4_music_muted());
            save_u8("mute", p4_music_muted());
            return true;
        }
        const unsigned before = p4_music_volume(), level = click_level(x, y, before, 0);
        if (level == before) {
            return false;
        }
        p4_music_set_volume(level);
        save_u8("volume", level);
        return true;
    }
    return false;
}
