#include "lp_copy.h"

#include <inttypes.h>
#include <stdbool.h>
#include <string.h>

#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/pbuf.h"
#include "soc/interrupts.h"
#include "soc/pmu_reg.h"
#include "soc/soc.h"
#include "ulp_lp_core.h"

extern uintptr_t ulp_copy_jobs;
extern const uint8_t guition_lp_copy_bin_start[] asm("_binary_guition_lp_copy_bin_start");
extern const uint8_t guition_lp_copy_bin_end[] asm("_binary_guition_lp_copy_bin_end");

static const char *TAG = "lp_copy";
static lp_copy_job_t jobs[LP_COPY_SLOTS];
static StaticSemaphore_t ready_storage;
static SemaphoreHandle_t ready;
static bool enabled;
static unsigned next_slot;
static unsigned verified;

/* Only the SDIO socket worker submits live jobs. Its received pbuf stays owned
 * by that socket until the LP core releases the descriptor. */
static uint32_t run_started;
static const uint16_t limits_us[] = {5, 10, 20, 40, 80, 160, 320, 640, 1280, 2560, 4000, 6000, 8000, 12000, 16000, 24000, 40000};
enum { BIN_COUNT = sizeof(limits_us) / sizeof(limits_us[0]) };

typedef struct {
    uint32_t calls, bytes, us, max_us, bins[BIN_COUNT];
} timing_t;

static timing_t hp, lp, resume, hp_ready, lp_ready;
static uint32_t last_sdio_ready;
static bool last_sdio_lp;
static uint32_t fallback, lp_cycles;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;
static _Atomic uint32_t last_irq_us;
static intr_handle_t irq_handle;

static inline bool hp_sram(const void *p, size_t bytes)
{
    const uintptr_t address = (uintptr_t)p;
    return address >= SOC_DRAM_LOW && address < SOC_DRAM_HIGH && bytes <= SOC_DRAM_HIGH - address;
}

static void complete_isr(void *unused)
{
    REG_WRITE(PMU_HP_INT_CLR_REG, PMU_SW_INT_CLR);
    __atomic_store_n(&last_irq_us, (uint32_t)esp_timer_get_time(), __ATOMIC_RELAXED);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(ready, &woken);
    if (woken) {
        portYIELD_FROM_ISR();
    }
}

static void stop_worker(void)
{
    enabled = false;
    ulp_lp_core_stop();
    REG_CLR_BIT(PMU_HP_INT_ENA_REG, PMU_SW_INT_ENA);
    esp_intr_free(irq_handle);
}

static bool complete(lp_copy_job_t *job, uint32_t submitted, bool live)
{
    uint32_t running_since = 0;
    for (;;) {
        uint32_t status = __atomic_load_n(&job->status, __ATOMIC_ACQUIRE);
        if (status == LP_COPY_READY) {
            return true;
        }
        uint32_t now = (uint32_t)esp_timer_get_time();
        if (status == LP_COPY_PENDING && now - submitted > 4000) {
            uint32_t pending = LP_COPY_PENDING;
            if (__atomic_compare_exchange_n(&job->status, &pending, LP_COPY_FREE, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                return false;
            }
        } else if (status == LP_COPY_RUNNING) {
            if (!running_since) {
                running_since = now;
            } else if (now - running_since > 12000) {
                if (!live) {
                    return false;
                }
                /* Reusing a destination requires proof that LP can no longer write it. */
                REG_SET_BIT(PMU_LP_CPU_PWR0_REG, PMU_LP_CPU_FORCE_STALL);
                while (!(REG_READ(PMU_LP_CPU_PWR0_REG) & PMU_LP_CPU_STALL_RDY)) {
                    if ((uint32_t)esp_timer_get_time() - now > 1000) {
                        ESP_LOGE(TAG, "LP stall confirmation timed out");
                        esp_restart();
                    }
                }
                ESP_LOGW(TAG, "LP copy stalled, using HP copy");
                stop_worker();
                __atomic_store_n(&job->status, LP_COPY_FREE, __ATOMIC_RELEASE);
                return false;
            }
        }
        xSemaphoreTake(ready, 1);
    }
}

static void record(timing_t *timing, uint16_t bytes, uint32_t us)
{
    unsigned bin = 0;
    while (bin + 1 < BIN_COUNT && us > limits_us[bin]) {
        ++bin;
    }
    ++timing->calls;
    timing->bytes += bytes;
    timing->us += us;
    if (us > timing->max_us) {
        timing->max_us = us;
    }
    ++timing->bins[bin];
}

static bool setup_job(lp_copy_job_t *job, const struct pbuf *p, void *output, uint16_t bytes)
{
    uint8_t *dest = output;
    job->spans = 0;
    if (!bytes || bytes > LP_COPY_MAX_BYTES || !hp_sram(dest, bytes)) {
        return false;
    }
    for (; p && bytes; p = p->next) {
        uint16_t copy = p->len < bytes ? p->len : bytes;
        if (!copy) {
            continue;
        }
        if (job->spans == LP_COPY_SPANS || !hp_sram(p->payload, copy)) {
            return false;
        }
        job->span[job->spans++] = (lp_copy_span_t){ p->payload, dest, copy };
        dest += copy;
        bytes -= copy;
    }
    return bytes == 0;
}

void lp_copy_pbuf(const struct pbuf *source, void *dest, uint16_t bytes)
{
    uint32_t start = (uint32_t)esp_timer_get_time();
    if (!run_started) {
        run_started = start;
    }
    const uint32_t since = start - run_started;
    bool use_lp = enabled && since >= 35000000 && since < 70000000;
    if (enabled && since >= 70000000) {
        stop_worker();
        ESP_LOGI(TAG, "trial complete, using HP copy");
    }
    if (use_lp) {
        lp_copy_job_t *job = &jobs[next_slot];
        next_slot = (next_slot + 1) % LP_COPY_SLOTS;
        while (xSemaphoreTake(ready, 0) == pdTRUE) {
        }
        if (setup_job(job, source, dest, bytes)) {
            taskENTER_CRITICAL(&stats_lock);
            const uint32_t submitted = (uint32_t)esp_timer_get_time();
            __atomic_store_n(&job->status, LP_COPY_PENDING, __ATOMIC_RELEASE);
            taskEXIT_CRITICAL(&stats_lock);
            bool done_by_lp = complete(job, submitted, true);
            if (done_by_lp && verified < 16) {
                ++verified;
                for (unsigned i = 0; i < job->spans; ++i) {
                    const lp_copy_span_t *span = &job->span[i];
                    if (memcmp(span->src, span->dst, span->length)) {
                        ESP_LOGE(TAG, "live LP copy verification failed");
                        __atomic_store_n(&job->status, LP_COPY_FREE, __ATOMIC_RELEASE);
                        stop_worker();
                        done_by_lp = false;
                        break;
                    }
                }
                if (done_by_lp && verified == 16) {
                    ESP_LOGI(TAG, "16 live LP copies matched");
                }
            }
            if (done_by_lp) {
                uint32_t done = (uint32_t)esp_timer_get_time();
                uint32_t irq = __atomic_load_n(&last_irq_us, __ATOMIC_RELAXED);
                taskENTER_CRITICAL(&stats_lock);
                lp_cycles += job->cycles;
                if (done - irq <= done - start) {
                    record(&resume, bytes, done - irq);
                }
                record(&lp, bytes, done - start);
                taskEXIT_CRITICAL(&stats_lock);
                __atomic_store_n(&job->status, LP_COPY_FREE, __ATOMIC_RELEASE);
                return;
            }
        }
    }
    uint32_t copy_start = (uint32_t)esp_timer_get_time();
    pbuf_copy_partial(source, dest, bytes, 0);
    uint32_t elapsed = (uint32_t)esp_timer_get_time() - copy_start;
    taskENTER_CRITICAL(&stats_lock);
    fallback += use_lp;
    record(&hp, bytes, elapsed);
    taskEXIT_CRITICAL(&stats_lock);
}

void lp_copy_record_sdio_ready(void)
{
    uint32_t now = (uint32_t)esp_timer_get_time();
    uint32_t since = now - run_started;
    bool used_lp = enabled && since >= 35000000 && since < 70000000;
    if (last_sdio_ready && last_sdio_lp == used_lp) {
        taskENTER_CRITICAL(&stats_lock);
        record(used_lp ? &lp_ready : &hp_ready, 0, now - last_sdio_ready);
        taskEXIT_CRITICAL(&stats_lock);
    }
    last_sdio_ready = now;
    last_sdio_lp = used_lp;
}

static unsigned percentile(const timing_t *timing, unsigned p)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < BIN_COUNT; ++i) {
        sum += timing->bins[i];
        if (sum * 100 >= timing->calls * p) {
            return i + 1 == BIN_COUNT ? timing->max_us : limits_us[i];
        }
    }
    return timing->max_us;
}

static void log_timing(const char *mode, const timing_t *t)
{
    if (t->calls) {
        ESP_LOGI(TAG, "%s calls=%" PRIu32 " bytes=%" PRIu32 " us=%" PRIu32
                 " p95_us=%u p99_us=%u max_us=%" PRIu32, mode, t->calls, t->bytes,
                 t->us, percentile(t, 95), percentile(t, 99), t->max_us);
    }
}

void lp_copy_report(void)
{
    /* Only the live profiler calls this function. Keep snapshots off its stack. */
    static timing_t a, b, c, d, e;
    taskENTER_CRITICAL(&stats_lock);
    a = hp;
    b = lp;
    c = resume;
    d = hp_ready;
    e = lp_ready;
    uint32_t missed = fallback, cycles = lp_cycles;
    hp = (timing_t){0};
    lp = (timing_t){0};
    resume = (timing_t){0};
    hp_ready = (timing_t){0};
    lp_ready = (timing_t){0};
    fallback = lp_cycles = 0;
    taskEXIT_CRITICAL(&stats_lock);
    log_timing("HP", &a);
    log_timing("LP", &b);
    log_timing("RESUME", &c);
    log_timing("HP_SDIO_READY", &d);
    log_timing("LP_SDIO_READY", &e);
    if (b.calls || missed) {
        ESP_LOGI(TAG, "LP details cycles=%" PRIu32 " fallback=%" PRIu32,
                 cycles, missed);
    }
}

static bool self_test(void)
{
    /* Use HP RAM and cover both a word-aligned span and byte tail/misalignment. */
    static uint8_t src[2][260] __attribute__((aligned(4)));
    static uint8_t dst[2][260] __attribute__((aligned(4)));
    for (unsigned i = 0; i < LP_COPY_SLOTS; ++i) {
        for (unsigned j = 0; j < sizeof(src[i]); ++j) {
            src[i][j] = (uint8_t)(j * 13u ^ (j >> 7) ^ (i * 159u));
        }
        jobs[i].spans = 2;
        jobs[i].span[0] = (lp_copy_span_t){ src[i], dst[i], 129 };
        jobs[i].span[1] = (lp_copy_span_t){ src[i] + 129, dst[i] + 130, 130 };
        __atomic_store_n(&jobs[i].status, LP_COPY_PENDING, __ATOMIC_RELEASE);
    }
    const uint32_t started = (uint32_t)esp_timer_get_time();
    for (unsigned i = 0; i < LP_COPY_SLOTS; ++i) {
        if (!complete(&jobs[i], started, false) || memcmp(src[i], dst[i], 129) ||
            memcmp(src[i] + 129, dst[i] + 130, 130)) {
            return false;
        }
        __atomic_store_n(&jobs[i].status, LP_COPY_FREE, __ATOMIC_RELEASE);
    }
    return __atomic_load_n(&last_irq_us, __ATOMIC_RELAXED) != 0;
}

void lp_copy_start(void)
{
    ready = xSemaphoreCreateBinaryStatic(&ready_storage);
    esp_err_t err = esp_intr_alloc_intrstatus(ETS_PMU_INTR_SOURCE, ESP_INTR_FLAG_SHARED,
                                              PMU_HP_INT_ST_REG, PMU_SW_INT_ST,
                                              complete_isr, NULL, &irq_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LP copy interrupt setup failed: %s", esp_err_to_name(err));
        return;
    }
    err = ulp_lp_core_load_binary(guition_lp_copy_bin_start,
                                 guition_lp_copy_bin_end - guition_lp_copy_bin_start);
    if (err == ESP_OK) {
        __atomic_store_n(&ulp_copy_jobs, (uintptr_t)jobs, __ATOMIC_RELEASE);
        REG_WRITE(PMU_HP_INT_CLR_REG, PMU_SW_INT_CLR);
        REG_SET_BIT(PMU_HP_INT_ENA_REG, PMU_SW_INT_ENA);
        REG_CLR_BIT(PMU_LP_CPU_PWR0_REG, PMU_LP_CPU_FORCE_STALL);
        const ulp_lp_core_cfg_t wake = { .wakeup_source = ULP_LP_CORE_WAKEUP_SOURCE_HP_CPU };
        err = ulp_lp_core_run(&wake);
    }
    if (err == ESP_OK && self_test()) {
        enabled = true;
        ESP_LOGI(TAG, "HP SRAM copy and completion interrupt self-test passed");
        return;
    }
    ulp_lp_core_stop();
    REG_CLR_BIT(PMU_HP_INT_ENA_REG, PMU_SW_INT_ENA);
    esp_intr_free(irq_handle);
    ESP_LOGW(TAG, "LP copy self-test failed, using HP copy");
}
