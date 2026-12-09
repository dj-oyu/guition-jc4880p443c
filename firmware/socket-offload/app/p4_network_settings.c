#include "p4_network_settings.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "offload_wire.h"
#include "p4_sdio_socket.h"

enum input_field { NO_INPUT, SSID, PASSWORD, AUTH_KEY };
enum keyboard_mode { LOWER, UPPER, SYMBOLS };
enum { KEY_X = 70, KEY_Y = 187, KEY_W = 64, KEY_H = 49, KEY_GAP = 4 };
static const mu_area_t edit_box = { 270, 244, 474, 298 };
static const mu_area_t check_box = { 530, 244, 718, 298 };
static const char *const lower[] = { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const char *const upper[] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
static const char *const symbols[] = { "!\"#$%&'()*", "+,-./:;<=>", "?@[\\]^_`{|", "}~" };
static const char *const controls[] = { "Cancel", "Shift", "#+=", "Space", "Delete", "Apply" };
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static enum input_field field;
static enum keyboard_mode mode;
static unsigned used;
static char entry[OFFLOAD_AUTH_MAX + 1];
static char ssid[33];
static _Atomic(const char *) wifi_result, auth_result;

static void zero(void *p, size_t length)
{
    volatile char *bytes = p;
    while (length--) {
        *bytes++ = 0;
    }
}

static void text(const mu_dc_t *dc, mu_font_t font, int x, int y, const char *s)
{
    mu_draw_text(dc, x, y, font, MU_RGB(0x222436), s);
}

static void key(const mu_dc_t *dc, mu_font_t font, mu_area_t box, const char *caption)
{
    mu_fill_vgrad(dc, &box, 0xfafafd, 0xbfc1cb);
    mu_border(dc, &box, 1, MU_RGB(0x56596b), MU_SIDE_ALL);
    mu_hline(dc, box.x1 + 1, box.x2 - 1, box.y1 + 1, MU_RGB(0xffffff));
    text(dc, font, box.x1 + (mu_w(&box) - mu_text_width(font, caption)) / 2,
         box.y1 + (mu_h(&box) - mu_font_line_h(font)) / 2, caption);
}

static mu_area_t letter_box(int row, int index)
{
    return mu_rect(KEY_X + index * (KEY_W + KEY_GAP), KEY_Y + row * KEY_H, KEY_W, KEY_H - KEY_GAP);
}

static mu_area_t control_box(int index)
{
    return mu_rect(KEY_X + index * 112, KEY_Y + 4 * KEY_H, 108, KEY_H - KEY_GAP);
}

static const char *const *rows(enum keyboard_mode layout)
{
    return layout == SYMBOLS ? symbols : layout == UPPER ? upper : lower;
}

bool p4_network_keyboard_open(void)
{
    portENTER_CRITICAL(&lock);
    const bool open = field != NO_INPUT;
    portEXIT_CRITICAL(&lock);
    return open;
}

void p4_network_settings_cancel(void)
{
    portENTER_CRITICAL(&lock);
    field = NO_INPUT;
    mode = LOWER;
    used = 0;
    zero(entry, sizeof(entry));
    zero(ssid, sizeof(ssid));
    portEXIT_CRITICAL(&lock);
}

static void draw_keyboard(const mu_dc_t *dc, mu_font_t font, enum input_field job,
                          enum keyboard_mode layout, const char *value)
{
    const mu_area_t area = mu_rect(47, 91, 706, 351);
    mu_fill_vgrad(dc, &area, 0xe7e8ee, 0xc9cbd7);
    const mu_area_t input = mu_rect(70, 133, 660, 42);
    mu_fill(dc, &input, MU_RGB(0xfefefe));
    mu_border(dc, &input, 1, MU_RGB(0x787b8a), MU_SIDE_ALL);
    text(dc, font, 72, 93, job == SSID ? "Wi-Fi network name" :
                          job == PASSWORD ? "Wi-Fi password (empty for open network)" : "Tailscale Auth Key");
    const char *tail = value;
    while (*tail && mu_text_width(font, tail) > 630) {
        ++tail;
    }
    text(dc, font, 82, 132, tail);
    const char *const *layout_rows = rows(layout);
    for (int row = 0; row < 4; ++row) {
        for (int i = 0; layout_rows[row][i]; ++i) {
            char caption[2] = { layout_rows[row][i], 0 };
            key(dc, font, letter_box(row, i), caption);
        }
    }
    for (int i = 0; i < 6; ++i) {
        const char *caption = i == 5 && job == SSID ? "Next" : controls[i];
        key(dc, font, control_box(i), caption);
    }
}

void p4_network_settings_draw(const mu_dc_t *dc, mu_font_t font, bool tailnet)
{
    char display[OFFLOAD_AUTH_MAX + 1] = {0};
    portENTER_CRITICAL(&lock);
    const enum input_field job = field;
    const enum keyboard_mode layout = mode;
    if (job == SSID) {
        memcpy(display, entry, used);
    } else if (job != NO_INPUT) {
        const size_t shown = used > 42 ? 42 : used;
        memset(display, '*', shown);
    }
    portEXIT_CRITICAL(&lock);
    if (job != NO_INPUT) {
        draw_keyboard(dc, font, job, layout, display);
        return;
    }
    const char *status = tailnet ? atomic_load(&auth_result) : atomic_load(&wifi_result);
    text(dc, font, 270, 116, tailnet ? "Tailscale" : "Wi-Fi");
    text(dc, font, 270, 174, status ? status : "Check current status");
    key(dc, font, edit_box, tailnet ? "Enter Auth Key" : "Join network");
    key(dc, font, check_box, "Check");
    text(dc, font, 270, 336, tailnet ? "Use a Tailscale auth key" : "2.4 GHz Wi-Fi");
}

static void check_status(bool tailnet)
{
    const int status = p4_sdio_configure(tailnet ? OFFLOAD_AUTH_STATUS : OFFLOAD_WIFI_STATUS, NULL, 0);
    const char *message;
    switch (status) {
    case OFFLOAD_CONFIG_CONNECTED: message = "Connected"; break;
    case OFFLOAD_CONFIG_FAILED: message = "Wi-Fi change failed"; break;
    case OFFLOAD_CONFIG_WORKING: message = "Connecting..."; break;
    case OFFLOAD_CONFIG_KEY_NEEDED: message = "Auth Key required"; break;
    case OFFLOAD_CONFIG_IDLE: message = "Disconnected"; break;
    default: message = "C6 unavailable"; break;
    }
    if (tailnet) {
        atomic_store(&auth_result, message);
    } else {
        atomic_store(&wifi_result, message);
    }
}

static void apply(void)
{
    offload_wifi_config_t wifi = {0};
    char secret[OFFLOAD_AUTH_MAX + 1] = {0};
    portENTER_CRITICAL(&lock);
    const bool tailnet = field == AUTH_KEY;
    const size_t length = used;
    if (tailnet) {
        memcpy(secret, entry, length);
    } else {
        memcpy(wifi.ssid, ssid, sizeof(ssid));
        memcpy(wifi.password, entry, length);
    }
    portEXIT_CRITICAL(&lock);
    const int status = p4_sdio_configure(tailnet ? OFFLOAD_AUTH_KEY : OFFLOAD_WIFI_CONFIG,
                                         tailnet ? (const void *)secret : &wifi,
                                         tailnet ? length : sizeof(wifi));
    zero(secret, sizeof(secret));
    zero(&wifi, sizeof(wifi));
    p4_network_settings_cancel();
    const char *message = status == 0 ? "Submitted. Tap Check." :
                          status == -EINVAL ? "Check the input and retry" :
                          status == -EALREADY ? "Already connected" :
                          status == -EAGAIN ? "Tailscale is not ready for a key" :
                          status == -EBUSY ? "Request already in progress" : "C6 unavailable";
    if (tailnet) {
        atomic_store(&auth_result, message);
    } else {
        atomic_store(&wifi_result, message);
    }
}

bool p4_network_settings_click(int x, int y, bool tailnet)
{
    if (!p4_network_keyboard_open()) {
        if (mu_has_point(&check_box, x, y)) {
            check_status(tailnet);
            return true;
        }
        if (!mu_has_point(&edit_box, x, y)) {
            return false;
        }
        portENTER_CRITICAL(&lock);
        field = tailnet ? AUTH_KEY : SSID;
        portEXIT_CRITICAL(&lock);
        return true;
    }
    for (int i = 0; i < 6; ++i) {
        const mu_area_t rect = control_box(i);
        if (!mu_has_point(&rect, x, y)) {
            continue;
        }
        if (i == 0) {
            p4_network_settings_cancel();
            return true;
        }
        if (i == 5 && field != SSID) {
            apply();
            return true;
        }
        portENTER_CRITICAL(&lock);
        const size_t limit = field == SSID ? 32 : field == PASSWORD ? 64 : OFFLOAD_AUTH_MAX;
        if (i == 1) {
            mode = mode == UPPER ? LOWER : UPPER;
        } else if (i == 2) {
            mode = mode == SYMBOLS ? LOWER : SYMBOLS;
        } else if (i == 3 && used < limit && field != AUTH_KEY) {
            entry[used++] = ' ';
        } else if (i == 4 && used) {
            entry[--used] = 0;
        } else if (i == 5 && used) {
            memcpy(ssid, entry, used);
            zero(entry, sizeof(entry));
            used = 0;
            field = PASSWORD;
            mode = LOWER;
        }
        portEXIT_CRITICAL(&lock);
        return true;
    }
    const char *const *layout = rows(mode);
    for (int row = 0; row < 4; ++row) {
        for (int i = 0; layout[row][i]; ++i) {
            const mu_area_t rect = letter_box(row, i);
            if (!mu_has_point(&rect, x, y)) {
                continue;
            }
            portENTER_CRITICAL(&lock);
            const size_t limit = field == SSID ? 32 : field == PASSWORD ? 64 : OFFLOAD_AUTH_MAX;
            if (used < limit) {
                entry[used++] = layout[row][i];
            }
            portEXIT_CRITICAL(&lock);
            return true;
        }
    }
    return false;
}
