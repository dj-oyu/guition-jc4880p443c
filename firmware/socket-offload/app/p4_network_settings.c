#include "p4_network_settings.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "offload_wire.h"
#include "p4_ascii_keyboard.h"
#include "p4_kana_keyboard.h"
#include "p4_sdio_socket.h"
#include "p4_text_entry.h"

enum input_field { NO_INPUT, SSID, PASSWORD, AUTH_KEY };
static const mu_area_t edit_box = { 270, 244, 474, 298 };
static const mu_area_t check_box = { 530, 244, 718, 298 };
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static enum input_field field;
static p4_ascii_layout_t mode;
static bool kana_available, kana_open;
static p4_kana_keyboard_t kana;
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

void p4_network_settings_init(void)
{
    kana_available = p4_kana_keyboard_init();
}

bool p4_network_kana_open(void)
{
    portENTER_CRITICAL(&lock);
    const bool open = kana_open;
    portEXIT_CRITICAL(&lock);
    return open;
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
    mode = P4_ASCII_LOWER;
    kana_open = false;
    used = 0;
    zero(entry, sizeof(entry));
    zero(ssid, sizeof(ssid));
    zero(&kana, sizeof(kana));
    portEXIT_CRITICAL(&lock);
}

static void draw_keyboard(const mu_dc_t *dc, mu_font_t font, enum input_field job,
                          p4_ascii_layout_t layout, const char *value,
                          const p4_kana_keyboard_t *japanese)
{
    const mu_area_t area = mu_rect(0, 78, 800, 402);
    mu_fill(dc, &area, MU_RGB(0xe7e8ee));
    text(dc, font, P4_ENTRY_TITLE_X, P4_ENTRY_TITLE_Y, job == SSID ? "Wi-Fi network name" :
         job == PASSWORD ? "Wi-Fi password (empty for open network)" : "Tailscale Auth Key");
    key(dc, font, p4_text_entry_action, job == SSID ? "Next" : "Apply");
    if (japanese) {
        p4_kana_keyboard_draw(japanese, dc, &p4_text_entry_default);
        return;
    }
    mu_font_t value_font = font;
    if (job == SSID && kana_available) {
        value_font = p4_kana_keyboard_font();
    }
    p4_text_entry_draw_text(dc, &p4_text_entry_default, value_font, value, true);
    p4_ascii_draw(dc, font, layout, job == SSID && kana_available);
}

void p4_network_settings_draw(const mu_dc_t *dc, mu_font_t font, bool tailnet)
{
    char display[OFFLOAD_AUTH_MAX + 1] = {0};
    static p4_kana_keyboard_t japanese;
    portENTER_CRITICAL(&lock);
    const enum input_field job = field;
    const p4_ascii_layout_t layout = mode;
    const bool japanese_open = kana_open;
    if (japanese_open) {
        japanese = kana;
    } else if (job == SSID) {
        memcpy(display, entry, used);
    } else if (job != NO_INPUT) {
        const size_t shown = used > 42 ? 42 : used;
        memset(display, '*', shown);
    }
    portEXIT_CRITICAL(&lock);
    if (job != NO_INPUT) {
        draw_keyboard(dc, font, job, layout, display, japanese_open ? &japanese : NULL);
        return;
    }
    const char *status = tailnet ? atomic_load(&auth_result) : atomic_load(&wifi_result);
    text(dc, font, 270, 116, tailnet ? "Tailscale" : "Wi-Fi");
    text(dc, font, 270, 174, status ? status : "Check current status");
    key(dc, font, edit_box, tailnet ? "Enter Auth Key" : "Join network");
    key(dc, font, check_box, "Check");
    text(dc, font, 270, 336, tailnet ? "Use a Tailscale auth key" : "2.4 GHz Wi-Fi");
}

static void next_to_password(void)
{
    memcpy(ssid, entry, used);
    ssid[used] = 0;
    zero(entry, sizeof(entry));
    used = 0;
    field = PASSWORD;
    mode = P4_ASCII_LOWER;
}

bool p4_network_kana_touch(int x, int y, bool pressed)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    const p4_kana_action_t action = kana_open ?
        p4_kana_keyboard_touch(&kana, x, y, pressed, now, sizeof(ssid) - 1) : P4_KANA_IDLE;
    if (action == P4_KANA_ABC) {
        used = kana.input.text_bytes;
        memcpy(entry, kana.input.text, used + 1);
        kana_open = false;
        zero(&kana, sizeof(kana));
    }
    portEXIT_CRITICAL(&lock);
    return action != P4_KANA_IDLE;
}

bool p4_network_backspace_hit(int x, int y)
{
    portENTER_CRITICAL(&lock);
    const bool hit = field != NO_INPUT && !kana_open &&
                     p4_ascii_hit(mode, false, x, y) == P4_ASCII_DELETE;
    portEXIT_CRITICAL(&lock);
    return hit;
}

static void check_status(bool tailnet)
{
    if (!p4_sdio_link_ready()) {
        const char *message = p4_sdio_link_retry() ? "Connecting to C6. Tap Check again." : "C6 unavailable";
        if (tailnet) atomic_store(&auth_result, message);
        else atomic_store(&wifi_result, message);
        return;
    }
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
    portENTER_CRITICAL(&lock);
    if (mu_has_point(&p4_text_entry_action, x, y)) {
        if (field != SSID) {
            portEXIT_CRITICAL(&lock);
            apply();
            return true;
        }
        if (kana_open) {
            sc_kb_commit(&kana.input);
            used = kana.input.text_bytes;
            memcpy(entry, kana.input.text, used + 1);
        }
        if (used) {
            kana_open = false;
            zero(&kana, sizeof(kana));
            next_to_password();
        }
        portEXIT_CRITICAL(&lock);
        return true;
    }
    if (kana_open) {
        portEXIT_CRITICAL(&lock);
        return false;
    }
    const int hit = p4_ascii_hit(mode, field == SSID && kana_available, x, y);
    if (hit == P4_ASCII_KANA) {
        p4_kana_keyboard_start(&kana, entry);
        kana_open = true;
        portEXIT_CRITICAL(&lock);
        return true;
    }
    const size_t limit = field == SSID ? 32 : field == PASSWORD ? 64 : OFFLOAD_AUTH_MAX;
    if (hit == P4_ASCII_SHIFT) {
        mode = mode == P4_ASCII_UPPER ? P4_ASCII_LOWER : P4_ASCII_UPPER;
    } else if (hit == P4_ASCII_SYMBOL) {
        mode = mode == P4_ASCII_SYMBOLS ? P4_ASCII_LOWER : P4_ASCII_SYMBOLS;
    } else if (hit == P4_ASCII_DELETE) {
        if (!used) {
            portEXIT_CRITICAL(&lock);
            return false;
        }
        do {
            --used;
        } while (used && ((unsigned char)entry[used] & 0xc0) == 0x80);
        entry[used] = 0;
    } else if (used < limit && ((hit > 0 && hit < P4_ASCII_SHIFT) || (hit == P4_ASCII_SPACE && field != AUTH_KEY))) {
        entry[used++] = hit == P4_ASCII_SPACE ? ' ' : (char)hit;
        entry[used] = 0;
    }
    portEXIT_CRITICAL(&lock);
    return hit != 0;
}
