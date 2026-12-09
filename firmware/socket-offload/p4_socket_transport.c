#include "p4_socket_transport.h"

#include <errno.h>
#include <stdlib.h>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ssl.h"
#include "p4_sdio_socket.h"

typedef struct {
    bool secure;
    bool connected;
    unsigned timeout_ms;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_ctr_drbg_context rng;
    mbedtls_entropy_context entropy;
} socket_transport_t;

static int write_bio(void *context, const unsigned char *data, size_t length)
{
    socket_transport_t *socket = context;
    int result = p4_sdio_socket_write(data, length, socket->timeout_ms);
    return result >= 0 ? result : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int read_bio(void *context, unsigned char *data, size_t length)
{
    socket_transport_t *socket = context;
    int result = p4_sdio_socket_read(data, length, socket->timeout_ms);
    if (result == -ETIMEDOUT) {
        return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    return result >= 0 ? result : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int close_socket(esp_transport_handle_t transport)
{
    socket_transport_t *socket = esp_transport_get_context_data(transport);
    if (!socket->connected) {
        return 0;
    }
    p4_sdio_socket_close();
    socket->connected = false;
    if (socket->secure) {
        mbedtls_ssl_free(&socket->ssl);
        mbedtls_ssl_config_free(&socket->config);
        mbedtls_ctr_drbg_free(&socket->rng);
        mbedtls_entropy_free(&socket->entropy);
    }
    return 0;
}

static int connect_tls(socket_transport_t *socket, const char *host)
{
    mbedtls_ssl_init(&socket->ssl);
    mbedtls_ssl_config_init(&socket->config);
    mbedtls_ctr_drbg_init(&socket->rng);
    mbedtls_entropy_init(&socket->entropy);
    int result = mbedtls_ctr_drbg_seed(&socket->rng, mbedtls_entropy_func, &socket->entropy, NULL, 0);
    if (!result) {
        result = mbedtls_ssl_config_defaults(&socket->config, MBEDTLS_SSL_IS_CLIENT,
                                            MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (!result) {
        mbedtls_ssl_conf_authmode(&socket->config, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_rng(&socket->config, mbedtls_ctr_drbg_random, &socket->rng);
        result = esp_crt_bundle_attach(&socket->config);
    }
    if (!result) {
        result = mbedtls_ssl_setup(&socket->ssl, &socket->config);
    }
    if (!result) {
        result = mbedtls_ssl_set_hostname(&socket->ssl, host);
    }
    if (!result) {
        mbedtls_ssl_set_bio(&socket->ssl, socket, write_bio, read_bio, NULL);
        result = mbedtls_ssl_handshake(&socket->ssl);
    }
    return result;
}

static int connect_socket(esp_transport_handle_t transport, const char *host, int port, int timeout_ms)
{
    socket_transport_t *socket = esp_transport_get_context_data(transport);
    if (port <= 0 || port > UINT16_MAX) {
        return -1;
    }
    socket->timeout_ms = timeout_ms;
    int result = p4_sdio_socket_open(host, port, timeout_ms);
    if (result) {
        ESP_LOGE("socket_transport", "TCP open failed: errno=%d", result);
        return -1;
    }
    socket->connected = true;
    if (socket->secure) {
        result = connect_tls(socket, host);
        if (result) {
            ESP_LOGE("socket_transport", "HTTPS handshake failed: 0x%x", (unsigned)-result);
            close_socket(transport);
            return -1;
        }
    }
    return 0;
}

static int read_socket(esp_transport_handle_t transport, char *data, int length, int timeout_ms)
{
    socket_transport_t *socket = esp_transport_get_context_data(transport);
    socket->timeout_ms = timeout_ms;
    int result = socket->secure ? mbedtls_ssl_read(&socket->ssl, (unsigned char *)data, length)
                                : p4_sdio_socket_read(data, length, timeout_ms);
    if (result == -ETIMEDOUT || result == MBEDTLS_ERR_SSL_TIMEOUT) {
        return ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
    }
    if (result == 0 || result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        return ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN;
    }
    return result > 0 ? result : ERR_TCP_TRANSPORT_CONNECTION_FAILED;
}

static int write_socket(esp_transport_handle_t transport, const char *data, int length, int timeout_ms)
{
    socket_transport_t *socket = esp_transport_get_context_data(transport);
    socket->timeout_ms = timeout_ms;
    return socket->secure ? mbedtls_ssl_write(&socket->ssl, (const unsigned char *)data, length)
                          : p4_sdio_socket_write(data, length, timeout_ms);
}

static int destroy_socket(esp_transport_handle_t transport)
{
    close_socket(transport);
    free(esp_transport_get_context_data(transport));
    return 0;
}

esp_transport_handle_t p4_socket_transport_init(bool secure)
{
    if (p4_sdio_socket_init() != ESP_OK) {
        return NULL;
    }
    socket_transport_t *socket = calloc(1, sizeof(*socket));
    if (!socket) {
        return NULL;
    }
    esp_transport_handle_t transport = esp_transport_init();
    if (!transport) {
        free(socket);
        return NULL;
    }
    socket->secure = secure;
    esp_transport_set_context_data(transport, socket);
    esp_transport_set_default_port(transport, secure ? 443 : 80);
    esp_transport_set_func(transport, connect_socket, read_socket, write_socket, close_socket,
                           NULL, NULL, destroy_socket);
    return transport;
}
