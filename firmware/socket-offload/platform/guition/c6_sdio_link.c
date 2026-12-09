#include "c6_sdio_link.h"

#include <stdatomic.h>

#include "esp_hosted_header.h"
#include "esp_hosted_peer_data.h"
#include "offload_wire.h"

esp_err_t guition_bulk_send(uint8_t *data, size_t length);
void *bench_sdio_tx_alloc(size_t capacity);
void bench_sdio_tx_release(void *buffer);
esp_err_t bench_sdio_tx_commit(void *buffer, size_t length);

_Static_assert(sizeof(struct esp_payload_header) == OFFLOAD_HOSTED_HEADER_BYTES,
               "Hosted SDIO header size");

static _Atomic(c6_sdio_credit_fn) credit_receiver;

esp_err_t c6_sdio_register(c6_sdio_control_fn receive, c6_sdio_credit_fn receive_credit)
{
    const esp_err_t result = esp_hosted_register_custom_callback(OFFLOAD_CONTROL, receive, NULL);
    if (result == ESP_OK) {
        atomic_store_explicit(&credit_receiver, receive_credit, memory_order_release);
    }
    return result;
}

void guition_sdio_credit_rx(const uint8_t *data, size_t size)
{
    c6_sdio_credit_fn receive = atomic_load_explicit(&credit_receiver, memory_order_acquire);
    if (receive) {
        receive(data, size);
    }
}

esp_err_t c6_sdio_send_control(void *data, size_t size)
{
    return guition_bulk_send(data, size);
}

void *c6_sdio_tx_acquire(void)
{
    uint8_t *buffer = bench_sdio_tx_alloc(OFFLOAD_BULK_LIMIT);
    return buffer ? buffer + OFFLOAD_HOSTED_HEADER_BYTES : NULL;
}

void c6_sdio_tx_release(void *frame)
{
    bench_sdio_tx_release((uint8_t *)frame - OFFLOAD_HOSTED_HEADER_BYTES);
}

esp_err_t c6_sdio_tx_commit(void *frame, size_t size)
{
    return bench_sdio_tx_commit((uint8_t *)frame - OFFLOAD_HOSTED_HEADER_BYTES, size);
}
