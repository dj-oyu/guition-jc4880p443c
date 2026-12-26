#include "p4_profile.h"

#ifdef GUITION_SIGNAGE_BENCH
#include <stdio.h>
#include <string.h>

#include "driver/gptimer.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "riscv/csr.h"

/* A timer on each core interrupts it about 4000 times a second and counts where it was, in pieces of
 * 16 bytes of the program. tools/profile.py turns the counts into functions with the ELF file. */
enum {
    PERIOD_US = 251,   /* not a divisor of the 1 ms tick or of a frame */
    PIECE = 4,         /* log2 of the bytes that share a counter */
    SHOWN = 400,       /* counters in a report, the largest first */
};

extern char _instruction_reserved_start[], _instruction_reserved_end[]; /* the program, in PSRAM */
extern char _iram_start[], _iram_end[];                                 /* and what of it is in internal RAM */

static const char *const tag = "profile";
static uint16_t *counts;
static const uint32_t ROM = 0x4fc00000, ROM_SIZE = 0x20000; /* memcpy and the like */
static uint32_t pieces_main, pieces_ram, pieces_all;
static uint32_t elsewhere[2], samples[2]; /* by core */

static bool IRAM_ATTR on_tick(gptimer_handle_t timer, const gptimer_alarm_event_data_t *event, void *context)
{
    (void)timer, (void)event;
    const uint32_t pc = RV_READ_CSR(mepc), core = (uint32_t)context;
    uint32_t at = (pc - (uint32_t)_instruction_reserved_start) >> PIECE;
    if (at >= pieces_main) {
        at = pieces_main + ((pc - (uint32_t)_iram_start) >> PIECE);
        if (pc < (uint32_t)_iram_start || at >= pieces_ram) {
            at = pieces_ram + ((pc - ROM) >> PIECE);
            if (pc < ROM || at >= pieces_all) {
                ++elsewhere[core];
                at = UINT32_MAX;
            }
        }
    }
    ++samples[core];
    if (at != UINT32_MAX && counts[at] != UINT16_MAX) {
        ++counts[at];
    }
    return false;
}

static void start_timer(void *context)
{
    const gptimer_config_t config = { .clk_src = GPTIMER_CLK_SRC_DEFAULT, .direction = GPTIMER_COUNT_UP, .resolution_hz = 1000000 };
    const gptimer_alarm_config_t alarm = { .alarm_count = PERIOD_US, .flags.auto_reload_on_alarm = true };
    const gptimer_event_callbacks_t events = { .on_alarm = on_tick };
    gptimer_handle_t timer;
    ESP_ERROR_CHECK(gptimer_new_timer(&config, &timer));
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(timer, &events, (void *)(uintptr_t)xPortGetCoreID())); /* the interrupt is on this core */
    ESP_ERROR_CHECK(gptimer_set_alarm_action(timer, &alarm));
    ESP_ERROR_CHECK(gptimer_enable(timer));
    ESP_ERROR_CHECK(gptimer_start(timer));
    xTaskNotifyGive(context);
    vTaskDelete(NULL);
}

void p4_profile_start(void)
{
    pieces_main = (uint32_t)(_instruction_reserved_end - _instruction_reserved_start + (1 << PIECE) - 1) >> PIECE;
    pieces_ram = pieces_main + ((uint32_t)(_iram_end - _iram_start + (1 << PIECE) - 1) >> PIECE);
    pieces_all = pieces_ram + (ROM_SIZE >> PIECE);
    counts = heap_caps_calloc(pieces_all, sizeof(*counts), MALLOC_CAP_SPIRAM);
    if (!counts) {
        return;
    }
    for (int core = 0; core < 2; ++core) {
        xTaskCreatePinnedToCore(start_timer, "profile", 3072, xTaskGetCurrentTaskHandle(), 5, NULL, core);
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
    ESP_LOGI(tag, "%u counters, every %d us on each core", (unsigned)pieces_all, PERIOD_US);
}

void p4_profile_report(const char *name, unsigned number)
{
    if (!counts) {
        return;
    }
    /* The counters go on changing meanwhile; a report is a few samples off. */
    static uint32_t shown[SHOWN]; /* places, the largest count first */
    unsigned count = 0;
    for (uint32_t i = 0; i < pieces_all; ++i) {
        const uint16_t n = counts[i];
        if (n < 2) {
            continue;
        }
        unsigned at = count < SHOWN ? count++ : SHOWN - 1;
        if (at == SHOWN - 1 && count == SHOWN && counts[shown[at]] >= n) {
            continue;
        }
        for (; at && counts[shown[at - 1]] < n; --at) {
            shown[at] = shown[at - 1];
        }
        shown[at] = i;
    }
    printf("PROF %s %u samples %u %u elsewhere %u %u:", name, number, (unsigned)samples[0], (unsigned)samples[1],
           (unsigned)elsewhere[0], (unsigned)elsewhere[1]);
    for (unsigned i = 0; i < count; ++i) {
        const uint32_t at = shown[i];
        const uint32_t pc = at < pieces_main ? (uint32_t)_instruction_reserved_start + (at << PIECE)
                            : at < pieces_ram ? (uint32_t)_iram_start + ((at - pieces_main) << PIECE)
                            : ROM + ((at - pieces_ram) << PIECE);
        printf(" %x=%u", (unsigned)pc, counts[at]);
    }
    printf("\n");
    memset(counts, 0, pieces_all * sizeof(*counts));
    memset(samples, 0, sizeof(samples));
    memset(elsewhere, 0, sizeof(elsewhere));
}
#endif
