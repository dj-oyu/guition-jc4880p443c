"""Measure C6 scheduler time over the existing media transfer window."""


def instrument(host, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 51)", "(phase >= 24 && phase <= 53)")
    edit(phase, "    bench_ram_progress = phase < 49;", """    bench_ram_progress = phase < 49;
    cpu_profile_enabled = phase >= 52;
    if (phase == 53) {
        profile_route_only = false;
    }""")
    edit(phase, "static void vpn_profile_begin(void)", SOURCE + "\nstatic void vpn_profile_begin(void)")
    edit(phase, "    profile_active = true;", """    profile_active = true;
    if (cpu_profile_enabled) {
        cpu_before_count = uxTaskGetSystemState(cpu_before, CPU_MAX_TASKS, &cpu_begin);
    }""")
    edit(phase, "    profile_active = false;", """    profile_active = false;
    if (cpu_profile_enabled) {
        cpu_profile_report();
    }""")


SOURCE = r'''
enum { CPU_MAX_TASKS = 40 };
static bool cpu_profile_enabled;
static TaskStatus_t cpu_before[CPU_MAX_TASKS], cpu_after[CPU_MAX_TASKS];
static UBaseType_t cpu_before_count;
static configRUN_TIME_COUNTER_TYPE cpu_begin;

static void cpu_profile_report(void)
{
    configRUN_TIME_COUNTER_TYPE end;
    UBaseType_t count = uxTaskGetSystemState(cpu_after, CPU_MAX_TASKS, &end);
    if (count == 0 || cpu_before_count == 0) {
        ESP_LOGE("c6_cpu", "Task snapshot incomplete");
        return;
    }
    const uint32_t total = end - cpu_begin;
    const TaskHandle_t idle = xTaskGetIdleTaskHandle();
    const TaskHandle_t current = xTaskGetCurrentTaskHandle();
    uint32_t idle_us = 0, other_us = 0;
    bool idle_found = false;
    for (UBaseType_t i = 0; i < count; ++i) {
        const TaskStatus_t *after = &cpu_after[i];
        for (UBaseType_t j = 0; j < cpu_before_count; ++j) {
            const TaskStatus_t *before = &cpu_before[j];
            if (after->xTaskNumber != before->xTaskNumber) {
                continue;
            }
            const uint32_t elapsed = after->ulRunTimeCounter - before->ulRunTimeCounter;
            if (after->xHandle == idle) {
                idle_us = elapsed;
                idle_found = true;
            } else if (after->xHandle != current) {
                other_us += elapsed;
                ESP_LOGI("c6_cpu", "task=%s run_us=%" PRIu32, after->pcTaskName, elapsed);
            }
            break;
        }
    }
    if (!idle_found || !total || idle_us > total || other_us > total - idle_us) {
        ESP_LOGE("c6_cpu", "Invalid task snapshot deltas");
        return;
    }
    ESP_LOGI("c6_cpu", "total_us=%" PRIu32 " idle_us=%" PRIu32 " busy_us=%" PRIu32
             " transfer_and_unattributed_us=%" PRIu32,
             total, idle_us, total - idle_us, total - idle_us - other_us);
}
'''
