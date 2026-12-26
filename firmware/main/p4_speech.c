#include "p4_speech.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mame_tts.h"
#include "p4_music.h"

/* StackChan sends only the text. A task turns it into sound at 24 kHz, a few times faster than it is
 * heard, and keeps up to two seconds ahead in PSRAM, so a heavy picture does not interrupt it. With
 * enough of it ahead, pictures go first: a page that is turned as a sentence begins must not wait
 * until the whole sentence is computed. The
 * player of p4_music.c takes it from there, makes it 48 kHz and adds it to the song. */
enum {
    RING = 1 << 16,              /* samples in PSRAM, a power of two; 2.7 s */
    AHEAD = MAME_TTS_SAMPLE_RATE * 150 / 1000, /* before the first sound: longer than the next piece takes */
    TEXTS = 8,                   /* waiting */
    TEXT_MAX = 2000,             /* bytes */
    HEAD = 8,                    /* number, voice, semitones, percent of the speed, 0 */
    STACK = 12 * 1024,           /* the library asks for 10 KB */
    PRIORITY = 4,                /* above the drawing helper and the video decoder: sound must not wait */
    PRIORITY_AHEAD = 2,          /* below them, from ENOUGH until less than LOW is left */
    ENOUGH = MAME_TTS_SAMPLE_RATE * 500 / 1000,
    LOW = MAME_TTS_SAMPLE_RATE * 300 / 1000,
    CORE = 0,                    /* the panel task is on the other one */
    BEAT_MS = 1000,
    FULL = 1 << 15, QUIET = FULL / 4, /* loudness of the song, alone and under speech */
    FADE = FULL / (48000 / 20),  /* a sample; 50 ms from one to the other */
};

typedef struct {
    uint32_t number, round;
    mame_tts_options_t options;
    char *text;
} item_t;

static const char *const tag = "speech";
static SemaphoreHandle_t lock;
static QueueHandle_t texts;
static _Atomic(TaskHandle_t) maker;
static mame_tts_t *_Atomic engine;
static int16_t *ring;
static struct {
    uint32_t head, tail;         /* samples written and taken */
    uint32_t round;              /* goes up when everything is forgotten */
    bool started;                /* being heard */
    bool sounding;               /* the text that is computed has made its first sound */
    bool making;
} sound;                         /* under lock, like the ring */
static _Atomic unsigned pending; /* texts not yet computed */
static _Atomic unsigned gaps;    /* times the sound ran out in the middle of a text */
static _Atomic uint32_t last;    /* number of the text that came last */

/* Called by the maker, and by the player: the maker may not get to run when it is below the drawing. */
static void hurry(uint32_t have)
{
    const TaskHandle_t task = atomic_load(&maker);
    const UBaseType_t priority = have < LOW ? PRIORITY : PRIORITY_AHEAD;
    if (task && (have < LOW || have >= ENOUGH) && uxTaskPriorityGet(task) != priority) {
        vTaskPrioritySet(task, priority);
    }
}

static bool take_samples(void *user, const int16_t *pcm, size_t count)
{
    const uint32_t round = *(const uint32_t *)user;
    for (;;) {
        xSemaphoreTake(lock, portMAX_DELAY);
        const bool go = sound.round == round, room = RING - (sound.head - sound.tail) >= count;
        const bool quiet = !sound.started;
        if (go && room) {
            for (size_t i = 0; i < count; ++i) {
                ring[sound.head++ & (RING - 1)] = pcm[i];
            }
            sound.sounding = true;
        }
        const uint32_t have = sound.head - sound.tail;
        xSemaphoreGive(lock);
        if (!go) {
            return false;
        }
        if (room) {
            if (quiet && p4_speech_ready()) {
                p4_music_wake();
            }
            hurry(have);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static mame_tts_t *open_engine(void)
{
    /* The models are read where they are: the program runs from PSRAM (CONFIG_SPIRAM_XIP_FROM_PSRAM). */
    mame_tts_config_t config = MAME_TTS_CONFIG_DEFAULT();
    config.models_in_flash = true;
    mame_tts_t *tts;
    const int64_t start = esp_timer_get_time();
    const mame_tts_err_t err = mame_tts_create(&config, &tts);
    if (err != MAME_TTS_OK) {
        ESP_LOGE(tag, "No speech: %s", mame_tts_error_name(err));
        return NULL;
    }
    mame_tts_add_word(tts, "Wi-Fi", "ワ'イファイ");
    ESP_LOGI(tag, "%s, ready in %u ms", mame_tts_kernel_name(), (unsigned)((esp_timer_get_time() - start) / 1000));
    return tts;
}

static void make(void *context)
{
    (void)context;
    atomic_store(&maker, xTaskGetCurrentTaskHandle());
    for (;;) {
        item_t item;
        xQueueReceive(texts, &item, portMAX_DELAY);
        if (!engine) {
            atomic_store(&engine, open_engine());
        }
        xSemaphoreTake(lock, portMAX_DELAY);
        const bool go = engine && item.round == sound.round;
        sound.making = go;
        sound.sounding = false;
        const uint32_t have = sound.head - sound.tail;
        xSemaphoreGive(lock);
        hurry(have);
        if (go) {
            const unsigned before = atomic_load(&gaps);
            const mame_tts_err_t err = mame_tts_speak(engine, item.text, &item.options, take_samples, &item.round);
            mame_tts_stats_t s;
            mame_tts_get_stats(engine, &s);
            const unsigned ms = s.samples / (MAME_TTS_SAMPLE_RATE / 1000);
            ESP_LOGI(tag, "text %" PRIu32 ": %s, %u ms of sound in %u ms (text %u, encoder %u, decoder %u, vocoder %u), first after %u, "
                     "%u gaps, %u bytes, %u of stack and %u of internal memory left", item.number, mame_tts_error_name(err), ms,
                     (unsigned)((s.total_us - s.write_us) / 1000), (unsigned)(s.text_us / 1000), (unsigned)(s.encoder_us / 1000),
                     (unsigned)(s.decoder_us / 1000), (unsigned)(s.vocoder_us / 1000), (unsigned)(s.first_audio_us / 1000),
                     atomic_load(&gaps) - before, (unsigned)s.memory_peak, (unsigned)uxTaskGetStackHighWaterMark(NULL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
        }
        heap_caps_free(item.text);
        xSemaphoreTake(lock, portMAX_DELAY);
        sound.making = false;
        xSemaphoreGive(lock);
        atomic_fetch_sub(&pending, 1);
        p4_music_wake(); /* a short text, or nothing more to wait for */
    }
}

static bool prepare(void)
{
    static bool ready;
    if (ready) {
        return true;
    }
    if (!lock) {
        lock = xSemaphoreCreateMutex();
    }
    if (!texts) {
        texts = xQueueCreate(TEXTS, sizeof(item_t));
    }
    if (!ring) {
        ring = heap_caps_malloc(RING * sizeof(*ring), MALLOC_CAP_SPIRAM);
    }
    ready = lock && texts && ring && xTaskCreatePinnedToCoreWithCaps(make, "speech", STACK, NULL, PRIORITY, NULL, CORE,
                                                                     MALLOC_CAP_SPIRAM) == pdPASS;
    if (!ready) {
        ESP_LOGE(tag, "Not enough memory");
    }
    return ready;
}

static void forget(void)
{
    if (!ring) {
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    ++sound.round; /* the texts in the queue are of an older one */
    sound.tail = sound.head;
    sound.started = false;
    xSemaphoreGive(lock);
    hurry(0); /* to the end of the text that is being computed */
    if (engine) {
        mame_tts_stop(engine);
    }
}

void p4_speech_stop(void)
{
    forget();
    while (atomic_load(&pending)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void p4_speech_take(const uint8_t *payload, size_t size)
{
    uint32_t number;
    if (size < sizeof(number)) {
        return;
    }
    memcpy(&number, payload, sizeof(number));
    if (!number) {
        forget();
        return;
    }
    if (size <= HEAD || size - HEAD > TEXT_MAX || number == atomic_load(&last) || !prepare()) {
        return; /* the same number: the sender did not hear the answer */
    }
    item_t item = { .number = number, .options = MAME_TTS_OPTIONS_DEFAULT() };
    item.options.voice = payload[4] & 3;
    item.options.pitch = (int8_t)payload[5] < -24 ? -24 : (int8_t)payload[5] > 24 ? 24 : (int8_t)payload[5];
    item.options.speed = !payload[6] ? 1 : payload[6] < 25 ? 0.25f : payload[6] / 100.0f;
    item.text = heap_caps_calloc(1, size - HEAD + 1, MALLOC_CAP_SPIRAM);
    if (!item.text) {
        return;
    }
    memcpy(item.text, payload + HEAD, size - HEAD);
    xSemaphoreTake(lock, portMAX_DELAY);
    item.round = sound.round;
    xSemaphoreGive(lock);
    atomic_fetch_add(&pending, 1);
    if (xQueueSend(texts, &item, 0) == pdPASS) {
        atomic_store(&last, number);
    } else { /* no answer about this number: the sender tries again */
        atomic_fetch_sub(&pending, 1);
        heap_caps_free(item.text);
    }
}

bool p4_speech_busy(void)
{
    if (!ring) {
        return false;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const bool heard = sound.head != sound.tail;
    xSemaphoreGive(lock);
    return heard || atomic_load(&pending);
}

bool p4_speech_ready(void)
{
    if (!ring) {
        return false;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    const uint32_t have = sound.head - sound.tail;
    const bool ready = have && (sound.started || have >= AHEAD || !sound.making);
    xSemaphoreGive(lock);
    return ready;
}

void p4_speech_mix(int16_t *pcm, size_t samples)
{
    static int32_t gain = FULL, past[3];
    const bool speak = p4_speech_ready();
    const int32_t aim = speak ? QUIET : FULL;
    if (!speak && gain == FULL) {
        return;
    }
    if (speak) {
        xSemaphoreTake(lock, portMAX_DELAY);
        sound.started = true;
    }
    for (size_t i = 0; i + 1 < samples; i += 2) {
        int32_t next = 0;
        if (speak && sound.head != sound.tail) {
            next = ring[sound.tail++ & (RING - 1)];
        }
        /* The sample itself, and one between it and its neighbour from the four around it. */
        const int32_t add[2] = { past[1], (9 * (past[1] + past[2]) - past[0] - next) / 16 };
        past[0] = past[1];
        past[1] = past[2];
        past[2] = next;
        for (int k = 0; k < 2; ++k) {
            gain += gain < aim ? (aim - gain < FADE ? aim - gain : FADE) : gain - aim < FADE ? aim - gain : -FADE;
            const int32_t sum = pcm[i + k] * gain / FULL + add[k];
            pcm[i + k] = sum > INT16_MAX ? INT16_MAX : sum < INT16_MIN ? INT16_MIN : sum;
        }
    }
    if (speak) {
        if (sound.head == sound.tail) {
            sound.started = false;
            if (sound.making && sound.sounding) {
                atomic_fetch_add(&gaps, 1);
            }
        }
        const uint32_t have = sound.head - sound.tail;
        xSemaphoreGive(lock);
        hurry(have);
    }
}

int p4_speech_report(char line[P4_SPEECH_LINE])
{
    static uint32_t told;
    static bool told_busy;
    static int64_t told_at;
    const uint32_t number = atomic_load(&last);
    const bool busy = p4_speech_busy();
    const int64_t now = esp_timer_get_time();
    if (!number || (number == told && busy == told_busy && now - told_at < BEAT_MS * 1000)) {
        return 0;
    }
    told = number;
    told_busy = busy;
    told_at = now;
    return snprintf(line, P4_SPEECH_LINE, "\nsvgspeech %" PRIu32 " %d %u\n", number, busy ? 1 : 2, atomic_load(&gaps));
}
