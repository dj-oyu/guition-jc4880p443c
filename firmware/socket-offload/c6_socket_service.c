#include "c6_socket_service.h"

#include <errno.h>
#include <string.h>
#include <time.h>

#include "c6_tcp_target.h"
#include "esp_hosted_header.h"
#include "esp_hosted_peer_data.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "offload_wire.h"

esp_err_t guition_bulk_send(uint8_t *data, size_t length);
void *bench_sdio_tx_alloc(size_t capacity);
void bench_sdio_tx_release(void *buffer);
esp_err_t bench_sdio_tx_commit(void *buffer, size_t length);

_Static_assert(sizeof(struct esp_payload_header) == OFFLOAD_HOSTED_HEADER_BYTES, "Hosted SDIO header size");

typedef struct {
    offload_header_t header;
    uint16_t length;
    uint8_t data[OFFLOAD_WRITE_MAX];
} request_t;

typedef struct {
    offload_header_t header;
    uint8_t data[sizeof(int64_t)];
} response_t;

static QueueHandle_t requests;
static QueueHandle_t credits;
static TaskHandle_t worker;
static request_t incoming;
static response_t response;

static void receive_request(uint32_t id, const uint8_t *data, size_t size, void *context)
{
    if (size < sizeof(offload_header_t) || size - sizeof(offload_header_t) > sizeof(incoming.data)) {
        return;
    }
    memcpy(&incoming.header, data, sizeof(incoming.header));
    incoming.length = size - sizeof(incoming.header);
    memcpy(incoming.data, data + sizeof(incoming.header), incoming.length);
    if (xQueueSend(requests, &incoming, 0) == pdTRUE) {
        xTaskNotifyGive(worker);
    } else {
        ESP_LOGE("socket_offload", "Control queue full");
    }
}

void guition_sdio_credit_rx(const uint8_t *data, size_t size)
{
    if (worker && size == sizeof(offload_credit_t)) {
        xQueueOverwrite(credits, data);
        xTaskNotifyGive(worker);
    }
}

static esp_err_t respond(uint32_t session, uint16_t op, uint16_t value, size_t length)
{
    response.header = (offload_header_t){ session, op, value };
    return guition_bulk_send((uint8_t *)&response, sizeof(response.header) + length);
}

static void socket_worker(void *arg)
{
    microlink_t *tailnet = arg;
    c6_tcp_target_t target = C6_TCP_TARGET_INIT;
    uint32_t session = 0;
    size_t credit = 0;
    uint32_t credited_total = 0;
    bool stream_open = false;
    void *dma = NULL;
    request_t request;
    for (;;) {
        if (xQueueReceive(requests, &request, 0) == pdTRUE) {
            const offload_header_t message = request.header;
            if (message.op == OFFLOAD_CONNECT) {
                c6_tcp_target_close(&target);
                session = message.session;
                int result = EINVAL;
                if (message.value && request.length && request.length <= OFFLOAD_HOST_MAX &&
                    !memchr(request.data, '\0', request.length)) {
                    request.data[request.length] = '\0';
                    result = c6_tcp_target_open(&target, tailnet, (char *)request.data, message.value, 8000);
                }
                stream_open = result == 0;
                credit = OFFLOAD_WINDOW;
                credited_total = 0;
                int64_t epoch = time(NULL);
                memcpy(response.data, &epoch, sizeof(epoch));
                if (respond(session, OFFLOAD_OPENED, result, sizeof(epoch)) != ESP_OK) {
                    stream_open = false;
                    c6_tcp_target_close(&target);
                }
            } else if (message.session == session) {
                if (message.op == OFFLOAD_WRITE && request.length) {
                    int result = stream_open ? c6_tcp_target_write(&target, request.data, request.length) : ENOTCONN;
                    respond(session, OFFLOAD_STATUS, result, 0);
                    if (result) {
                        stream_open = false;
                        c6_tcp_target_close(&target);
                    }

                } else if (message.op == OFFLOAD_CLOSE && request.length == 0) {
                    stream_open = false;
                    c6_tcp_target_close(&target);
                }
            }
            if (dma && (message.op == OFFLOAD_CONNECT || !stream_open)) {
                bench_sdio_tx_release(dma);
                dma = NULL;
            }
            continue;
        }
        offload_credit_t message;
        if (xQueueReceive(credits, &message, 0) == pdTRUE && message.session == session) {
            uint32_t bytes = message.consumed - credited_total;
            if (bytes <= OFFLOAD_WINDOW - credit) {
                credited_total = message.consumed;
                credit += bytes;
            }
        }
        if (!stream_open || !credit) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!dma) {
            dma = bench_sdio_tx_alloc(OFFLOAD_BULK_LIMIT);
            if (!dma) {
                vTaskDelay(1);
                continue;
            }
        }
        offload_header_t *header = (void *)((uint8_t *)dma + OFFLOAD_HOSTED_HEADER_BYTES);
        size_t available = credit < OFFLOAD_DATA_MAX ? credit : OFFLOAD_DATA_MAX;
        int count = c6_tcp_target_read(&target, header + 1, available, 20);
        if (count == -2) {
            continue;
        }
        if (count > 0) {
            *header = (offload_header_t){ session, OFFLOAD_DATA, 0 };
            esp_err_t sent = bench_sdio_tx_commit(dma, sizeof(*header) + count);
            dma = NULL;
            if (sent == ESP_OK) {
                credit -= count;
                continue;
            }
        } else {
            bench_sdio_tx_release(dma);
            dma = NULL;
        }
        respond(session, OFFLOAD_END, count == 0 ? 0 : EIO, 0);
        stream_open = false;
        c6_tcp_target_close(&target);
    }
}

esp_err_t c6_socket_service_start(microlink_t *tailnet)
{
    if (requests) {
        return ESP_ERR_INVALID_STATE;
    }
    requests = xQueueCreate(4, sizeof(request_t));
    credits = xQueueCreate(1, sizeof(offload_credit_t));
    esp_err_t result = ESP_ERR_NO_MEM;
    if (requests && credits &&
        xTaskCreate(socket_worker, "sdio_socket", 4608, tailnet, 5, &worker) == pdPASS) {
        result = esp_hosted_register_custom_callback(OFFLOAD_CONTROL, receive_request, NULL);
        if (result == ESP_OK) {
            return ESP_OK;
        }
        TaskHandle_t task = worker;
        worker = NULL;
        vTaskDelete(task);
    }
    if (credits) {
        vQueueDelete(credits);
        credits = NULL;
    }
    if (requests) {
        vQueueDelete(requests);
        requests = NULL;
    }
    return result;
}
