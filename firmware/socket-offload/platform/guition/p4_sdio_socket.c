#include "p4_sdio_socket.h"

#include <errno.h>

#ifdef GUITION_NO_C6

bool p4_sdio_link_ready(void)
{
    return false;
}

p4_sdio_socket_stats_t p4_sdio_socket_take_stats(void)
{
    return (p4_sdio_socket_stats_t){0};
}

int p4_sdio_socket_open(const char *host, uint16_t port, unsigned timeout_ms)
{
    (void)host;
    (void)port;
    (void)timeout_ms;
    return ENOTCONN;
}

int p4_sdio_socket_read(void *data, size_t size, unsigned timeout_ms)
{
    (void)data;
    (void)size;
    (void)timeout_ms;
    return -ENOTCONN;
}

int p4_sdio_socket_write(const void *data, size_t size, unsigned timeout_ms)
{
    (void)data;
    (void)size;
    (void)timeout_ms;
    return -ENOTCONN;
}

void p4_sdio_socket_close(void)
{
}

#else

#include <stdatomic.h>
#include <string.h>
#include <sys/time.h>

#include "esp_check.h"
#include "esp_hosted.h"
#include "esp_hosted_misc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "offload_wire.h"

static StreamBufferHandle_t stream;
static QueueHandle_t replies;
static QueueHandle_t config_replies;
static _Atomic uint32_t config_active;
static SemaphoreHandle_t receive_lock;
static SemaphoreHandle_t credit_buffer_free;
static offload_credit_t credit_packet;
esp_err_t guition_sdio_credit_send(void *packet, uint16_t size, void (*release)(void *));
static TaskHandle_t credit_task;
static atomic_bool link_ready;
static atomic_bool link_starting;
static _Atomic uint32_t active;
static _Atomic int terminal = -1;
static _Atomic uint32_t remote_clock;
static _Atomic uint32_t consumed_total;
static uint32_t credit_trigger;
static uint32_t sequence;
static p4_sdio_socket_stats_t stats;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;

static void send_credits(void *arg);

p4_sdio_socket_stats_t p4_sdio_socket_take_stats(void)
{
    taskENTER_CRITICAL(&stats_lock);
    p4_sdio_socket_stats_t snapshot = stats;
    stats = (p4_sdio_socket_stats_t){ 0 };
    taskEXIT_CRITICAL(&stats_lock);
    snapshot.queued = stream ? xStreamBufferBytesAvailable(stream) : 0;
    return snapshot;
}

void guition_bulk_rx(const uint8_t *data, size_t length)
{
    if (!receive_lock || length < sizeof(offload_header_t) || length > OFFLOAD_BULK_LIMIT ||
        xSemaphoreTake(receive_lock, 0) != pdTRUE) {
        return;
    }
    offload_header_t header;
    memcpy(&header, data, sizeof(header));
    size_t payload = length - sizeof(header);
    if (header.op == OFFLOAD_CONFIG_REPLY && !payload && header.session &&
        header.session == atomic_load(&config_active)) {
        xQueueOverwrite(config_replies, &header.value);
    } else if (header.session && header.session == atomic_load(&active)) {
        if (header.op == OFFLOAD_OPENED && payload == sizeof(int64_t)) {
            int64_t epoch;
            memcpy(&epoch, data + sizeof(header), sizeof(epoch));
            if (epoch >= 1700000000 && epoch <= UINT32_MAX) {
                atomic_store(&remote_clock, (uint32_t)epoch);
            }
            xQueueOverwrite(replies, &header.value);
        } else if (header.op == OFFLOAD_STATUS && !payload) {
            xQueueOverwrite(replies, &header.value);
        } else if (header.op == OFFLOAD_DATA && payload) {
            if (xStreamBufferSend(stream, data + sizeof(header), payload, 0) != payload) {
                atomic_store(&terminal, EOVERFLOW);
            }
        } else if (header.op == OFFLOAD_END && !payload && atomic_load(&terminal) == -1) {
            atomic_store(&terminal, header.value);
        }
    }
    xSemaphoreGive(receive_lock);
}

static esp_err_t connect_link(void)
{
    ESP_RETURN_ON_ERROR(p4_sdio_socket_init(), "sdio_socket", "Initialize socket buffers");
    ESP_RETURN_ON_ERROR(esp_hosted_init(), "sdio_socket", "Initialize ESP-Hosted");
    ESP_RETURN_ON_ERROR(esp_hosted_connect_to_slave(), "sdio_socket", "Connect to C6");
    return esp_hosted_send_custom_data(OFFLOAD_START, NULL, 0);
}

bool p4_sdio_link_ready(void)
{
    return atomic_load(&link_ready);
}

static esp_err_t finish_link_start(void)
{
    const esp_err_t result = p4_sdio_link_ready() ? ESP_OK : connect_link();
    atomic_store(&link_ready, result == ESP_OK);
    atomic_store(&link_starting, false);
    if (result == ESP_OK) {
        ESP_LOGI("sdio_socket", "C6 link ready");
    } else {
        ESP_LOGW("sdio_socket", "C6 unavailable: %s", esp_err_to_name(result));
    }
    return result;
}

esp_err_t p4_sdio_link_start(void)
{
    if (p4_sdio_link_ready()) return ESP_OK;
    if (atomic_exchange(&link_starting, true)) return ESP_ERR_INVALID_STATE;
    return finish_link_start();
}

static void retry_link(void *unused)
{
    (void)unused;
    finish_link_start();
    vTaskDelete(NULL);
}

bool p4_sdio_link_retry(void)
{
    if (p4_sdio_link_ready() || atomic_exchange(&link_starting, true)) return true;
    if (xTaskCreate(retry_link, "c6_reconnect", 4096, NULL, 4, NULL) == pdPASS) return true;
    atomic_store(&link_starting, false);
    return false;
}

esp_err_t p4_sdio_socket_init(void)
{
    if (credit_task) {
        return ESP_OK;
    }
    stream = xStreamBufferCreate(OFFLOAD_WINDOW, 1);
    replies = xQueueCreate(1, sizeof(uint16_t));
    config_replies = xQueueCreate(1, sizeof(uint16_t));
    receive_lock = xSemaphoreCreateMutex();
    credit_buffer_free = xSemaphoreCreateBinary();
    if (stream && replies && config_replies && receive_lock && credit_buffer_free) {
        xSemaphoreGive(credit_buffer_free);
        if (xTaskCreate(send_credits, "sdio_credit", 3072, NULL, 3, &credit_task) == pdPASS) {
            return ESP_OK;
        }
    }
    if (stream) {
        vStreamBufferDelete(stream);
        stream = NULL;
    }
    if (replies) {
        vQueueDelete(replies);
        replies = NULL;
    }
    if (config_replies) {
        vQueueDelete(config_replies);
        config_replies = NULL;
    }
    if (receive_lock) {
        vSemaphoreDelete(receive_lock);
        receive_lock = NULL;
    }
    if (credit_buffer_free) {
        vSemaphoreDelete(credit_buffer_free);
        credit_buffer_free = NULL;
    }
    return ESP_ERR_NO_MEM;
}

static int send_command(uint32_t session, uint16_t op, uint16_t value, const void *data, size_t length)
{
    struct {
        offload_header_t header;
        uint8_t body[OFFLOAD_WRITE_MAX];
    } command = { .header = { session, op, value } };
    if (length) {
        memcpy(command.body, data, length);
    }
    const int result = esp_hosted_send_custom_data(OFFLOAD_CONTROL, (const uint8_t *)&command,
                                                   sizeof(command.header) + length) == ESP_OK ? 0 : EIO;
    if (op == OFFLOAD_WIFI_CONFIG || op == OFFLOAD_AUTH_KEY) {
        volatile uint8_t *body = command.body;
        for (size_t i = 0; i < length; ++i) {
            body[i] = 0;
        }
    }
    return result;
}

int p4_sdio_configure(uint16_t op, const void *data, size_t size)
{
    static uint32_t serial;
    if (!p4_sdio_link_ready()) {
        return -ENOTCONN;
    }
    if (size > OFFLOAD_WRITE_MAX) {
        return -EINVAL;
    }
    xQueueReset(config_replies);
    if (++serial == 0) {
        ++serial;
    }
    atomic_store(&config_active, serial);
    uint16_t reply;
    const int err = send_command(serial, op, 0, data, size);
    const bool got_reply = !err &&
        xQueueReceive(config_replies, &reply, pdMS_TO_TICKS(750)) == pdTRUE;
    atomic_store(&config_active, 0);
    return got_reply ? (int16_t)reply : -(err ? err : ETIMEDOUT);
}

static void release_credit_buffer(void *packet)
{
    xSemaphoreGive(credit_buffer_free);
}

static void send_credits(void *arg)
{
    TickType_t delay = portMAX_DELAY;
    for (;;) {
        bool notified = ulTaskNotifyTake(pdTRUE, delay) != 0;
        delay = portMAX_DELAY;
        xSemaphoreTake(credit_buffer_free, portMAX_DELAY);
        uint32_t session = atomic_load(&active);
        uint32_t total = atomic_load(&consumed_total);
        if (!session || session != atomic_load(&active) || atomic_load(&terminal) != -1) {
            xSemaphoreGive(credit_buffer_free);
            continue;
        }
        /* Resending the cumulative count recovers a dropped notification
         * if the stream stops moving. Repeats never add credit twice. */
        delay = pdMS_TO_TICKS(100);
        credit_packet = (offload_credit_t){ session, total };
        int64_t start = esp_timer_get_time();
        esp_err_t result = guition_sdio_credit_send(&credit_packet, sizeof(credit_packet),
                                                   release_credit_buffer);
        uint64_t elapsed = esp_timer_get_time() - start;
        taskENTER_CRITICAL(&stats_lock);
        stats.credit_us += elapsed;
        ++stats.credit_calls;
        stats.credit_repeats += !notified;
        stats.credit_failures += result != ESP_OK;
        taskEXIT_CRITICAL(&stats_lock);
    }
}

static int wait_status(unsigned timeout_ms)
{
    uint16_t status;
    return xQueueReceive(replies, &status, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ? status : ETIMEDOUT;
}

int p4_sdio_socket_open(const char *host, uint16_t port, unsigned timeout_ms)
{
    if (!p4_sdio_link_ready()) return ENOTCONN;
    size_t length = strlen(host);
    if (!stream || !port || !length || length > OFFLOAD_HOST_MAX) {
        return EINVAL;
    }
    if (atomic_load(&active)) {
        return EBUSY;
    }
    xSemaphoreTake(receive_lock, portMAX_DELAY);
    xStreamBufferReset(stream);
    xQueueReset(replies);
    atomic_store(&terminal, -1);
    atomic_store(&remote_clock, 0);
    atomic_store(&consumed_total, 0);
    credit_trigger = 0;
    if (++sequence == 0) {
        ++sequence;
    }
    atomic_store(&active, sequence);
    xSemaphoreGive(receive_lock);
    int error = send_command(sequence, OFFLOAD_CONNECT, port, host, length);
    if (!error) {
        error = wait_status(timeout_ms);
    }
    if (error) {
        p4_sdio_socket_close();
    } else if (atomic_load(&remote_clock)) {
        const struct timeval time = { .tv_sec = atomic_load(&remote_clock) };
        settimeofday(&time, NULL);
    }
    return error;
}

int p4_sdio_socket_read(void *data, size_t size, unsigned timeout_ms)
{
    uint32_t session = atomic_load(&active);
    if (!session) {
        return -ENOTCONN;
    }
    if (!size) {
        return 0;
    }
    TickType_t remaining = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        TickType_t interval = pdMS_TO_TICKS(25);
        if (interval > remaining) {
            interval = remaining;
        }
        int64_t start = esp_timer_get_time();
        size_t count = xStreamBufferReceive(stream, data, size, interval);
        stats.receive_us += esp_timer_get_time() - start;
        if (count) {
            if (atomic_load(&terminal) == -1) {
                uint32_t total = atomic_fetch_add(&consumed_total, count) + count;
                if (total - credit_trigger >= OFFLOAD_CREDIT_STEP) {
                    credit_trigger = total;
                    xTaskNotifyGive(credit_task);
                }
            }
            return (int)count;
        }
        int status = atomic_load(&terminal);
        if (status >= 0) {
            return -status;
        }
        if (remaining == 0 || remaining == interval) {
            return -ETIMEDOUT;
        }
        remaining -= interval;
    }
}

int p4_sdio_socket_write(const void *data, size_t size, unsigned timeout_ms)
{
    uint32_t session = atomic_load(&active);
    if (!session) {
        return -ENOTCONN;
    }
    const uint8_t *bytes = data;
    size_t offset = 0;
    while (offset < size) {
        size_t count = size - offset;
        if (count > OFFLOAD_WRITE_MAX) {
            count = OFFLOAD_WRITE_MAX;
        }
        int error = send_command(session, OFFLOAD_WRITE, 0, bytes + offset, count);
        if (!error) {
            error = wait_status(timeout_ms);
        }
        if (error) {
            p4_sdio_socket_close();
            return -error;
        }
        offset += count;
    }
    return (int)size;
}

void p4_sdio_socket_close(void)
{
    uint32_t session = atomic_exchange(&active, 0);
    if (session) {
        send_command(session, OFFLOAD_CLOSE, 0, NULL, 0);
    }
}
#endif
