#include "c6_socket_service.h"

#include <errno.h>
#include <string.h>
#include <time.h>

#include "c6_sdio_link.h"
#include "c6_tcp_target.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "offload_wire.h"
#include "c6_provision.h"
#include "c6_p4_wake.h"
#include "mbedtls/platform_util.h"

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
    const bool secret = incoming.header.op == OFFLOAD_WIFI_CONFIG || incoming.header.op == OFFLOAD_AUTH_KEY;
    const BaseType_t queued = xQueueSend(requests, &incoming, 0);
    if (secret) {
        mbedtls_platform_zeroize(incoming.data, incoming.length);
    }
    if (queued == pdTRUE) {
        xTaskNotifyGive(worker);
    } else {
        ESP_LOGE("socket_offload", "Control queue full");
    }
}

static void receive_credit(const uint8_t *data, size_t size)
{
    if (worker && size == sizeof(offload_credit_t)) {
        xQueueOverwrite(credits, data);
        xTaskNotifyGive(worker);
    }
}

static esp_err_t respond(uint32_t session, uint16_t op, uint16_t value, size_t length)
{
    response.header = (offload_header_t){ session, op, value };
    return c6_sdio_send_control(&response, sizeof(response.header) + length);
}

typedef struct {
    c6_tcp_target_t target;
    uint32_t id;
    size_t credit;
    uint32_t credited_total;
    bool open;
    void *dma;
} socket_session_t;

static void close_target(socket_session_t *session)
{
    session->open = false;
    c6_tcp_target_close(&session->target);
}

static void release_dma(socket_session_t *session)
{
    if (session->dma) {
        c6_sdio_tx_release(session->dma);
        session->dma = NULL;
    }
}

static void handle_request(socket_session_t *session, microlink_t *tailnet, request_t *request)
{
    const offload_header_t message = request->header;
    if (message.op == OFFLOAD_WAKE_ARM || message.op == OFFLOAD_WAKE_UPTIME) {
        const int result = c6_p4_wake_command(message.op, request->data, request->length);
        respond(message.session, OFFLOAD_CONFIG_REPLY, (uint16_t)(int16_t)result, 0);
        return;
    }
    if (message.op >= OFFLOAD_WIFI_CONFIG && message.op <= OFFLOAD_AUTH_STATUS) {
        const int result = c6_provision_command(tailnet, message.op, request->data, request->length);
        mbedtls_platform_zeroize(request->data, request->length);
        respond(message.session, OFFLOAD_CONFIG_REPLY, (uint16_t)(int16_t)result, 0);
        return;
    }
    if (message.op == OFFLOAD_CONNECT) {
        close_target(session);
        session->id = message.session;
        int result = EINVAL;
        if (message.value && request->length && request->length <= OFFLOAD_HOST_MAX &&
            !memchr(request->data, '\0', request->length)) {
            request->data[request->length] = '\0';
            result = c6_tcp_target_open(&session->target, tailnet, (char *)request->data,
                                        message.value, 8000);
        }
        session->open = result == 0;
        session->credit = OFFLOAD_WINDOW;
        session->credited_total = 0;
        const int64_t epoch = time(NULL);
        memcpy(response.data, &epoch, sizeof(epoch));
        if (respond(session->id, OFFLOAD_OPENED, result, sizeof(epoch)) != ESP_OK) {
            close_target(session);
        }
    } else if (message.session == session->id) {
        if (message.op == OFFLOAD_WRITE && request->length) {
            int result = session->open ?
                c6_tcp_target_write(&session->target, request->data, request->length) : ENOTCONN;
            respond(session->id, OFFLOAD_STATUS, result, 0);
            if (result) {
                close_target(session);
            }
        } else if (message.op == OFFLOAD_CLOSE && request->length == 0) {
            close_target(session);
        }
    }
    if (message.op == OFFLOAD_CONNECT || !session->open) {
        release_dma(session);
    }
}

static void socket_worker(void *arg)
{
    microlink_t *tailnet = arg;
    socket_session_t session = { .target = C6_TCP_TARGET_INIT };
    request_t request;
    for (;;) {
        if (xQueueReceive(requests, &request, 0) == pdTRUE) {
            handle_request(&session, tailnet, &request);
            continue;
        }
        offload_credit_t message;
        if (xQueueReceive(credits, &message, 0) == pdTRUE && message.session == session.id) {
            uint32_t bytes = message.consumed - session.credited_total;
            if (bytes <= OFFLOAD_WINDOW - session.credit) {
                session.credited_total = message.consumed;
                session.credit += bytes;
            }
        }
        if (!session.open || !session.credit) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!session.dma) {
            session.dma = c6_sdio_tx_acquire();
            if (!session.dma) {
                vTaskDelay(1);
                continue;
            }
        }
        offload_header_t *header = session.dma;
        size_t available = session.credit < OFFLOAD_DATA_MAX ? session.credit : OFFLOAD_DATA_MAX;
        int count = c6_tcp_target_read(&session.target, header + 1, available, 20);
        if (count == -2) {
            continue;
        }
        if (count > 0) {
            *header = (offload_header_t){ session.id, OFFLOAD_DATA, 0 };
            esp_err_t sent = c6_sdio_tx_commit(session.dma, sizeof(*header) + count);
            session.dma = NULL;
            if (sent == ESP_OK) {
                session.credit -= count;
                continue;
            }
        } else {
            release_dma(&session);
        }
        respond(session.id, OFFLOAD_END, count == 0 ? 0 : EIO, 0);
        close_target(&session);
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
        result = c6_sdio_register(receive_request, receive_credit);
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
