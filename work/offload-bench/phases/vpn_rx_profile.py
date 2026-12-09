"""Inject scoped timers into the existing, isolated C6 Tailnet fixture build."""


def instrument(host, work, here, ml, edit):
    def include(path, anchor):
        edit(path, anchor, f'{anchor}\n#include "{(here / "vpn_rx_profile.h").as_posix()}"')

    phase = host / "main/c6_phase.c"
    edit(phase, "#include <stdio.h>", "#include <stdio.h>\n#include <stdlib.h>")
    edit(phase, """    if (esp_http_client_open(http, 0) == ESP_OK &&
        esp_http_client_fetch_headers(http) == 1 && esp_http_client_get_status_code(http) == 200) {
        char digit;
        if (esp_http_client_read(http, &digit, 1) == 1) {
            phase = digit - '0';
        }
    }""", """    if (esp_http_client_open(http, 0) == ESP_OK) {
        int64_t length = esp_http_client_fetch_headers(http);
        if (length >= 1 && length <= 2 && esp_http_client_get_status_code(http) == 200) {
            char digits[3] = {0};
            if (esp_http_client_read(http, digits, length) == length) {
                char *end;
                long value = strtol(digits, &end, 10);
                if (end == digits + length) {
                    phase = value;
                }
            }
        }
    }""")
    edit(phase, "static int read_phase(void)", (here / "vpn_rx_profile.c").read_text(
        encoding="utf-8").replace('"vpn_rx_profile.h"', f'"{(here / "vpn_rx_profile.h").as_posix()}"')
        + "\nstatic int read_phase(void)")
    edit(phase, "phase <= 7", "phase <= 12")
    edit(phase, "bool vpn = phase == 4 || phase == 7;",
         "bool vpn = phase == 4 || phase == 7 || phase == 8 || phase >= 9;\n"
         "    vpn_probe_timeout_us = phase == 8 ? 5000 : 200000;")
    edit(phase, '        ESP_RETURN_ON_ERROR(vpn_open(), TAG, "Tailnet startup failed");',
         '        ESP_RETURN_ON_ERROR(vpn_open(), TAG, "Tailnet startup failed");\n'
         '        if (phase >= 9) {\n'
         '            extern esp_err_t vpn_wait_direct(void);\n'
         '            ESP_RETURN_ON_ERROR(vpn_wait_direct(), TAG, "No automatic UDP upgrade");\n'
         '        }\n'
         '        if (phase >= 10) {\n'
         '            extern esp_err_t vpn_prime_direct(void);\n'
         '            ESP_RETURN_ON_ERROR(vpn_prime_direct(), TAG, "Direct warm-up failed");\n'
         '        }\n'
         '        if (phase == 11 || phase == 12) {\n'
         '            vTaskPrioritySet(NULL, phase == 11 ? 6 : 8);\n'
         '        }')
    edit(phase, '#include "esp_timer.h"', '#include "esp_timer.h"\n#include "freertos/FreeRTOS.h"\n#include "freertos/task.h"')
    edit(phase, '        ESP_RETURN_ON_ERROR(vpn_request(), TAG, "Tailnet request failed");',
         '        vpn_profile_begin();\n'
         '        ESP_RETURN_ON_ERROR(vpn_request(), TAG, "Tailnet request failed");')
    edit(phase, "        vpn_close();", "        vpn_profile_end();\n        vpn_close();")

    queue_types = ml / "include/microlink_internal.h"
    for message in ("ml_rx_packet_t", "ml_derp_tx_item_t"):
        edit(queue_types, f"}} {message};", f"    uint32_t profile_queued;\n}} {message};")

    derp = ml / "src/ml_derp.c"
    include(derp, '#include "microlink_internal.h"')
    edit(derp, "    int ret = (int)ml_read_sock(fd, buf, len);", """    uint32_t started = vpn_probe_start();
    int ret = (int)ml_read_sock(fd, buf, len);
    int saved_errno = errno;
    vpn_probe_stop(DERP_SOCKET, started);
    if (ret < 0 && (saved_errno == EAGAIN || saved_errno == EWOULDBLOCK)) {
        vpn_probe_stop(DERP_TIMEOUT, started);
    }
    errno = saved_errno;""")
    edit(derp, "        .via_derp = true,", "        .via_derp = true,\n        .profile_queued = vpn_probe_start(),")
    edit(derp, "        .frame_type = DERP_FRAME_SEND_PACKET,",
         "        .frame_type = DERP_FRAME_SEND_PACKET,\n        .profile_queued = vpn_probe_start(),")
    edit(derp, "    derp_wake_init(ml);",
         "    vpn_probe_tls = &ml->derp.ssl;\n    derp_wake_init(ml);")
    edit(derp, "                if (item.frame_type == DERP_FRAME_SEND_PACKET) {",
         "                vpn_probe_stop(DERP_TX_QUEUE, item.profile_queued);\n"
         "                uint32_t tx_started = vpn_probe_start();\n"
         "                if (item.frame_type == DERP_FRAME_SEND_PACKET) {")
    edit(derp, "                    frames_tx++;\n                }\n                free(item.data);",
         "                    frames_tx++;\n                }\n"
         "                vpn_probe_stop(DERP_TX, tx_started);\n                free(item.data);")
    edit(derp, "                int ret = poll_derp_read(ml);",
         "                uint32_t poll_started = vpn_probe_start();\n"
         "                int ret = poll_derp_read(ml);\n"
         "                vpn_probe_stop(DERP_POLL, poll_started);")
    edit(derp, "        derp_idle_wait(ml);", "        uint32_t idle_started = vpn_probe_start();\n"
         "        derp_idle_wait(ml);\n        vpn_probe_stop(DERP_IDLE, idle_started);")
    edit(derp, ".tv_usec = 200000 };  /* 200ms */", ".tv_usec = vpn_probe_timeout_us };")

    wg_manager = ml / "src/ml_wg_mgr.c"
    include(wg_manager, '#include "microlink_internal.h"')
    edit(wg_manager, "    wireguardif_network_rx(device, NULL, p, &addr, pkt->src_port);",
         "    vpn_probe_stop(DERP_RX_QUEUE, pkt->profile_queued);\n"
         "    if (pkt->len >= 32 && p->len && ((const uint8_t *)p->payload)[0] == 4) {\n"
         "        vpn_probe_count(pkt->via_derp ? WG_DERP_BYTES : WG_DIRECT_BYTES, pkt->len);\n"
         "    }\n"
         "    uint32_t started = vpn_probe_start();\n"
         "    wireguardif_network_rx(device, NULL, p, &addr, pkt->src_port);\n"
         "    vpn_probe_stop(WG_RX, started);")
    wg = ml / "components/wireguard_lwip/src/wireguardif.c"
    include(wg, '#include "wireguard.h"')
    edit(wg, "bool decrypt_ok = wireguard_decrypt_packet(pbuf->payload, src, src_len, nonce, keypair);",
         "uint32_t started = vpn_probe_start();\n"
         "\t\t\t\tbool decrypt_ok = wireguard_decrypt_packet(pbuf->payload, src, src_len, nonce, keypair);\n"
         "\t\t\t\tvpn_probe_stop(WG_DECRYPT, started);")

    raw_udp = ml / "src/ml_zerocopy.c"
    include(raw_udp, '#include "microlink_internal.h"')
    edit(raw_udp, "            wireguardif_network_rx(device, NULL, p, addr, port);",
         "            if (len >= 32 && p->len && data[0] == 4) {\n"
         "                vpn_probe_count(WG_DIRECT_BYTES, len);\n"
         "            }\n"
         "            uint32_t started = vpn_probe_start();\n"
         "            wireguardif_network_rx(device, NULL, p, addr, port);\n"
         "            vpn_probe_stop(WG_RX, started);")

    idf = work / "idf554/components"
    tls = idf / "mbedtls/mbedtls/library/ssl_msg.c"
    include(tls, '#include "common.h"')
    edit(tls, "int mbedtls_ssl_decrypt_buf(mbedtls_ssl_context const *ssl,",
         """static int profile_tls_decrypt(const mbedtls_ssl_context *ssl,
                               mbedtls_ssl_transform *transform, mbedtls_record *rec);

int mbedtls_ssl_decrypt_buf(const mbedtls_ssl_context *ssl,
                            mbedtls_ssl_transform *transform, mbedtls_record *rec)
{
    uint32_t started = ssl == vpn_probe_tls ? vpn_probe_start() : 0;
    const int ret = profile_tls_decrypt(ssl, transform, rec);
    if (started) {
        vpn_probe_stop(DERP_TLS, started);
    }
    return ret;
}

static int profile_tls_decrypt(mbedtls_ssl_context const *ssl,""")

    tcp = idf / "lwip/lwip/src/core/tcp_in.c"
    include(tcp, '#include "lwip/opt.h"')
    edit(tcp, "void\ntcp_input(struct pbuf *p, struct netif *inp)",
         """static void profile_tcp_input(struct pbuf *p, struct netif *inp);

void
tcp_input(struct pbuf *p, struct netif *inp)
{
  uint32_t started = (p->len >= TCP_HLEN &&
      ((const struct tcp_hdr *)p->payload)->src == lwip_htons(18083)) ? vpn_probe_start() : 0;
  profile_tcp_input(p, inp);
  if (started) {
    vpn_probe_stop(TCP_INPUT, started);
  }
}

static void
profile_tcp_input(struct pbuf *p, struct netif *inp)""")
    api = idf / "lwip/lwip/src/api/api_msg.c"
    include(api, '#include "lwip/opt.h"')
    edit(api, """  if (sys_mbox_trypost(&conn->recvmbox, msg) != ERR_OK) {
    /* don't deallocate p: it is presented to us later again from tcp_fasttmr! */
    return ERR_MEM;
  } else {""", """  if (sys_mbox_trypost(&conn->recvmbox, msg) != ERR_OK) {
    if (pcb->remote_port == 18083) {
      vpn_probe_count(TCP_MBOX_FULL, len);
    }
    /* don't deallocate p: it is presented to us later again from tcp_fasttmr! */
    return ERR_MEM;
  } else {
    if (pcb->remote_port == 18083 && len) {
      vpn_probe_count(TCP_MBOX_OK, len);
    }""")
