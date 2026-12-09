#include "c6_tcp_target.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "lwip/netdb.h"
#include "lwip/sockets.h"

static bool magic_dns_name(const char *name)
{
    size_t length = strlen(name);
    if (length && name[length - 1] == '.') {
        --length;
    }
    return length > 7 && !strncasecmp(name + length - 7, ".ts.net", 7);
}

static uint32_t resolve_tailnet(microlink_t *tailnet, const char *host)
{
    if (!tailnet || !microlink_is_connected(tailnet)) {
        return 0;
    }
    size_t length = strlen(host);
    char name[254];
    if (length >= sizeof(name)) {
        return 0;
    }
    memcpy(name, host, length + 1);
    if (length && name[length - 1] == '.') {
        name[length - 1] = '\0';
    }
    uint32_t peer = microlink_resolve(tailnet, name);
    if (peer) {
        return peer;
    }
    struct in_addr address;
    if (inet_pton(AF_INET, name, &address) != 1) {
        return 0;
    }
    uint32_t candidate = microlink_parse_ip(name);
    for (int i = 0; i < microlink_get_peer_count(tailnet); ++i) {
        microlink_peer_info_t info;
        if (microlink_get_peer_info(tailnet, i, &info) == ESP_OK && info.vpn_ip == candidate) {
            return candidate;
        }
    }
    return 0;
}

static int connect_lan(int fd, const struct addrinfo *address, unsigned timeout_ms)
{
    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        return errno;
    }
    if (connect(fd, address->ai_addr, address->ai_addrlen) < 0) {
        if (errno != EINPROGRESS) {
            return errno;
        }
        fd_set writefds;
        FD_ZERO(&writefds);
        FD_SET(fd, &writefds);
        struct timeval deadline = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        int ready = select(fd + 1, NULL, &writefds, NULL, &deadline);
        if (ready <= 0) {
            return ready == 0 ? ETIMEDOUT : errno;
        }
        int error = 0;
        socklen_t bytes = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &bytes) < 0) {
            return errno;
        }
        if (error) {
            return error;
        }
    }
    if (fcntl(fd, F_SETFL, 0) < 0) {
        return errno;
    }
    struct timeval send_timeout = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    return setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout)) == 0 ? 0 : errno;
}

int c6_tcp_target_open(c6_tcp_target_t *target, microlink_t *tailnet,
                       const char *host, uint16_t port, unsigned timeout_ms)
{
    if (target->lan_fd >= 0 || target->tailnet) {
        return EBUSY;
    }
    uint32_t peer = resolve_tailnet(tailnet, host);
    if (peer) {
        target->tailnet = microlink_tcp_connect(tailnet, peer, port, timeout_ms);
        return target->tailnet ? 0 : ECONNREFUSED;
    }
    if (magic_dns_name(host)) {
        return EHOSTUNREACH;
    }
    const struct addrinfo query = { .ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM };
    struct addrinfo *addresses = NULL;
    char service[6];
    snprintf(service, sizeof(service), "%u", (unsigned)port);
    if (getaddrinfo(host, service, &query, &addresses)) {
        return EHOSTUNREACH;
    }
    int error = EHOSTUNREACH;
    for (const struct addrinfo *it = addresses; it; it = it->ai_next) {
        int fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
        if (fd < 0) {
            error = errno;
            continue;
        }
        error = connect_lan(fd, it, timeout_ms);
        if (!error) {
            target->lan_fd = fd;
            break;
        }
        close(fd);
    }
    freeaddrinfo(addresses);
    return error;
}

int c6_tcp_target_read(c6_tcp_target_t *target, void *data, size_t size, unsigned timeout_ms)
{
    if (target->tailnet) {
        unsigned update = target->rx_timeout_ms == timeout_ms ? 0 : timeout_ms;
        int result = microlink_tcp_recv(target->tailnet, data, size, update);
        target->rx_timeout_ms = timeout_ms;
        return result == 0 ? -2 : result;
    }
    if (target->rx_timeout_ms != timeout_ms) {
        struct timeval timeout = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        if (setsockopt(target->lan_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout))) {
            return -1;
        }
        target->rx_timeout_ms = timeout_ms;
    }
    int result = recv(target->lan_fd, data, size, 0);
    return result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? -2 : result;
}

int c6_tcp_target_write(c6_tcp_target_t *target, const void *data, size_t size)
{
    if (target->tailnet) {
        return microlink_tcp_send(target->tailnet, data, size) == ESP_OK ? 0 : EIO;
    }
    const uint8_t *bytes = data;
    while (size) {
        int sent = send(target->lan_fd, bytes, size, 0);
        if (sent <= 0) {
            return sent == 0 ? EPIPE : errno;
        }
        bytes += sent;
        size -= sent;
    }
    return 0;
}

void c6_tcp_target_close(c6_tcp_target_t *target)
{
    target->rx_timeout_ms = 0;
    if (target->tailnet) {
        microlink_tcp_close(target->tailnet);
        target->tailnet = NULL;
    }
    if (target->lan_fd >= 0) {
        close(target->lan_fd);
        target->lan_fd = -1;
    }
}
