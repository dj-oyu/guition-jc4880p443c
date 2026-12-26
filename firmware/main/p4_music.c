#include "p4_music.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_opus_dec.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "p4_speech.h"

/* A song arrives faster than it plays and is kept whole in PSRAM, so a busy link or a heavy
 * scene does not interrupt it. A task decodes it, and the ES8311 codec drives the amplifier
 * and the speaker on CN1. Codec, amplifier, and I2S are on only while a song plays
 * or p4_speech.c has something to say, which is added to the song. */
enum {
    SONG_SIZE = 4 * 1024 * 1024, /* over 5 minutes at 100 kbit/s; the rest of a longer song is dropped */
    SONG_AHEAD = 16 * 1024,      /* over a second: play from here on */
    RATE = 48000,                /* mono */
    OPUS_MAX = 1275,             /* bytes in a packet of one frame */
    SPEECH_SAMPLES = RATE / 50,  /* at once, without a song */
    PCM_SAMPLES = RATE * 60 / 1000, /* what the decoder may write at once */
    DMA_FRAMES = RATE / 50, DMA_BLOCKS = 5, /* 100 ms */
    STACK = 24 * 1024,           /* the library asks for 20 KB */
    PRIORITY = 7,                /* above drawing: 20 ms of sound take far less than 20 ms */
    LINK_MS = 200,               /* between reports while bytes arrive */
    GIVE_UP_MS = 10000,          /* without data in the middle of a song */
    BEAT_MS = 1000,              /* between reports otherwise */
    PIN_MCLK = 13, PIN_BCLK = 12, PIN_WS = 10, PIN_DATA = 9, PIN_AMPLIFIER = 11,
    CODEC_ADDRESS = 0x18,
    CODEC_VOLUME = 0x32,         /* in steps of 0.5 dB */
    CODEC_VOLUME_0DB = 0xbf,
    I2C_TIMEOUT_MS = 50,
    TRIES = 3,                   /* to turn the sound on: now and then the codec does not answer */
};

typedef enum { WAITING, PLAYING, OVER } state_t;

static const char *const tag = "music";

/* ES8311 as Espressif's esp_codec_dev sets it: slave, 16-bit I2S, 48 kHz from an MCLK of 256 times that. */
static const uint8_t codec_on[][2] = {
    { 0x0d, 0xfa }, { 0x44, 0x08 }, { 0x44, 0x08 }, /* the first write may fail in noise */
    { 0x01, 0x30 }, { 0x02, 0x00 }, { 0x03, 0x10 }, { 0x16, 0x24 }, { 0x04, 0x10 }, { 0x05, 0x00 },
    { 0x0b, 0x00 }, { 0x0c, 0x00 }, { 0x10, 0x1f }, { 0x11, 0x7f }, { 0x00, 0x80 }, { 0x01, 0x3f },
    { 0x13, 0x10 }, { 0x1b, 0x0a }, { 0x1c, 0x6a }, { 0x44, 0x08 },
    { 0x09, 0x0c }, { 0x0a, 0x0c }, { 0x06, 0x03 }, { 0x07, 0x00 }, { 0x08, 0xff },
    { CODEC_VOLUME, 0x00 }, { 0x17, 0xbf }, { 0x0e, 0x02 }, { 0x12, 0x00 }, { 0x14, 0x1a },
    { 0x0d, 0x01 }, { 0x15, 0x40 }, { 0x37, 0x08 }, { 0x45, 0x00 }, { 0x31, 0x00 },
};
static const uint8_t codec_off[][2] = {
    { CODEC_VOLUME, 0x00 }, { 0x17, 0x00 }, { 0x0e, 0xff }, { 0x12, 0x02 }, { 0x14, 0x00 }, { 0x0d, 0xfa },
    { 0x15, 0x00 }, { 0x02, 0x10 }, { 0x00, 0x00 }, { 0x00, 0x1f }, { 0x01, 0x30 }, { 0x01, 0x00 },
    { 0x45, 0x00 }, { 0x0d, 0xfc }, { 0x02, 0x00 },
};

static struct {
    uint32_t id; /* 0: none */
    size_t received, read;
    bool ended;  /* all of it has come */
    state_t state;
    uint32_t played; /* ms */
} song;                          /* under lock, like the bytes */
static uint8_t *bytes;           /* packets, each after its length in two bytes, low one first */
static SemaphoreHandle_t lock;
static TaskHandle_t player;
static _Atomic unsigned volume = 60;
static _Atomic bool muted;
static _Atomic bool resting;     /* the player waits; without a song, all is off */
static _Atomic bool flowing;     /* the DMA buffers should stay full */
static _Atomic unsigned late;    /* DMA buffers that went out empty while flowing */

/* player task */
static i2c_master_dev_handle_t codec;
static i2s_chan_handle_t output;
static bool powered;

static esp_err_t write_codec(const uint8_t (*pairs)[2], size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        ESP_RETURN_ON_ERROR(i2c_master_transmit(codec, pairs[i], 2, I2C_TIMEOUT_MS), tag, "ES8311 register 0x%02x",
                            pairs[i][0]);
    }
    return ESP_OK;
}

static esp_err_t write_volume(unsigned percent)
{
    const uint8_t pair[][2] = { { CODEC_VOLUME, percent ? CODEC_VOLUME_0DB - 100 + percent : 0 } };
    return write_codec(pair, 1);
}

static unsigned loudness(void)
{
    return atomic_load(&muted) ? 0 : atomic_load(&volume);
}

static bool IRAM_ATTR on_late(i2s_chan_handle_t handle, i2s_event_data_t *event, void *context)
{
    (void)handle, (void)event, (void)context;
    if (atomic_load(&flowing)) {
        atomic_fetch_add(&late, 1);
    }
    return false;
}

static esp_err_t start_output(void)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = DMA_BLOCKS;
    channel.dma_frame_num = DMA_FRAMES;
    channel.auto_clear = true;
    const i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = { .mclk = PIN_MCLK, .bclk = PIN_BCLK, .ws = PIN_WS, .dout = PIN_DATA, .din = I2S_GPIO_UNUSED },
    };
    const i2s_event_callbacks_t events = { .on_send_q_ovf = on_late };
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, &output, NULL), tag, "I2S channel");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(output, &config), tag, "I2S mode");
    ESP_RETURN_ON_ERROR(i2s_channel_register_event_callback(output, &events, NULL), tag, "I2S events");
    return i2s_channel_enable(output);
}

static void power_off(void)
{
    atomic_store(&flowing, false);
    gpio_set_level(PIN_AMPLIFIER, 0);
    if (codec) {
        write_codec(codec_off, sizeof(codec_off) / sizeof(*codec_off));
    }
    if (output) {
        i2s_channel_disable(output); /* not enabled after a failure: it only says so */
        i2s_del_channel(output);
        output = NULL;
    }
    powered = false;
}

static esp_err_t power_on(void)
{
    const gpio_config_t amplifier = { .pin_bit_mask = UINT64_C(1) << PIN_AMPLIFIER, .mode = GPIO_MODE_OUTPUT };
    const i2c_device_config_t device = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = CODEC_ADDRESS, .scl_speed_hz = 100000,
    };
    i2c_master_bus_handle_t bus; /* p4_touch.c made it */
    powered = true;
    gpio_set_level(PIN_AMPLIFIER, 0);
    esp_err_t err = gpio_config(&amplifier);
    if (err == ESP_OK && !codec) {
        err = i2c_master_get_bus_handle(I2C_NUM_1, &bus);
        if (err == ESP_OK) {
            err = i2c_master_bus_add_device(bus, &device, &codec);
        }
    }
    if (err == ESP_OK) {
        err = start_output(); /* the codec runs on its clock */
    }
    if (err == ESP_OK) {
        err = write_codec(codec_on, sizeof(codec_on) / sizeof(*codec_on));
    }
    if (err == ESP_OK) {
        gpio_set_level(PIN_AMPLIFIER, 1);
        vTaskDelay(pdMS_TO_TICKS(20)); /* silent until the amplifier is up */
        err = write_volume(loudness());
    }
    if (err != ESP_OK) {
        ESP_LOGE(tag, "No sound: %s", esp_err_to_name(err));
        power_off();
    }
    return err;
}

/* Turns the sound on, or brings its volume up to date. set: the volume that the codec has. */
static esp_err_t follow_volume(unsigned *set)
{
    const unsigned now = loudness();
    if (!powered) {
        *set = now;
        esp_err_t err = power_on();
        for (int i = 1; err != ESP_OK && i < TRIES; ++i) {
            vTaskDelay(pdMS_TO_TICKS(I2C_TIMEOUT_MS));
            err = power_on();
        }
        return err;
    }
    if (*set != now) {
        *set = now;
        write_volume(now);
    }
    return ESP_OK;
}

/* Copies the next packet of the song. Returns its size, or 0 when there is none now. */
static size_t next_packet(uint8_t *packet, uint32_t *id, state_t *state)
{
    size_t size = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    const size_t left = song.received - song.read;
    if (song.state == WAITING && song.id && (song.ended || left >= SONG_AHEAD)) {
        song.state = PLAYING;
    }
    if (song.state == PLAYING) {
        const uint8_t *const at = bytes + song.read;
        const size_t next = left >= 2 ? at[0] | at[1] << 8 : 0;
        if (left >= 2 && (!next || next > OPUS_MAX)) {
            ESP_LOGW(tag, "Not Opus packets at byte %u", (unsigned)song.read);
            song.state = OVER;
        } else if (left >= 2 && left >= 2 + next) {
            memcpy(packet, at + 2, next);
            song.read += 2 + next;
            size = next;
        } else {
            song.state = song.ended ? OVER : WAITING;
        }
    }
    *id = song.id;
    *state = song.state;
    xSemaphoreGive(lock);
    return size;
}

static void end_song(uint32_t id)
{
    xSemaphoreTake(lock, portMAX_DELAY);
    if (song.id == id) {
        song.state = OVER;
    }
    xSemaphoreGive(lock);
}

static void play(void *context)
{
    (void)context;
    static uint8_t packet[OPUS_MAX];
    int16_t *const pcm = heap_caps_malloc(PCM_SAMPLES * sizeof(*pcm), MALLOC_CAP_SPIRAM);
    esp_opus_dec_cfg_t config = ESP_OPUS_DEC_CONFIG_DEFAULT();
    config.sample_rate = RATE;
    config.channel = ESP_AUDIO_MONO;
    config.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_20_MS;
    void *decoder = NULL;
    uint32_t current = 0;
    unsigned set = 0, packets = 0, run = 0, waits = 0;
    int64_t spent = 0;
    bool spoke = false;
    for (;;) {
        uint32_t id;
        state_t state;
        const size_t size = next_packet(packet, &id, &state);
        if (id != current || (state == OVER && decoder)) { /* the last song is done */
            atomic_store(&flowing, false);
            if (decoder) {
                ESP_LOGI(tag, "song %" PRIu32 ": %u packets, decoded in %u us each, %u waits for data, %u late buffers",
                         current, packets, packets ? (unsigned)(spent / packets) : 0, waits, atomic_load(&late));
                esp_opus_dec_close(decoder);
                decoder = NULL;
            }
            current = id;
            packets = run = waits = 0;
            spent = 0;
            atomic_store(&late, 0);
        }
        if (!size) {
            atomic_store(&flowing, false);
            if (pcm && p4_speech_ready()) {
                if (follow_volume(&set) != ESP_OK) {
                    p4_speech_stop();
                    continue;
                }
                size_t written;
                memset(pcm, 0, SPEECH_SAMPLES * sizeof(*pcm));
                p4_speech_mix(pcm, SPEECH_SAMPLES);
                i2s_channel_write(output, pcm, SPEECH_SAMPLES * sizeof(*pcm), &written, 1000);
                spoke = true;
                continue;
            }
            if (state == WAITING && id && run) {
                ++waits; /* ran dry in the middle */
            }
            run = 0;
            if (powered && (state == OVER || !id) && !p4_speech_busy()) {
                if (id || spoke) {
                    vTaskDelay(pdMS_TO_TICKS(DMA_BLOCKS * 1000 * DMA_FRAMES / RATE)); /* the end is still in the buffers */
                }
                power_off();
                spoke = false;
            }
            atomic_store(&resting, true);
            if (!ulTaskNotifyTake(pdTRUE, powered ? pdMS_TO_TICKS(GIVE_UP_MS) : portMAX_DELAY) && id) {
                ESP_LOGW(tag, "The rest of the song does not come");
                end_song(id);
            }
            atomic_store(&resting, false);
            continue;
        }
        if (!decoder && (!pcm || esp_opus_dec_open(&config, sizeof(config), &decoder) != ESP_AUDIO_ERR_OK)) {
            ESP_LOGE(tag, "Not enough memory for the decoder");
            decoder = NULL;
            end_song(id);
            continue;
        }
        if (follow_volume(&set) != ESP_OK) {
            end_song(id);
            continue;
        }
        esp_audio_dec_in_raw_t in = { .buffer = packet, .len = size };
        esp_audio_dec_out_frame_t out = { .buffer = (uint8_t *)pcm, .len = PCM_SAMPLES * sizeof(*pcm) };
        esp_audio_dec_info_t info;
        const int64_t start = esp_timer_get_time();
        const esp_audio_err_t err = esp_opus_dec_decode(decoder, &in, &out, &info);
        spent += esp_timer_get_time() - start;
        ++packets;
        if (err != ESP_AUDIO_ERR_OK) {
            ESP_LOGW(tag, "Packet %u does not decode: %d", packets, err);
            continue;
        }
        size_t written;
        p4_speech_mix(pcm, out.decoded_size / sizeof(*pcm));
        i2s_channel_write(output, pcm, out.decoded_size, &written, 1000);
        if (++run == 2 * DMA_BLOCKS) {
            atomic_store(&flowing, true);
        }
        xSemaphoreTake(lock, portMAX_DELAY);
        if (song.id == id) {
            song.played += out.decoded_size / sizeof(*pcm) * 1000 / RATE;
        }
        xSemaphoreGive(lock);
    }
}

static bool prepare(void)
{
    if (player) {
        return true;
    }
    if (!lock) {
        lock = xSemaphoreCreateMutex();
    }
    if (!bytes) {
        bytes = heap_caps_malloc(SONG_SIZE, MALLOC_CAP_SPIRAM);
    }
    if (!lock || !bytes ||
        xTaskCreateWithCaps(play, "music", STACK, NULL, PRIORITY, &player, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(tag, "Not enough memory");
        player = NULL;
        return false;
    }
    return true;
}

void p4_music_take(const uint8_t *payload, size_t size)
{
    uint32_t head[2]; /* song, offset */
    if (size < sizeof(head) || !prepare()) {
        return;
    }
    memcpy(head, payload, sizeof(head));
    payload += sizeof(head);
    size -= sizeof(head);
    xSemaphoreTake(lock, portMAX_DELAY);
    if (head[0] != song.id && !head[1]) {
        memset(&song, 0, sizeof(song));
        song.id = head[0];
    }
    if (song.id && head[0] == song.id && head[1] == song.received && !song.ended) { /* else the sender goes back */
        if (size > SONG_SIZE - song.received) {
            ESP_LOGW(tag, "The song is too long");
            size = 0;
        }
        memcpy(bytes + song.received, payload, size);
        song.received += size;
        song.ended = !size;
    }
    xSemaphoreGive(lock);
    xTaskNotifyGive(player);
}

void p4_music_wake(void)
{
    if (prepare()) {
        xTaskNotifyGive(player);
    }
}

void p4_music_stop(void)
{
    p4_speech_stop();
    if (!player) {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    memset(&song, 0, sizeof(song));
    xSemaphoreGive(lock);
    do {
        xTaskNotifyGive(player);
        vTaskDelay(pdMS_TO_TICKS(10));
    } while (!atomic_load(&resting));
}

void p4_music_set_volume(unsigned percent)
{
    atomic_store(&volume, percent < 100 ? percent : 100);
}

unsigned p4_music_volume(void)
{
    return atomic_load(&volume);
}

void p4_music_mute(bool on)
{
    atomic_store(&muted, on);
}

bool p4_music_muted(void)
{
    return atomic_load(&muted);
}

int p4_music_report(char line[P4_MUSIC_LINE])
{
    static uint32_t told_id;
    static size_t told;
    static state_t told_state;
    static int64_t told_at;
    if (!player) {
        return 0;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const uint32_t id = song.id, played = song.played;
    const size_t received = song.received;
    const state_t state = song.state;
    xSemaphoreGive(lock);
    const int64_t now = esp_timer_get_time();
    const bool news = id != told_id || state != told_state;
    if (!id || (!news && now - told_at < (received != told ? LINK_MS : BEAT_MS) * 1000)) {
        return 0;
    }
    told_id = id;
    told = received;
    told_state = state;
    told_at = now;
    return snprintf(line, P4_MUSIC_LINE, "\nsvgmusic %" PRIu32 " %u %d %" PRIu32 "\n", id, (unsigned)received, state, played);
}
