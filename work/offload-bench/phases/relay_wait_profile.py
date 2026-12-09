"""Attribute single-core C6 idle time during relay waits."""


def instrument(host, work, edit):
    phase = host / "main/c6_phase.c"
    edit(phase, "(phase >= 24 && phase <= 53)", "(phase >= 24 && phase <= 54)")
    edit(phase, "    if (phase == 53) {\n        profile_route_only = false;\n    }", """    if (phase >= 53) {
        profile_route_only = false;
    }
    relay_wait_profile = phase == 54;
    if (relay_wait_profile) {
        bench_tx_wait_stats = true;
    }""")
    edit(phase, "static void vpn_profile_begin(void)", C6_PROBE + "\nstatic void vpn_profile_begin(void)")
    edit(phase, "    profile_active = true;", """    if (relay_wait_profile) {
        relay_tcp_wait = (struct relay_tcp_wait){0};
        relay_wait_task = xTaskGetCurrentTaskHandle();
    }
    profile_active = true;""")
    edit(phase, "        cpu_profile_report();", """        cpu_profile_report();
        if (relay_wait_profile) {
            relay_wait_task = NULL;
            relay_wait_report();
        }""")

    port = work / "idf554/components/lwip/port/freertos/sys_arch.c"
    edit(port, "static const char* TAG", TCP_WRAPPER + "\nstatic const char* TAG")
    api = work / "idf554/components/lwip/lwip/src/api/api_lib.c"
    edit(api, "  NETCONN_MBOX_WAITING_INC(conn);\n  if (netconn_is_nonblocking(conn) || (apiflags", """  extern u32_t bench_tcp_mbox_fetch(sys_mbox_t *, void **, u32_t);
  NETCONN_MBOX_WAITING_INC(conn);
  if (netconn_is_nonblocking(conn) || (apiflags""")
    for timeout in ("conn->recv_timeout", "0"):
        old = f"sys_arch_mbox_fetch(&conn->recvmbox, &buf, {timeout})"
        edit(api, old, old.replace("sys_arch_mbox_fetch", "bench_tcp_mbox_fetch"))

    driver = host / "main/sdio_slave_api.c"
    edit(driver, '#include "esp_timer.h"\nstatic const char *TAG',
         '#include "esp_timer.h"\n#include "freertos/task.h"\nstatic const char *TAG')
    edit(driver, "static int64_t bench_wait_us;", """static int64_t bench_wait_us;
static uint32_t bench_wait_idle_us, bench_wait_idle_count, bench_wait_idle_max_us;""")
    edit(driver, "    if (bench_trace_tx_done) {\n        ESP_LOGI(TAG,", """    ESP_LOGI(TAG, "media_sdio_idle waits_with_idle=%lu idle_us=%lu max_idle_us=%lu",
             (unsigned long)bench_wait_idle_count, (unsigned long)bench_wait_idle_us,
             (unsigned long)bench_wait_idle_max_us);
    if (bench_trace_tx_done) {
        ESP_LOGI(TAG,""")
    edit(driver, "    BaseType_t result = xSemaphoreTake(sdio_send_queue_sem, portMAX_DELAY);\n    uint32_t elapsed", """    uint32_t idle_before = ulTaskGetIdleRunTimeCounter();
    BaseType_t result = xSemaphoreTake(sdio_send_queue_sem, portMAX_DELAY);
    uint32_t idle = ulTaskGetIdleRunTimeCounter() - idle_before;
    bench_wait_idle_us += idle;
    bench_wait_idle_count += idle != 0;
    if (idle > bench_wait_idle_max_us) {
        bench_wait_idle_max_us = idle;
    }
    uint32_t elapsed""")


C6_PROBE = r'''
struct relay_tcp_wait {
    uint32_t count, total_us, max_us, idle_us, max_idle_us, with_idle, timeouts;
};
static struct relay_tcp_wait relay_tcp_wait;
static TaskHandle_t relay_wait_task;
static bool relay_wait_profile;

uint32_t bench_relay_wait_time(void)
{
    return (uint32_t)esp_timer_get_time();
}

bool bench_relay_tcp_current(void)
{
    return profile_active && relay_wait_task && xTaskGetCurrentTaskHandle() == relay_wait_task;
}

void bench_relay_tcp_record(uint32_t elapsed, uint32_t idle, bool timeout)
{
    ++relay_tcp_wait.count;
    relay_tcp_wait.total_us += elapsed;
    relay_tcp_wait.idle_us += idle;
    relay_tcp_wait.with_idle += idle != 0;
    relay_tcp_wait.timeouts += timeout;
    if (elapsed > relay_tcp_wait.max_us) {
        relay_tcp_wait.max_us = elapsed;
    }
    if (idle > relay_tcp_wait.max_idle_us) {
        relay_tcp_wait.max_idle_us = idle;
    }
}

static void relay_wait_report(void)
{
    ESP_LOGI("relay_wait", "tcp waits=%" PRIu32 " total_us=%" PRIu32 " max_us=%" PRIu32
             " waits_with_idle=%" PRIu32 " idle_us=%" PRIu32 " max_idle_us=%" PRIu32 " timeouts=%" PRIu32,
             relay_tcp_wait.count, relay_tcp_wait.total_us, relay_tcp_wait.max_us, relay_tcp_wait.with_idle,
             relay_tcp_wait.idle_us, relay_tcp_wait.max_idle_us, relay_tcp_wait.timeouts);
}
'''


TCP_WRAPPER = r'''
extern bool bench_relay_tcp_current(void);
extern void bench_relay_tcp_record(uint32_t elapsed, uint32_t idle, bool timeout);
extern uint32_t bench_relay_wait_time(void);

u32_t bench_tcp_mbox_fetch(sys_mbox_t *mbox, void **msg, u32_t timeout)
{
    if (!bench_relay_tcp_current() || uxQueueMessagesWaiting((*mbox)->os_mbox) != 0) {
        return sys_arch_mbox_fetch(mbox, msg, timeout);
    }
    const uint32_t start = bench_relay_wait_time();
    const uint32_t idle_before = ulTaskGetIdleRunTimeCounter();
    const u32_t result = sys_arch_mbox_fetch(mbox, msg, timeout);
    const uint32_t idle = ulTaskGetIdleRunTimeCounter() - idle_before;
    bench_relay_tcp_record(bench_relay_wait_time() - start, idle, result == SYS_ARCH_TIMEOUT);
    return result;
}
'''
