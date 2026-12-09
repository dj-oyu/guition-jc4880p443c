#include "lp_copy.h"

#include "riscv/csr.h"
#include "ulp_lp_core_utils.h"

uintptr_t copy_jobs;

typedef uint32_t copy_word_t __attribute__((may_alias));

static void copy_span(const lp_copy_span_t *span)
{
    const uint8_t *src = span->src;
    uint8_t *dst = span->dst;
    size_t left = span->length;

    if ((((uintptr_t)src ^ (uintptr_t)dst) & 3u) == 0) {
        while (left && ((uintptr_t)src & 3u)) {
            *dst++ = *src++;
            --left;
        }
        while (left >= sizeof(copy_word_t)) {
            *(copy_word_t *)dst = *(const copy_word_t *)src;
            src += sizeof(copy_word_t);
            dst += sizeof(copy_word_t);
            left -= sizeof(copy_word_t);
        }
    }
    while (left) {
        *dst++ = *src++;
        --left;
    }
}

int main(void)
{
    lp_copy_job_t *jobs = (lp_copy_job_t *)__atomic_load_n(&copy_jobs, __ATOMIC_ACQUIRE);
    for (;;) {
        for (unsigned i = 0; i < LP_COPY_SLOTS; ++i) {
            lp_copy_job_t *job = &jobs[i];
            if (__atomic_load_n(&job->status, __ATOMIC_RELAXED) != LP_COPY_PENDING) {
                continue;
            }
            uint32_t pending = LP_COPY_PENDING;
            if (!__atomic_compare_exchange_n(&job->status, &pending, LP_COPY_RUNNING,
                                             0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                continue;
            }
            uint32_t began = RV_READ_CSR(mcycle);
            for (unsigned span = 0; span < job->spans; ++span) {
                copy_span(&job->span[span]);
            }
            job->cycles = RV_READ_CSR(mcycle) - began;
            __atomic_store_n(&job->status, LP_COPY_READY, __ATOMIC_RELEASE);
            ulp_lp_core_wakeup_main_processor();
        }
        ulp_lp_core_delay_us(3);
    }
}
