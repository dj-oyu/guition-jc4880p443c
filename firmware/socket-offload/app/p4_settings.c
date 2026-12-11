#include "p4_settings.h"
#include "p4_standby.h"
#include "p4_network_settings.h"
#include "p4_pc_setup.h"

#include <stdatomic.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_system.h"
#include "nvs.h"
#include "p4_panel.h"

enum { DEFAULT_BRIGHTNESS = 100, MIN_BRIGHTNESS = 10, BRIGHTNESS_STEP = 10 };
enum {
    DISPLAY,
#ifndef GUITION_NO_C6
    CAMERA, WIFI, TAILNET,
#endif
    PC_SETUP, POWER, ABOUT, SETTINGS_PANES
};

static const mu_area_t window = { 36, 26, 763, 453 };
static const mu_area_t close_box = { 49, 35, 82, 68 };
static const mu_area_t minus_box = { 271, 241, 337, 296 };
static const mu_area_t plus_box = { 665, 241, 731, 296 };
#ifndef GUITION_NO_C6
static const mu_area_t hud_control = { 608, 190, 731, 242 };
#endif
static const mu_area_t usb_setup = { 270, 224, 466, 272 };
static const struct {
    const char *key, *caption;
    uint8_t initial, step, limit;
    int y;
} power_rows[] = {
    { "lock_idle", "Lock after idle", 4, 15, 40, 170 },
    { "lock_deep", "Deep sleep after lock", 4, 30, 60, 244 },
};
static _Atomic uint8_t power_values[] = { 4, 4 };

unsigned p4_settings_power_seconds(bool deep)
{
    return atomic_load(&power_values[deep]) * power_rows[deep].step;
}

static mu_area_t power_adjust(unsigned row, bool increase)
{
    return mu_rect(increase ? 669 : 483, power_rows[row].y - 6, 55, 45);
}
static const char *const panes[] = {
    [DISPLAY] = "Display",
#ifndef GUITION_NO_C6
    [CAMERA] = "Camera", [WIFI] = "Wi-Fi", [TAILNET] = "Tailscale",
#endif
    [PC_SETUP] = "PC Setup", [POWER] = "Power", [ABOUT] = "About",
};
static mu_font_t font;
static _Atomic unsigned pane = DISPLAY;
static _Atomic unsigned brightness = DEFAULT_BRIGHTNESS;
static _Atomic bool camera_hud, save_failed;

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
    uint8_t level = DEFAULT_BRIGHTNESS, hud = 0;
    if (nvs_open("settings", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, "brightness", &level);
        nvs_get_u8(handle, "camera_hud", &hud);
        for (unsigned i = 0; i < sizeof(power_rows) / sizeof(power_rows[0]); ++i) {
            uint8_t value = power_rows[i].initial;
            if (nvs_get_u8(handle, power_rows[i].key, &value) == ESP_OK &&
                value && value <= power_rows[i].limit) {
                atomic_store(&power_values[i], value);
            }
        }
        nvs_close(handle);
    }
    if (level < MIN_BRIGHTNESS || level > DEFAULT_BRIGHTNESS) {
        level = DEFAULT_BRIGHTNESS;
    }
    atomic_store(&brightness, level);
    atomic_store(&camera_hud, hud != 0);
    panel_set_brightness(level);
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
    const char *caption = "System Settings";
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
        const unsigned level = atomic_load(&brightness);
        char value[10];
        snprintf(value, sizeof(value), "%u%%", level);
        label(&dc, 270, 116, "Display");
        label(&dc, 270, 175, "Brightness");
        label(&dc, 728 - mu_text_width(font, value), 175, value);
        const mu_area_t track = mu_rect(358, 252, 286, 33);
        bevel(&dc, &track, 0xafb0bd, 0xe4e4eb);
        fill(&dc, 362, 256, 278 * level / 100, 25, 0x8888c3);
        button(&dc, &minus_box, "-", level > MIN_BRIGHTNESS);
        button(&dc, &plus_box, "+", level < DEFAULT_BRIGHTNESS);
#ifndef GUITION_NO_C6
    } else if (selected == CAMERA) {
        label(&dc, 270, 116, "Camera");
        label(&dc, 270, 196, "Show bandwidth and FPS");
        const bool on = p4_settings_camera_hud();
        button(&dc, &hud_control, on ? "On" : "Off", on);
        label(&dc, 270, 266, "Applies when Camera opens");
    } else if (selected == WIFI || selected == TAILNET) {
        p4_network_settings_draw(&dc, font, selected == TAILNET);
#endif
    } else if (selected == PC_SETUP) {
        label(&dc, 270, 116, "PC Setup");
        label(&dc, 270, 175, p4_pc_setup_status());
        if (!p4_pc_setup_busy()) {
            button(&dc, &usb_setup, "Enable USB setup", true);
        }
    } else if (selected == POWER) {
        label(&dc, 270, 116, "Power");
        for (unsigned i = 0; i < sizeof(power_rows) / sizeof(power_rows[0]); ++i) {
            char value[16];
            const unsigned steps = atomic_load(&power_values[i]);
            const unsigned seconds = steps * power_rows[i].step;
            snprintf(value, sizeof(value), "%u:%02u", seconds / 60, seconds % 60);
            label(&dc, 270, power_rows[i].y, power_rows[i].caption);
            label(&dc, 604 - mu_text_width(font, value) / 2, power_rows[i].y, value);
            const mu_area_t less = power_adjust(i, false), more = power_adjust(i, true);
            button(&dc, &less, "-", steps > 1);
            button(&dc, &more, "+", steps < power_rows[i].limit);
        }
        const char *result = p4_standby_status();
        if (result) {
            label(&dc, 270, 321, result);
        }
    } else {
        char version[48];
        snprintf(version, sizeof(version), "ESP-IDF %.28s", esp_get_idf_version());
        label(&dc, 270, 116, "GUITION JC4880P443C");
#ifdef GUITION_NO_C6
        label(&dc, 270, 179, "ESP32-P4");
#else
        label(&dc, 270, 179, "ESP32-P4 + ESP32-C6");
#endif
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
    if (!mu_has_point(&hit, x, y) || p4_pc_setup_busy()) {
        return false;
    }
#ifndef GUITION_NO_C6
    p4_network_settings_cancel();
#endif
    return true;
}

bool p4_settings_click(int x, int y)
{
    if (p4_pc_setup_busy()) {
        return false;
    }
    const unsigned selected = atomic_load(&pane);
#ifndef GUITION_NO_C6
    if (p4_network_keyboard_open()) {
        return p4_network_settings_click(x, y, selected == TAILNET);
    }
#endif
    for (unsigned i = 0; i < SETTINGS_PANES; ++i) {
        const mu_area_t item = tab(i);
        if (mu_has_point(&item, x, y)) {
            return atomic_exchange(&pane, i) != i;
        }
    }
#ifndef GUITION_NO_C6
    if (selected == WIFI || selected == TAILNET) {
        return p4_network_settings_click(x, y, selected == TAILNET);
    }
#endif
    if (selected == PC_SETUP && mu_has_point(&usb_setup, x, y)) {
        p4_pc_setup_start();
        return true;
    }
    if (selected == POWER) {
        for (unsigned i = 0; i < sizeof(power_rows) / sizeof(power_rows[0]); ++i) {
            const mu_area_t less = power_adjust(i, false), more = power_adjust(i, true);
            uint8_t value = atomic_load(&power_values[i]);
            if (mu_has_point(&less, x, y) && value > 1) {
                --value;
            } else if (mu_has_point(&more, x, y) && value < power_rows[i].limit) {
                ++value;
            } else {
                continue;
            }
            atomic_store(&power_values[i], value);
            save_u8(power_rows[i].key, value);
            return true;
        }
        return false;
    }
#ifndef GUITION_NO_C6
    if (selected == CAMERA && mu_has_point(&hud_control, x, y)) {
        const bool on = !p4_settings_camera_hud();
        atomic_store(&camera_hud, on);
        save_u8("camera_hud", on);
        return true;
    }
#endif
    if (selected == DISPLAY) {
        unsigned level = atomic_load(&brightness);
        if (mu_has_point(&minus_box, x, y) && level > MIN_BRIGHTNESS) {
            level = level < MIN_BRIGHTNESS + BRIGHTNESS_STEP ? MIN_BRIGHTNESS : level - BRIGHTNESS_STEP;
        } else if (mu_has_point(&plus_box, x, y) && level < DEFAULT_BRIGHTNESS) {
            level = level > DEFAULT_BRIGHTNESS - BRIGHTNESS_STEP ? DEFAULT_BRIGHTNESS : level + BRIGHTNESS_STEP;
        } else {
            return false;
        }
        panel_set_brightness(level);
        atomic_store(&brightness, level);
        save_u8("brightness", level);
        return true;
    }
    return false;
}

bool p4_settings_camera_hud(void)
{
    return atomic_load(&camera_hud);
}
