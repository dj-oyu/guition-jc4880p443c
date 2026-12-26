#include "p4_report.h"

#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "p4_profile.h"

static const char *const tag = "report";

void p4_report_memory(const char *when)
{
    /* The drivers need memory that is internal and that DMA can reach; RTC RAM is internal only. */
    const uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(tag, "MEM %s: internal %u free, %u in one piece, %u at worst; with DMA %u free, %u in one piece; PSRAM %u free",
             when, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_free_size(dma),
             (unsigned)heap_caps_get_largest_free_block(dma), (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

#ifdef GUITION_SIGNAGE_BENCH
enum { TASKS = 40, EVERY_MS = 10000 };

static int by_number(const void *a, const void *b)
{
    return (int)((const TaskStatus_t *)a)->xTaskNumber - (int)((const TaskStatus_t *)b)->xTaskNumber;
}

/* Each task: where its stack is, how much of it was never used, and its share of one core since the last report. */
static void watch(void *context)
{
    (void)context;
    static TaskStatus_t now[TASKS];
    static struct { UBaseType_t number; configRUN_TIME_COUNTER_TYPE time; } before[TASKS];
    configRUN_TIME_COUNTER_TYPE total_before = 0;
    for (unsigned round = 0;; ++round) {
        vTaskDelay(pdMS_TO_TICKS(EVERY_MS));
        configRUN_TIME_COUNTER_TYPE total = 0;
        const UBaseType_t count = uxTaskGetSystemState(now, TASKS, &total);
        qsort(now, count, sizeof(now[0]), by_number);
        const configRUN_TIME_COUNTER_TYPE passed = total - total_before;
        p4_report_memory("now");
        for (UBaseType_t i = 0; i < count; ++i) {
            configRUN_TIME_COUNTER_TYPE spent = now[i].ulRunTimeCounter;
            for (unsigned k = 0; k < TASKS; ++k) {
                if (before[k].number == now[i].xTaskNumber) {
                    spent -= before[k].time;
                    break;
                }
            }
            ESP_LOGI(tag, "TASK %-14s core %d prio %2u stack %s %5u left, %3u.%u%% of a core", now[i].pcTaskName,
                     now[i].xCoreID > 1 ? -1 : (int)now[i].xCoreID, (unsigned)now[i].uxCurrentPriority,
                     esp_ptr_internal(now[i].pxStackBase) ? "internal" : "PSRAM   ", (unsigned)now[i].usStackHighWaterMark,
                     passed ? (unsigned)(spent * 100 / passed) : 0, passed ? (unsigned)(spent * 1000 / passed % 10) : 0);
        }
        for (unsigned k = 0; k < TASKS; ++k) {
            before[k].number = k < count ? now[k].xTaskNumber : 0;
            before[k].time = k < count ? now[k].ulRunTimeCounter : 0;
        }
        total_before = total;
        if (round == 0) {
            heap_caps_print_heap_info(MALLOC_CAP_INTERNAL);
        }
    }
}

void p4_report_start(void)
{
    xTaskCreateWithCaps(watch, "report", 4096, NULL, 1, NULL, MALLOC_CAP_SPIRAM);
    p4_profile_start();
}
#else
void p4_report_start(void)
{
}
#endif
